#pragma once
#include <unordered_map>

#include "common.h"

namespace tb {

struct Style;

// DOM node. Elements, text and comments share one struct to keep the tree compact.
// A form control's state (HTML 4.10.17, 4.10.18.1): its value and the dirty value flag, its checkedness and the
// dirty checkedness flag, an option's selectedness and its dirtiness. Until a flag is set, the content attributes
// stand for what it covers. The value is UTF-16, as the window edits and draws it.
struct ControlState {
    std::wstring value;
    bool dirtyValue = false, checked = false, dirtyChecked = false, selected = false, dirtySelected = false;
    bool indeterminate = false;  // a checkbox's indeterminate IDL attribute (4.10.5.4)
    std::wstring customError;    // the custom validity error message (4.10.20.3)
    // a text control's selection (4.10.20.8) while it does not have the focus (the browser keeps the focused one's):
    // UTF-16 offsets into its value, and the direction (0 none, 1 forward, 2 backward)
    uint32_t selStart = 0, selEnd = 0;
    uint8_t selDirection = 0;
    // a file input's selected files (4.10.5.1.18), by name: the files themselves are script's (File objects); and how
    // many times a reset emptied them, which script goes by
    std::vector<std::wstring> fileNames;
    uint32_t fileResets = 0;
};

struct Node;
// What an element's ns field and names do not say (DOM 4.9): its namespace when it is none of HTML's, SVG's and
// MathML's (ns 3; empty for no namespace), its prefix, and the namespaces of attributes whose qualified names do not
// imply them (attr_namespace in script.cpp: "" for none)
// A grid container's tracks as last laid out, rows then columns: the size of each and the names of each line (the
// resolved value of grid-template-rows and -columns, CSS Grid 1, 7.2.6.1)
struct GridUsed {
    std::vector<float> size[2];
    std::vector<std::vector<std::string>> names[2];
};
struct NamespaceInfo {
    std::string uri, prefix;
    std::vector<std::pair<std::string, std::string>> attrs;  // qualified name, namespace
};
// What the engine sees of a custom element's ElementInternals (HTML 4.13.7): whether it is form-associated, the
// validity flags (V_ bits) its setValidity() gave, and its custom states (:state())
struct CustomInternals {
    bool formAssociated = false;
    uint16_t validity = 0;
    std::vector<std::string> states;
    // what its callbacks were last told: its form owner (only compared, never followed) and its disabled state
    const Node* form = nullptr;
    bool disabled = false;
};

// Node::overlay: in the top layer; a modal dialog (:modal); a popover that is showing (:popover-open)
enum : uint8_t { TL_InTopLayer = 1, TL_Modal = 2, TL_PopoverOpen = 4 };

// The states of a media element that selectors see (HTML 4.16.3): Node::mediaState
enum MediaStateBit : uint8_t { MS_Playing = 1, MS_Paused = 2, MS_Seeking = 4, MS_Buffering = 8, MS_Stalled = 16, MS_Muted = 32, MS_Reported = 128 };

struct Node {
    // (a DocumentType, DOM 4.6: its name in `name`, and its public and system IDs in `text` joined by a NUL, which
    // neither can hold: doctype_ids())
    enum class T : uint8_t { Document, Element, Text, Comment, Doctype };
    T type = T::Element;
    std::string name;  // lowercase tag name
    std::string text;  // text / comment data
    std::string id;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<std::string> classes;
    Node* parent = nullptr;
    std::vector<std::unique_ptr<Node>> kids;
    // A template element's contents (HTML 4.12.3): a document fragment of their own, which is not part of the
    // page. What is written between <template> and </template> goes here, not among the element's children.
    std::unique_ptr<Node> content;
    // An element's shadow root (DOM 4.8): a fragment named "#shadow-root" whose parent is this element, its host.
    // It is not among the children either; the flat tree (FlatKids below) is where the two come together.
    std::unique_ptr<Node> shadow;
    std::unique_ptr<Style> style;  // computed style (elements only)
    std::shared_ptr<struct NodeAnim> anim;  // its animations and transitions under way (anim.h)
    // The ::before and ::after boxes of an element (CSS 2 12.1), made when its style is computed: elements named
    // "::before" and "::after" holding the generated text. They are not part of the DOM; FlatKids lists them first and last.
    std::unique_ptr<Node> before, after;
    std::unique_ptr<Node> marker;  // an inside list marker, "::marker" (CSS Lists 3, 3.1), listed before ::before
    std::unique_ptr<ControlState> control;  // an input, textarea or option the user or a script changed (html.cpp)
    // In the top layer (CSS Position 4, 5): shown over the page with its ::backdrop under it (TL_ bits below)
    uint8_t overlay = 0;
    // What the Web Animations of scripts make its properties now (Web Animations 1, 5.4): the animation origin of the
    // cascade, over author rules and the style attribute and under !important
    std::vector<std::pair<std::string, std::string>> animated;
    std::unique_ptr<Node> backdrop;  // its ::backdrop box while it is in the top layer, made with its style
    // An input's or textarea's ::placeholder (CSS Pseudo 4, 4.3): the style its placeholder text is drawn with
    std::unique_ptr<Node> placeholder;
    // A file input's ::file-selector-button (CSS Pseudo 4, 4.4): the style its button is drawn with
    std::unique_ptr<Node> fileButton;
    // The styles of its pseudo-elements that have no box here, for getComputedStyle (by the kind's number, as
    // Compound::pseudoElement has it): what their rules gave, or made when asked; gone when it is styled again
    std::vector<std::unique_ptr<Node>> pseudoProbes;
    // A list item's outside ::marker (CSS Lists 3, 3.1): its style and text, which layout draws beside the first line
    // (an inside one is `marker`, among its children)
    std::unique_ptr<Node> outsideMarker;
    // ::first-letter (CSS Pseudo 4, 2.2): the box of the first letter of its first child text, and the rest of that
    // text, which stand for the text node firstLetterOf in the flat tree
    std::unique_ptr<Node> firstLetter, firstLetterRest;
    // a form control's user validity (HTML 4.10.20.1): the user has interacted with it, or tried to submit its form
    bool userValidity = false;
    // a media element's states that selectors see (MS_ bits), as its scripts last reported them; 0 until then
    uint8_t mediaState = 0;
    std::unique_ptr<CustomInternals> custom;  // a custom element's internals, once it has some
    std::unique_ptr<NamespaceInfo> nsInfo;    // (createElementNS and setAttributeNS: see NamespaceInfo)
    const Node* firstLetterOf = nullptr;
    // When the ::first-letter it holds is an ancestor's, whose first letter is in this element's text: that ancestor;
    // and the styling pass that styled this element last (it keeps such a letter when restyled without its ancestor)
    const Node* firstLetterOrigin = nullptr;
    uint32_t styledPass = 0;
    // Rendered when it was last styled (in the document, neither display: none nor inside such an element): only then
    // is that style a before-change style, which a transition starts from (CSS Transitions 1, 3; Transitions 2, 3)
    bool wasRendered = false;
    // Its style on the first formatted line of its block (CSS Pseudo 4, 2.1), when ::first-line styles that line: a
    // block container's is the line's own; an inline box's is its own style on that line
    std::unique_ptr<Style> firstLine;
    uint32_t elemIndex = 0, elemCount = 1;
    // Laid out as a subgrid (CSS Grid 2, 9): the parent's tracks it spans in each axis (0 rows, 1 columns), 0 if not
    uint16_t subgridSpan[2] = {0, 0};
    std::shared_ptr<const GridUsed> gridUsed;  // a grid container's tracks as last laid out
    // Border box from the last layout (document coordinates), used by devtools.
    float bx = 0, by = 0, bw = 0, bh = 0;
    // The padding that box was laid out with (top, right, bottom, left), where it is a block container, flex, grid or
    // table box of its own; 0 for other boxes. ResizeObserver takes the content box from it.
    float pad[4] = {0, 0, 0, 0};
    bool hasBox = false;
    int16_t layer = 0;  // the paint layer of that box (DItem::layer): of two boxes at a point, the higher one is on top
    // A scroll container (CSS Overflow 3): how far its content is scrolled down, and how far it can be. Layout sets
    // the range and holds the offset within it; scripts and the mouse wheel change the offset.
    float scrollTop = 0, scrollRange = 0;
    float scrollLeft = 0, scrollRangeX = 0;  // the same across: how far it is scrolled right, and can be
    uint8_t ceState = 0;  // custom element state (HTML 4.13.3): 0 not custom, or not yet; 1 custom; 2 its constructor failed
    uint8_t ns = 0;       // the element's namespace: 0 HTML, 1 SVG, 2 MathML (its name stays in lower case)
    // changed since the last restyle (its attributes or text, the user state it matches, or its children where what
    // came is not told, as by innerHTML): the subtree of its parent is styled again, which covers its descendants, its
    // siblings and :empty
    bool styleDirty = false;
    // Children came or went since the last restyle (kidsDirty, on the parent), and this element came (newSubtree):
    // the newcomer is styled on its own, and its new siblings again only where the rules look at places among them
    bool kidsDirty = false, newSubtree = false;
    // What the selectors matched so far have looked at, which a change of children may change (set while matching, and
    // kept): the places of its children among each other (structural pseudo-classes, sibling combinators), and
    // whether it is :empty, with whether it was when styled last
    mutable bool kidsPlacesMatter = false, emptinessMatters = false, emptyWhenStyled = false;
    bool attrNodes = false;  // a script made Attr nodes of its attributes: an attribute's removal is told to its node

    Node();
    ~Node();
    const std::string* attr(std::string_view n) const;
    bool is(std::string_view n) const { return type == T::Element && name == n; }
    bool isShadowRoot() const { return name == "#shadow-root"; }
    Node* append(std::unique_ptr<Node> n) {
        n->parent = this;
        kids.push_back(std::move(n));
        return kids.back().get();
    }
};

// A registered custom property (CSS Properties and Values API 1): by an @property rule or CSS.registerProperty()
struct PropertyRegistration {
    std::string name, syntax;  // syntax: "*" for the universal one
    bool inherits = true;
    std::string initial;       // the initial value, computed; empty for none (the universal syntax only)
};

// A DocumentType's public and system IDs (Node::T::Doctype)
inline std::pair<std::string, std::string> doctype_ids(const Node* n) {
    size_t nul = n->text.find('\0');
    return nul == std::string::npos ? std::pair<std::string, std::string>{n->text, ""} : std::pair<std::string, std::string>{n->text.substr(0, nul), n->text.substr(nul + 1)};
}
inline std::string doctype_text(const std::string& publicId, const std::string& systemId) { return publicId + std::string(1, '\0') + systemId; }

struct Document {
    std::unique_ptr<Node> root;
    std::string url, title, baseUrl;
    Node* html = nullptr;
    Node* head = nullptr;
    Node* body = nullptr;
    size_t nodeCount = 0;
    bool quirks = false;  // no doctype: legacy rendering quirks apply
    std::string contentType = "text/html";  // its type (DOM 4.5): a text, picture or media file's is the response's (HTML 7.6)
    std::string referrer;  // the referrer of the request it was loaded by, as sent (HTML 3.1.2 document.referrer)
    std::string characterSet = "UTF-8";  // the encoding it was decoded as (DOM 4.5)
    bool designMode = false;  // the whole document is editable (HTML 6.8.2)
    // The custom properties scripts registered (CSS.registerProperty()), in order; and all the registered ones as the
    // last styling had them, @property rules included (a script's registration wins)
    std::vector<PropertyRegistration> scriptProperties;
    std::unordered_map<std::string, PropertyRegistration> properties;
    Node* fullscreen = nullptr;  // the fullscreen element (WHATWG Fullscreen): the page shows it alone
    std::vector<Node*> topLayer;  // the top layer (CSS Position 4, 5): modal dialogs and popovers, last on top
    // what the next restyle has to do: everything (a change no element stands for), or the subtrees of the elements
    // marked styleDirty; sheetsMoved: a shadow root adopted other sheets (and is marked), so the rules are gathered again
    bool restyleAll = false, restyleSome = false, sheetsMoved = false;
    // (as it is parsed) where in the page each <script>'s text starts, which the places of its errors count from
    struct TextPlace {
        uint32_t line, column;
    };
    std::unordered_map<const Node*, TextPlace> scriptPlaces;
};

std::string text_content(const Node* n);

// The children an element is styled, laid out and painted with (the flat tree, CSS Scoping 3.1). Without shadow
// roots these are its own children. A host's are those of its shadow root, and inside a shadow tree every <slot>
// stands for the host's children assigned to it, or for its own when none are.
class FlatKids {
public:
    explicit FlatKids(const Node* n);
    size_t size() const { return plain_ ? plain_->size() : mixed_.size(); }
    Node* operator[](size_t i) const { return plain_ ? (*plain_)[i].get() : mixed_[i]; }
    struct It {
        const FlatKids* f;
        size_t i;
        Node* operator*() const { return (*f)[i]; }
        It& operator++() {
            ++i;
            return *this;
        }
        bool operator!=(const It& o) const { return i != o.i; }
    };
    It begin() const { return {this, 0}; }
    It end() const { return {this, size()}; }

private:
    const std::vector<std::unique_ptr<Node>>* plain_ = nullptr;
    std::vector<Node*> mixed_;
};
Node* shadow_root_of(const Node* n);            // the shadow root whose tree holds n, or null
Node* assigned_slot(const Node* n);             // the <slot> a child of a shadow host is assigned to, or null
Node* flat_parent(const Node* n);               // the parent in the flat tree: the slot of an assigned node, a shadow root's host
void assigned_nodes(const Node* slot, std::vector<Node*>& out);  // the host's children assigned to this slot
// What a slot shows (DOM 4.2.2.3, find flattened slottables): its assigned nodes, with slots among them replaced by
// what they show, or its own content when nothing is assigned
void flattened_slottables(const Node* slot, std::vector<Node*>& out);
extern int g_shadowRoots;  // shadow roots made so far in this process: while 0, every flat tree is the plain tree
// The size of a canvas's bitmap (HTML 4.12.5): its width or height attribute as a non-negative integer, 300 by 150
// when the attribute is missing or is not one
int canvas_dimension(const Node* canvas, bool height);

}  // namespace tb
