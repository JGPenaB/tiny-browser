#include <cfloat>
#include <cstdlib>
#include <deque>

#include "anim.h"
#include <cwctype>

#include "css.h"
#include "html.h"
#include "layout.h"

#include <icu.h>
#include "url.h"
#include "text.h"

namespace tb {

// A colour as an element paints it: its opacity, with that of its ancestors, makes it that much see-through.
static Color faded(Color c, const Style& s) {
    c.a *= s.alpha;
    return c;
}

// ---------------------------------------------------------------- form control helpers (shared with the shell)

WidgetKind widget_kind(const Node* n) {
    if (n->type != Node::T::Element) return WidgetKind::None;
    const std::string& nm = n->name;
    if (nm == "textarea") return WidgetKind::TextArea;
    if (nm == "select") return WidgetKind::Select;
    if (nm == "button") return WidgetKind::Button;
    if ((nm == "video" || nm == "audio") && n->ns == 0 && n->attr("controls")) return WidgetKind::Media;
    if (nm != "input") return WidgetKind::None;
    auto t = n->attr("type");
    std::string type = t ? lower(*t) : "text";
    if (type == "hidden") return WidgetKind::None;
    if (type == "checkbox") return WidgetKind::Check;
    if (type == "radio") return WidgetKind::Radio;
    if (type == "submit" || type == "button" || type == "reset" || type == "image" || type == "file" || type == "color") return WidgetKind::Button;
    if (type == "password") return WidgetKind::Password;
    return WidgetKind::Text;
}

static std::string collapse_ws(const std::string& s, size_t maxLen = 200) {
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
        if (out.size() >= maxLen) break;
    }
    return out;
}

std::wstring file_status(const Node* n) {
    size_t count = n->control ? n->control->fileNames.size() : 0;
    return count == 0 ? L"No file chosen" : count == 1 ? n->control->fileNames[0] : std::to_wstring(count) + L" files";
}

FileButtonBox file_button_box(const Node* n, TextSystem& ts) {
    FileButtonBox out;  // (none when its display is none)
    out.st = n->fileButton && n->fileButton->style ? n->fileButton->style.get() : nullptr;
    if (!out.st) return out;
    const Style& b = *out.st;
    out.textW = ts.width(b, widget_label(n));
    out.w = out.textW + std::max(0.f, b.padding[1].resolve(0)) + std::max(0.f, b.padding[3].resolve(0)) + b.border[1] + b.border[3];
    out.h = b.lh() + std::max(0.f, b.padding[0].resolve(0)) + std::max(0.f, b.padding[2].resolve(0)) + b.border[0] + b.border[2];
    out.gap = std::max(0.f, (n->style && n->style->rtl ? b.margin[3] : b.margin[1]).resolve(0));
    return out;
}

std::wstring widget_label(const Node* n) {
    std::string label;
    if (n->name == "input") {
        auto t = n->attr("type");
        std::string type = t ? lower(*t) : "text";
        if (auto v = n->attr("value")) label = *v;
        else if (type == "reset") label = "Reset";
        else if (type == "file")
            label = "Choose File";
        else if (type == "image") label = n->attr("alt") ? *n->attr("alt") : "Submit";
        else if (type == "submit") label = "Submit";
    } else {
        label = text_content(n);
    }
    return widen(collapse_ws(label));
}


namespace {

enum class BK : uint8_t { Block, Anon, Table, Row, Cell, Flex, Grid, Marker };

struct Mark {
    size_t d = 0, l = 0, b = 0, w = 0;
};

struct Box;

struct Item {
    enum K : uint8_t { Word, Space, Break, Image, Widget, Atomic, Gap, Float } k = Word;
    bool brk = false;  // a line break is allowed before this item
    std::wstring text;
    const Node* src = nullptr;  // Word, Space: the text node it is from, from UTF-16 offset srcOff
    uint32_t srcOff = 0;
    const Style* st = nullptr;
    Node* link = nullptr;
    Node* inl = nullptr;   // innermost inline element containing the item; a Gap's: the element it is an edge of
    Node* node = nullptr;  // replaced element (img / form control), or the <br> of a Break
    Color bg;              // Word, Space: ::first-line's background, on the first line
    uint8_t gapSide = 0;   // Gap: the side of its element's box it stands for, 1 the right or 3 the left
    float w = -1, h = 0, base = 0;
    int img = -1;
    int svg = -1;              // Image: an svg element, LayoutOut::svgs[svg]
    float aspect = 0;          // Image of an svg: its viewBox width / height, 0 when it has none
    float edge[4] = {};        // Image: border plus padding on each side (top right bottom left), inside w and h
    std::shared_ptr<Box> box;  // Atomic: inline-block / inline-flex; Float: the float, which the lines place where they reach it
    Mark m0, m1;
    uint8_t level = 0;  // its bidi embedding level (UAX #9): odd reads right to left
    uint8_t override = 0;  // inside unicode-bidi: bidi-override (or isolate-override): 1 left to right, 2 right to left
};

struct Box {
    BK kind = BK::Block;
    Node* node = nullptr;
    const Style* st = nullptr;
    std::vector<std::unique_ptr<Box>> kids;
    std::vector<std::unique_ptr<Box>> abs;  // positioned descendants whose containing block is this box
    // (Anon) positioned boxes whose static position is in these lines, with the index of the item they stand before
    std::vector<std::pair<size_t, Box*>> inlineAbs;
    Box* cb = nullptr;                      // nearest positioned ancestor
    Box* target = nullptr;                  // Marker: the out-of-flow box it stands in for
    std::vector<Node*> inl;
    std::vector<Item> items;
    bool itemsBuilt = false;
    float x = 0, y = 0, w = 0, h = 0;  // border box
    float m[4] = {}, b[4] = {}, p[4] = {};
    float firstBaseline = -1, lastBaseline = -1;  // (-1: none; CSS Align 3, 9.1)
    int span = 1;
    std::vector<Len> cols;  // Table: the widths its column elements give its first columns (auto: none)
    bool intrinsicDone = false;
    float minW = 0, maxW = 0;
    float contentMinW = 0;  // minW as the content alone makes it, before the box's own width and limits count
    size_t paintIdx = SIZE_MAX, clipIdx = SIZE_MAX;
    size_t outlineIdx = SIZE_MAX;  // the outline, drawn round the border box once its size is known
    size_t bgFirst = SIZE_MAX, bgEnd = SIZE_MAX;  // the background image items, then (at bgEnd) the borders over them
    float forcedW = -1, forcedH = -1;  // border-box size imposed by the parent formatting context
    float staticX = 0, staticY = 0;
    // in a right-to-left block, flex or grid container (CSS 2 10.3.7): the static position's right edge, where the
    // box's right margin edge goes when neither left nor right is given
    float staticRight = 0;
    bool staticRtl = false;
    bool fixed = false, oof = false, replaced = false;
    bool fillItem = false;  // (Anon inside a replaced wrapper) the image/control takes the wrapper's width
    bool topAbsorbed = false;  // its first child's top margin went into its own (collapsed through its top edge)
    bool firstLines = false;  // (Anon) its first line is the first line of its block: text-indent applies
    // (Anon, under ::first-line) what each item is off the first line, kept while it is drawn in its first-line style
    struct OwnItem {
        const Style* st;
        std::wstring text;
    };
    std::vector<OwnItem> ownItems;
    float naturalH = 0;  // the height of the content, whatever height the box itself was given
    // A box that clips its content: what it holds in the display list and the place kept for its scroll thumb.
    // placeScrolled() uses these once every box has its final size.
    Mark scroll0, scroll1;
    size_t thumbIdx = SIZE_MAX;
    // A subgrid (CSS Grid 2, section 9) in each axis it is subgridded in (0 rows, 1 columns), as its parent grid set
    // it when placing it: how many of the parent's tracks it spans (0: not subgridded), the names the parent's lines
    // there have, and the parent's gap there. Columns are sized before it is laid out: subCols holds where each of its
    // tracks starts and ends. Rows are sized after: what it lays out in them is kept in subItems, with the items of
    // the subgrids inside it that are subgridded in rows too, for the parent to size its rows by and then put there.
    int subSpan[2] = {0, 0};
    std::vector<std::vector<std::string>> subNames[2];
    float subParentGap[2] = {0, 0};
    std::vector<std::pair<float, float>> subCols;
    struct SubItem {
        Box* b;
        Mark m0, m1;
        int line[2];        // its rows, in the subgrid's
        float pre, post;    // its extra margins above and below: the subgrid's edges, or half the gaps' difference
        float outer;        // its margin box's height as laid out, before any stretching: what it asks of its rows
        float relY;         // its border box's top, from the subgrid's
        const Style* grid;  // the grid it is an item of (for its alignment); null for a subgrid, which is stretched
    };
    std::vector<SubItem> subItems;
};

struct Ctx {
    const LayoutInput& in;
    LayoutOut& out;
    // Laying out content in vertical or sideways writing (layoutTurned): its writing-mode, and the styles turned for it
    uint8_t turned = 0;
    std::deque<Style> turnedStyles;
    std::unordered_map<const Style*, const Style*> turnedOf;
    std::deque<Style> anonStyles;  // of the anonymous table boxes (anonStyle)
    std::vector<Node*> boxed;
    Box* root = nullptr;
    int layer = 0;
    float maxBottom = 0;
    std::vector<Box*> scrollers;  // the boxes that clip their content
    // The content height of the block whose lines are being laid out, when it is definite: what a percentage height
    // of a replaced element on those lines is resolved against (CSS 2 section 10.5). -1 when it is not definite.
    float lineBlockH = -1;
    // The floats of the block formatting context being laid out (CSS 2 9.5): their margin boxes, in document
    // coordinates. A box that makes a context of its own lays its floats out in a list of its own.
    struct Float {
        uint8_t side;  // 1 left, 2 right
        float x0, x1, y0, y1;
    };
    std::vector<Float>* floats = nullptr;
    // Stickily positioned boxes (CSS Position 3, 3.4) and what they painted: moved once the whole page is laid out
    struct Sticky {
        Box* b;
        Mark m0, m1;
    };
    std::vector<Sticky> stickies;
};

// The room the floats leave between x0 and x1 for something from y to y + h: [left, right]
std::pair<float, float> floatBand(const Ctx& c, float y, float h, float x0, float x1) {
    float L = x0, R = x1;
    if (!c.floats) return {L, R};
    for (const auto& f : *c.floats) {
        if (f.y1 <= y || f.y0 >= y + std::max(h, 0.01f) || f.x1 <= x0 || f.x0 >= x1) continue;
        if (f.side == 1) L = std::max(L, f.x1);
        else R = std::min(R, f.x0);
    }
    return {L, R};
}
// The first float bottom below y among the floats beside y: where the room can grow. Infinity when none is.
float nextFloatBottom(const Ctx& c, float y, float x0, float x1) {
    float best = INFINITY;
    if (!c.floats) return best;
    for (const auto& f : *c.floats)
        if (f.y1 > y && f.y0 <= y && f.x1 > x0 && f.x0 < x1) best = std::min(best, f.y1);
    return best;
}
// Where clearance puts a box (CSS 2 9.5.2): below the floats of the sides it clears
float clearBelow(const Ctx& c, uint8_t clear) {
    float y = -INFINITY;
    if (!c.floats || !clear) return y;
    for (const auto& f : *c.floats)
        if (f.side & clear) y = std::max(y, f.y1);
    return y;
}

Mark mark(Ctx& c) { return {c.out.items.size(), c.out.links.size(), c.boxed.size(), c.out.widgets.size()}; }

void shift(Ctx& c, const Mark& a, const Mark& e, float dx, float dy, size_t skipItem = SIZE_MAX, Node* skipNode = nullptr) {
    if (dx == 0 && dy == 0) return;
    for (size_t i = a.d; i < e.d && i < c.out.items.size(); ++i)
        if (i != skipItem) {
            c.out.items[i].x += dx;
            c.out.items[i].y += dy;
        }
    for (size_t i = a.l; i < e.l && i < c.out.links.size(); ++i) {
        c.out.links[i].x += dx;
        c.out.links[i].y += dy;
    }
    for (size_t i = a.b; i < e.b && i < c.boxed.size(); ++i)
        if (c.boxed[i] != skipNode) {
            c.boxed[i]->bx += dx;
            c.boxed[i]->by += dy;
        }
    for (size_t i = a.w; i < e.w && i < c.out.widgets.size(); ++i) {
        c.out.widgets[i].x += dx;
        c.out.widgets[i].y += dy;
    }
}

void rollback(Ctx& c, const Mark& m) {
    while (!c.stickies.empty() && c.stickies.back().m0.d >= m.d) c.stickies.pop_back();
    while (!c.scrollers.empty() && c.scrollers.back()->clipIdx != SIZE_MAX && c.scrollers.back()->clipIdx >= m.d) c.scrollers.pop_back();
    for (size_t i = m.b; i < c.boxed.size(); ++i) c.boxed[i]->hasBox = false;
    c.boxed.resize(m.b);
    c.out.items.resize(m.d);
    c.out.links.resize(m.l);
    c.out.widgets.resize(m.w);
}

size_t push(Ctx& c, DItem&& d) {
    d.layer = (int16_t)std::clamp(c.layer, -30000, 32000);
    c.out.items.push_back(std::move(d));
    return c.out.items.size() - 1;
}

// The top layer of the document being laid out (CSS Position 4, 5): its elements are laid out as the root's last
// children, each over its ::backdrop, and not where they are in the tree
const std::vector<Node*>* g_topLayer = nullptr;
const Node* g_layoutRoot = nullptr;
// Where an element (or its ::backdrop) is in the top layer: the paint layer above everything else the page has
int topLayerRank(const Node* n) {
    if (!g_topLayer) return -1;
    bool backdrop = n->name == "::backdrop";
    const Node* e = backdrop ? n->parent : n;
    for (size_t i = 0; i < g_topLayer->size(); ++i)
        if ((*g_topLayer)[i] == e) return 31000 + (int)i * 2 + (backdrop ? 0 : 1);
    return -1;
}
bool renderedAncestors(const Node* e) {  // an element of the top layer is rendered only when its ancestors are
    for (const Node* a = e->parent; a && a->type == Node::T::Element; a = a->parent)
        if (!a->style || a->style->display == Display::None) return false;
    return e->style && e->style->display != Display::None;
}

// The nodes an element's child boxes are made for (CSS Display 3, 2.5): its flat-tree children, where an element with
// display: contents stands for its own children (and its ::before and ::after), as deep as such elements go
class BoxKids {
public:
    explicit BoxKids(const Node* n) : flat_(n) {
        if (closed_details(n)) {  // HTML 15.5.4: the rest of a closed details element is not rendered
            for (Node* k : flat_)
                if (k->name == "::before" || k->name == "::after" || details_of_summary(k)) list_.push_back(k);
            useList_ = true;
        } else
            for (Node* k : flat_)
                if (isContents(k)) {
                    expand(n, 0);
                    useList_ = true;
                    break;
                }
        // the top layer's elements leave their place; the root takes them, last
        bool root = n == g_layoutRoot && g_topLayer && !g_topLayer->empty(), overlaid = false;
        for (size_t i = 0; i < size() && !overlaid; ++i) overlaid = (*this)[i]->overlay & TL_InTopLayer;
        if (!root && !overlaid) return;
        std::vector<Node*> kept;
        for (size_t i = 0; i < size(); ++i)
            if (!((*this)[i]->overlay & TL_InTopLayer)) kept.push_back((*this)[i]);
        if (root)
            for (Node* e : *g_topLayer) {
                if (!renderedAncestors(e)) continue;
                if (e->backdrop) kept.push_back(e->backdrop.get());
                kept.push_back(e);
            }
        list_ = std::move(kept);
        useList_ = true;
    }
    size_t size() const { return useList_ ? list_.size() : flat_.size(); }
    Node* operator[](size_t i) const { return useList_ ? list_[i] : flat_[i]; }
    struct It {
        const BoxKids* b;
        size_t i;
        Node* operator*() const { return (*b)[i]; }
        It& operator++() {
            ++i;
            return *this;
        }
        bool operator!=(const It& o) const { return i != o.i; }
    };
    It begin() const { return {this, 0}; }
    It end() const { return {this, size()}; }

private:
    static bool isContents(const Node* k) { return k->type == Node::T::Element && k->style && k->style->display == Display::Contents; }
    void expand(const Node* n, int depth) {
        for (Node* k : FlatKids(n)) {
            if (isContents(k) && depth < 64) expand(k, depth + 1);
            else list_.push_back(k);
        }
    }
    FlatKids flat_;
    std::vector<Node*> list_;
    bool useList_ = false;
};

bool blockLevel(Display d) {
    return d == Display::Block || d == Display::ListItem || d == Display::Table || d == Display::RowGroup ||
           d == Display::Row || d == Display::Cell || d == Display::Flex || d == Display::Grid;
}
bool isAbs(const Style* s) { return s->position == 2 || s->position == 3; }

bool containsBlock(const Node* n, int depth = 0) {
    if (depth > 48) return false;
    for (Node* k : BoxKids(n)) {
        if (k->type != Node::T::Element || !k->style) continue;
        Display d = k->style->display;
        if (d == Display::None || isAbs(k->style.get()) || k->style->floatSide) continue;  // (out of flow)
        if (blockLevel(d)) return true;
        if (d == Display::Inline && containsBlock(k, depth + 1)) return true;
    }
    return false;
}

std::unique_ptr<Box> mk(BK k, Node* n) {
    auto b = std::make_unique<Box>();
    b->kind = k;
    b->node = n;
    b->st = n ? n->style.get() : nullptr;
    return b;
}

std::unique_ptr<Box> buildBox(Ctx& c, Node* e, Box* cb);
void flow(Ctx& c, Box& box, Node* e, Box* cb);

// Registers an absolutely/fixed positioned element with its containing block.
Box* addAbs(Ctx& c, Node* n, Box* cb) {
    auto a = buildBox(c, n, cb);
    a->fixed = n->style->position == 3;
    // A transformed or filtered ancestor other than the root holds fixed boxes too (CSS Transforms 1, section 2;
    // Filter Effects 1, 5): they are then placed like absolutely positioned ones, inside it.
    for (Box* k = cb; a->fixed && k; k = k->cb)
        if (k->st && (k->st->transformContainer() || ((k->st->filter || k->st->backdropFilter) && k != c.root))) {
            a->fixed = false;
            cb = k;
        }
    if (a->fixed) c.out.fixed = true;
    a->oof = true;
    Box* raw = a.get();
    Box* owner = (a->fixed || !cb) ? c.root : cb;
    owner->abs.push_back(std::move(a));
    return raw;
}

std::unique_ptr<Box> anonFor(Box& parent, Node* e, std::vector<Node*>&& run, Box* cb) {
    auto a = std::make_unique<Box>();
    a->kind = BK::Anon;
    a->node = e;
    a->st = parent.st;
    a->inl = std::move(run);
    a->cb = cb;
    return a;
}

bool meaningfulRun(const std::vector<Node*>& run, bool pre) {
    for (Node* n : run) {
        if (n->type != Node::T::Text) return true;
        if (pre && !n->text.empty()) return true;
        for (char ch : n->text)
            if (!isws(ch)) return true;
    }
    return false;
}

// ---- The anonymous table boxes (CSS 2 17.2.1): a table's content that is not part of a table goes in an anonymous
// row and cell, a row's in an anonymous cell, and rows and cells outside a table in an anonymous table. An anonymous
// box inherits from the box it is made in and has the initial value of every other property.
const Style* anonStyle(Ctx& c, const Style* parent, Display d) {
    Style& s = c.anonStyles.emplace_back();
    if (parent) inherit_style(s, *parent);
    s.display = d;
    for (float& w : s.border) w = 0;  // (border-style none: the widths compute to 0)
    return &s;
}
bool blankText(const Node* n) {
    if (n->type != Node::T::Text) return false;
    for (char ch : n->text)
        if (!isws(ch)) return false;
    return true;
}
bool tableInternal(const Node* n) {  // a row group, row or cell (out-of-flow ones were blockified)
    return n->type == Node::T::Element && n->style && internal_table(n->style->display);
}
template <class Nodes> void flowNodes(Ctx& c, Box& box, Node* e, const Nodes& nodes, Box* cb);

void addCell(Ctx& c, Box& row, Node* cc, Box* cb) {
    auto cell = mk(BK::Cell, cc);
    cell->cb = cb;
    if (auto cs = cc->attr("colspan")) cell->span = std::clamp(atoi(cs->c_str()), 1, 64);
    flow(c, *cell, cc, cc->style->position != 0 ? cell.get() : cb);
    row.kids.push_back(std::move(cell));
}
// An anonymous cell round `run`, the content of `in` that is not a cell; nothing when that is only white space
void addAnonCell(Ctx& c, Box& row, Node* in, std::vector<Node*>& run, const Style* parent, Box* cb) {
    if (!run.empty() && meaningfulRun(run, false)) {
        auto cell = mk(BK::Cell, nullptr);
        cell->st = anonStyle(c, parent, Display::Cell);
        cell->cb = cb;
        flowNodes(c, *cell, in, run, cb);
        row.kids.push_back(std::move(cell));
    }
    run.clear();
}
// The children of a row (or of an element shown as one): its cells, and what is between them in anonymous cells
void addRowCells(Ctx& c, Box& row, Node* e, Box* cb) {
    std::vector<Node*> run;
    for (Node* k : BoxKids(e)) {
        if (k->type == Node::T::Text) {
            run.push_back(k);
            continue;
        }
        if (k->type != Node::T::Element || !k->style || k->style->display == Display::None || isAbs(k->style.get())) continue;
        if (k->style->display == Display::Cell) {
            addAnonCell(c, row, e, run, row.st, cb);
            addCell(c, row, k, cb);
        } else
            run.push_back(k);
    }
    addAnonCell(c, row, e, run, row.st, cb);
}
// The rows of table `t` from the nodes of `in` (its children, or a row group's): rows as they are, row groups' rows
// (in a table, not in another row group), and the rest in anonymous rows, a cell as it is and anything else in an
// anonymous cell. (Captions and positioned children are left out.)
// The columns a col or colgroup element of table `t` stands for (HTML 4.9.3 and 4.9.4; CSS 2 17.2): a colgroup's
// cols, or as many as its span says; each as wide as the element says (CSS 2 17.5.2)
void addColumns(Box& t, const Node* e) {
    if (e->name == "colgroup") {
        bool cols = false;
        for (auto& k : e->kids)
            if (k->type == Node::T::Element && k->name == "col") cols = true, addColumns(t, k.get());
        if (cols) return;
    }
    const std::string* a = e->attr("span");
    int span = a ? std::clamp(atoi(a->c_str()), 1, 1000) : 1;  // (a span that is not a number above 0 is 1)
    t.cols.insert(t.cols.end(), span, e->style ? e->style->width : Len{});
}
template <class Nodes> void collectRows(Ctx& c, Box& t, Node* in, const Nodes& nodes, Box* cb, bool inGroup = false) {
    Box* anonRow = nullptr;
    std::vector<Node*> run;
    auto row = [&]() -> Box& {
        if (!anonRow) {
            auto r = mk(BK::Row, nullptr);
            anonRow = r.get();
            t.kids.push_back(std::move(r));
        }
        return *anonRow;
    };
    auto endRun = [&] {
        if (!run.empty() && meaningfulRun(run, false)) addAnonCell(c, row(), in, run, t.st, cb);
        run.clear();
    };
    for (Node* e : nodes) {
        if (e->type == Node::T::Text) {
            run.push_back(e);
            continue;
        }
        if (e->type != Node::T::Element || !e->style) continue;
        if (!inGroup && (e->name == "col" || e->name == "colgroup") && e->ns == 0) {
            addColumns(t, e);
            continue;
        }
        Display d = e->style->display;
        if (d == Display::None || e->name == "caption" || isAbs(e->style.get())) continue;
        if (d == Display::Row || (d == Display::RowGroup && !inGroup)) {
            endRun();
            anonRow = nullptr;
            if (d == Display::RowGroup) {
                collectRows(c, t, e, BoxKids(e), cb, true);
                continue;
            }
            auto r = mk(BK::Row, e);
            addRowCells(c, *r, e, cb);
            t.kids.push_back(std::move(r));
        } else if (d == Display::Cell) {
            endRun();
            addCell(c, row(), e, cb);
        } else
            run.push_back(e);
    }
    endRun();
}

// Children of a flex container: every element is blockified into its own item, text runs become anonymous items.
void flexKids(Ctx& c, Box& box, Node* e, Box* cb) {
    std::vector<Node*> run;
    auto flush = [&] {
        if (!run.empty() && meaningfulRun(run, false)) box.kids.push_back(anonFor(box, e, std::move(run), cb));
        run.clear();
    };
    for (Node* n : BoxKids(e)) {
        if (n->type == Node::T::Text) {
            run.push_back(n);
            continue;
        }
        if (n->type != Node::T::Element || !n->style || n->style->display == Display::None) continue;
        flush();
        if (isAbs(n->style.get())) {
            auto mkr = mk(BK::Marker, nullptr);
            mkr->target = addAbs(c, n, cb);
            box.kids.push_back(std::move(mkr));
            continue;
        }
        if (n->name == "br") continue;
        box.kids.push_back(buildBox(c, n, cb));
    }
    flush();
}

std::unique_ptr<Box> buildBox(Ctx& c, Node* e, Box* cb) {
    Display d = e->style->display;
    BK k = d == Display::Table                                   ? BK::Table
           : (d == Display::Flex || d == Display::InlineFlex) ? BK::Flex
           : (d == Display::Grid || d == Display::InlineGrid) ? BK::Grid
                                                              : BK::Block;
    bool repl = replaced_like(e);
    if (repl) k = BK::Block;
    auto b = mk(k, e);
    b->cb = cb;
    if (!c.root) c.root = b.get();
    // a positioned, transformed or filtered box holds its absolutely positioned descendants (CSS Transforms 1, 2;
    // Filter Effects 1, 5 and 2, 3)
    Box* inner = (e->style->position != 0 || e->style->transformContainer() || e->style->filter || e->style->backdropFilter || c.root == b.get())
                     ? b.get()
                     : cb;
    if (repl) {
        // A block-level or flex-item replaced element: wrap the element itself in an anonymous line box.
        b->replaced = true;
        std::vector<Node*> run{e};
        auto a = anonFor(*b, e, std::move(run), inner);
        a->st = (e->parent && e->parent->style) ? e->parent->style.get() : e->style.get();
        a->fillItem = true;
        b->kids.push_back(std::move(a));
    } else if (k == BK::Table) {
        collectRows(c, *b, e, BoxKids(e), inner);
    } else if (k == BK::Flex || k == BK::Grid) {  // flex items and grid items are made the same way
        flexKids(c, *b, e, inner);
    } else {
        flow(c, *b, e, inner);
    }
    return b;
}

void flow(Ctx& c, Box& box, Node* e, Box* cb) { flowNodes(c, box, e, BoxKids(e), cb); }
// Lays out `nodes`, the children of `e` (or some of them, in an anonymous cell), in block box `box`
template <class Nodes> void flowNodes(Ctx& c, Box& box, Node* e, const Nodes& nodes, Box* cb) {
    std::vector<Node*> run;
    bool pre = box.st && (box.st->whiteSpace == 1 || box.st->whiteSpace == 3);
    auto flush = [&] {
        if (!run.empty() && meaningfulRun(run, pre)) {
            bool firstInBlock = true;
            for (auto& k : box.kids) firstInBlock = firstInBlock && k->kind == BK::Marker;
            box.kids.push_back(anonFor(box, e, std::move(run), cb));
            box.kids.back()->firstLines = firstInBlock;
        }
        run.clear();
    };
    for (size_t i = 0; i < nodes.size(); ++i) {
        Node* n = nodes[i];
        if (n->type == Node::T::Text) {
            run.push_back(n);
            continue;
        }
        if (n->type != Node::T::Element || !n->style) continue;
        Display d = n->style->display;
        if (d == Display::None) continue;
        if (tableInternal(n)) {
            // rows and cells outside a table: an anonymous table holds them and those next to them, with the white
            // space and hidden elements between them
            flush();
            size_t last = i;
            for (size_t j = i + 1; j < nodes.size(); ++j) {
                Node* k = nodes[j];
                bool hidden = k->type == Node::T::Comment || blankText(k) ||
                              (k->type == Node::T::Element && (!k->style || k->style->display == Display::None));
                if (tableInternal(k)) last = j;
                else if (!hidden) break;
            }
            std::vector<Node*> parts;
            for (; i <= last; ++i) parts.push_back(nodes[i]);
            --i;
            auto table = mk(BK::Table, nullptr);
            table->st = anonStyle(c, box.st, Display::Table);
            table->cb = cb;
            collectRows(c, *table, e, parts, cb);
            box.kids.push_back(std::move(table));
            continue;
        }
        if (isAbs(n->style.get())) {
            // its static position (CSS 2 10.3.7): one that was inline-level stands in the line among the content round
            // it, which the lines record; one that was a block goes below the lines before it
            if (n->style->inlineOrigin && meaningfulRun(run, pre)) {
                run.push_back(n);
                continue;
            }
            flush();
            auto mkr = mk(BK::Marker, nullptr);
            mkr->target = addAbs(c, n, cb);
            box.kids.push_back(std::move(mkr));
            continue;
        }
        // a float after inline content goes on among it, and the lines place it where they reach it (CSS 2 9.5.1)
        if (n->style->floatSide && meaningfulRun(run, pre)) {
            run.push_back(n);
            continue;
        }
        if (blockLevel(d) || (d == Display::Inline && containsBlock(n))) {
            flush();
            box.kids.push_back(buildBox(c, n, cb));
        } else {
            run.push_back(n);
        }
    }
    flush();
}

void edges(Box& b, float cw) {
    if (b.kind == BK::Anon || b.kind == BK::Marker || !b.st) {
        for (int i = 0; i < 4; ++i) b.m[i] = b.b[i] = b.p[i] = 0;
        return;
    }
    const Style& s = *b.st;
    for (int i = 0; i < 4; ++i) {
        b.m[i] = (b.kind == BK::Cell || b.kind == BK::Row) ? 0 : s.margin[i].resolve(cw);
        b.p[i] = (b.kind == BK::Row || b.replaced) ? 0 : std::max(0.f, s.padding[i].resolve(cw));
        b.b[i] = (b.kind == BK::Row || b.replaced) ? 0 : s.border[i];
    }
}

float hpbOf(const Box& b) { return b.b[1] + b.b[3] + b.p[1] + b.p[3]; }
float vpbOf(const Box& b) { return b.b[0] + b.b[2] + b.p[0] + b.p[2]; }

float collapse(float a, float b) {
    if (a >= 0 && b >= 0) return std::max(a, b);
    if (a < 0 && b < 0) return std::min(a, b);
    return a + b;
}
// Whether a block's margin on one side (0 top, 2 bottom) adjoins its first or last in-flow child's (CSS 2 8.3.1): a
// block box in normal flow that makes no formatting context of its own and has no border or padding on that side
bool collapsesWithKids(const Box& b, int side) {
    if (b.kind != BK::Block || b.replaced || b.oof || !b.st || !b.node) return false;
    const Style* s = b.st;
    if (s->floatSide || s->position == 2 || s->position == 3 || s->scrollContainer() || s->flowRoot) return false;
    // an inline element that holds a block is laid out as a block box here: its line boxes are empty around the
    // block, so margins collapse through it as through a block (CSS 2 9.2.1.1, 9.4.2)
    if (s->display != Display::Block && s->display != Display::ListItem && s->display != Display::Inline) return false;
    return b.b[side] <= 0 && b.p[side] <= 0;
}
// The top margin of a block's first in-flow child, and of that one's first child..., as far as they collapse
// through the block's top edge; `found` tells whether there was a block child to collapse with at all
float absorbedTop(Box& b, float cw, bool& found) {
    found = false;
    if (!collapsesWithKids(b, 0)) return 0;
    float inner = std::max(0.f, cw - b.m[1] - b.m[3] - hpbOf(b));
    for (auto& k : b.kids) {
        if (k->kind == BK::Marker) continue;
        if (k->kind == BK::Anon) return 0;  // a line box: the margin stops at inline content
        const Style* ks = k->st;
        if (ks && (ks->floatSide || ks->position == 2 || ks->position == 3)) continue;
        edges(*k, inner);
        found = true;
        bool deeper;
        return collapse(k->m[0], absorbedTop(*k, inner, deeper));
    }
    return 0;
}

void setBox(Ctx& c, Node* n, float x, float y, float w, float h) {
    if (!n) return;
    if (!n->hasBox) {
        n->hasBox = true;
        c.boxed.push_back(n);
        for (float& p : n->pad) p = 0;
    }
    n->bx = x;
    n->by = y;
    n->bw = w;
    n->bh = h;
    n->layer = (int16_t)std::clamp(c.layer, -30000, 32000);
}

void unionBox(Ctx& c, Node* n, float x, float y, float w, float h) {
    if (n->style && n->style->display == Display::Contents) return;  // (it makes no box: CSS Display 3, 2.5)
    if (!n->hasBox) {
        setBox(c, n, x, y, w, h);
        return;
    }
    float r = std::max(n->bx + n->bw, x + w), bt = std::max(n->by + n->bh, y + h);
    n->bx = std::min(n->bx, x);
    n->by = std::min(n->by, y);
    n->bw = r - n->bx;
    n->bh = bt - n->by;
}

// The background image items and the borders over them have the box's own geometry
void syncBackground(Ctx& c, Box& b) {
    if (b.bgFirst == SIZE_MAX || b.paintIdx == SIZE_MAX) return;
    const DItem& box = c.out.items[b.paintIdx];
    for (size_t i = b.bgFirst; i <= b.bgEnd && i < c.out.items.size(); ++i) {
        c.out.items[i].x = box.x;
        c.out.items[i].y = box.y;
        c.out.items[i].w = box.w;
        c.out.items[i].h = box.h;
    }
}

void setHeight(Ctx& c, Box& b, float h) {
    if (b.outlineIdx != SIZE_MAX) c.out.items[b.outlineIdx].h += h - b.h;
    b.h = h;
    if (b.paintIdx != SIZE_MAX) c.out.items[b.paintIdx].h = h;
    syncBackground(c, b);
    if (b.clipIdx != SIZE_MAX) c.out.items[b.clipIdx].h = std::max(0.f, h - b.b[0] - b.b[2]);
    if (b.node && b.kind != BK::Anon) b.node->bh = h;
}

// The baselines a block container takes from an in-flow block-level child (CSS Align 3, 9.1): its first from the first
// child that has one, its last from the last. A replaced box has none. A table gives no last one, as that is only asked
// for an inline-block's, which skips what table boxes give (the legacy quirk). A block that is a scroll container has
// its last at its bottom margin edge (the legacy rule). (A flex or grid container's last is taken to be its first.)
void takeBaselines(Box& b, const Box& k) {
    if (k.replaced) return;
    if (b.firstBaseline < 0 && k.firstBaseline >= 0) b.firstBaseline = k.firstBaseline;
    const Style* ks = k.kind != BK::Anon && k.node ? k.node->style.get() : nullptr;
    if (k.kind == BK::Block && ks && ks->scrollContainer()) b.lastBaseline = k.y + k.h + k.m[2];
    else if (k.kind == BK::Flex || k.kind == BK::Grid) {
        if (k.firstBaseline >= 0) b.lastBaseline = k.firstBaseline;
    } else if (k.kind != BK::Table && k.lastBaseline >= 0)
        b.lastBaseline = k.lastBaseline;
}

void moveBox(Ctx& c, Box& b, const Mark& a, const Mark& e, float dx, float dy) {
    if (dx == 0 && dy == 0) return;
    shift(c, a, e, dx, dy);
    b.x += dx;
    b.y += dy;
    if (b.firstBaseline >= 0) b.firstBaseline += dy;
    if (b.lastBaseline >= 0) b.lastBaseline += dy;
}

// ---------------------------------------------------------------- inline items

bool isCjk(wchar_t c) {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x3000 && c <= 0x303F);
}

std::wstring transformText(std::wstring s, uint8_t tt) {
    if (tt == 1)
        for (auto& c : s) c = (wchar_t)towupper(c);
    else if (tt == 2)
        for (auto& c : s) c = (wchar_t)towlower(c);
    else if (tt == 3) {
        bool start = true;
        for (auto& c : s) {
            if (iswspace(c))
                start = true;
            else if (start) {
                c = (wchar_t)towupper(c);
                start = false;
            }
        }
    }
    return s;
}

bool atomicLike(Item::K k) { return k == Item::Image || k == Item::Widget || k == Item::Atomic; }

void addText(Box& b, const std::string& utf8, const Style* st, Node* link, Node* inl, const Node* src = nullptr) {
    std::wstring w = widen(utf8);
    if (st->textTransform) w = transformText(std::move(w), st->textTransform);
    uint8_t ws = st->whiteSpace;
    size_t from = 0;  // where in w the item being pushed starts
    // the item the text follows, past the edges of inline boxes and floats: they neither end a run of spaces nor stop
    // a break
    auto before = [&]() -> const Item* {
        for (size_t k = b.items.size(); k-- > 0;)
            if (b.items[k].k != Item::Gap && b.items[k].k != Item::Float) return &b.items[k];
        return nullptr;
    };
    auto pushItem = [&](Item::K k, std::wstring t, bool brk) {
        Item it;
        it.k = k;
        it.src = src;
        it.srcOff = (uint32_t)from;
        it.text = std::move(t);
        it.st = st;
        it.link = link;
        it.inl = inl;
        it.brk = brk;
        b.items.push_back(std::move(it));
    };
    if (ws == 1 || ws == 3) {
        std::wstring cur;
        size_t curFrom = 0;
        bool brkNext = !before() || before()->k == Item::Break;
        auto flushw = [&] {
            if (!cur.empty()) {
                from = curFrom;
                pushItem(Item::Word, cur, brkNext || ws == 3);
                brkNext = false;
                cur.clear();
            }
        };
        for (size_t at = 0; at < w.size(); ++at) {
            wchar_t ch = w[at];
            if (cur.empty()) curFrom = at;
            if (ch == L'\r') continue;
            if (ch == L'\n') {
                flushw();
                from = at;
                pushItem(Item::Break, L"", true);
                brkNext = true;
                continue;
            }
            if (ch == L'\t') {
                cur.append(4, L' ');
                continue;
            }
            cur += ch;
            if (ws == 3 && ch == L' ') flushw();
        }
        flushw();
        return;
    }
    auto isSp = [](wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r' || ch == L'\f'; };
    size_t i = 0, n = w.size();
    while (i < n) {
        wchar_t ch = w[i];
        from = i;
        if (isSp(ch)) {
            if (ws == 4 && ch == L'\n') {
                pushItem(Item::Break, L"", true);
                ++i;
                continue;
            }
            if (const Item* p = before(); p && p->k != Item::Space && p->k != Item::Break) pushItem(Item::Space, L" ", false);
            ++i;
            continue;
        }
        size_t j = i;
        if (isCjk(ch))
            j = i + 1;
        else
            while (j < n && !isSp(w[j]) && !isCjk(w[j])) ++j;
        const Item* p = before();
        bool brk = !p || p->k == Item::Space || p->k == Item::Break || isCjk(ch) || atomicLike(p->k) || (!p->text.empty() && isCjk(p->text.back()));
        pushItem(Item::Word, w.substr(i, j - i), brk);
        i = j;
    }
}

// The box-shadow list a box paints (null for none), with currentcolor turned into the element's colour
static std::shared_ptr<const Shadows> boxShadows(const Style& s) {
    if (!s.boxShadow) return nullptr;
    auto list = std::make_shared<Shadows>(*s.boxShadow);
    for (auto& sh : *list) {
        if (sh.currentColor) sh.c = s.color;
        sh.c = faded(sh.c, s);
    }
    return list;
}
// The border and padding around a replaced element's content on each side, top right bottom left (CSS 2, 8.1). A
// percentage padding counts as 0.
static void replacedEdges(const Style* s, float e[4]) {
    for (int i = 0; i < 4; ++i) e[i] = s->border[i] + std::max(0.f, s->padding[i].resolve(0));
}
// The content size a replaced element's own width or height gives, -1 for none: what `width: 100px` leaves for the
// content after `box-sizing: border-box` takes the edges out
static float replacedSize(const Style* s, const Len& l, float edges) {
    if (l.u != Len::Px) return -1;
    return s->borderBox ? std::max(0.f, l.v - edges) : l.v;
}

// A style as the layout of vertical or sideways content reads it (CSS Writing Modes 4, 6): that content is laid out as
// if it were horizontal, block-start on top and inline-start on the left, so each box's sides are exchanged for those
// (margins, borders, padding, insets) and its width and height for each other; what it lays out is turned back after
// (layoutTurned)
const Style* turnedStyle(Ctx& c, const Style* s) {
    if (!s || !c.turned) return s;
    if (auto it = c.turnedOf.find(s); it != c.turnedOf.end()) return it->second;
    // which physical side each laid-out side is (top right bottom left), for each writing mode
    static const int from[5][4] = {{0, 1, 2, 3}, {1, 2, 3, 0}, {3, 2, 1, 0}, {1, 2, 3, 0}, {3, 0, 1, 2}};
    const int* q = from[c.turned];
    Style& t = c.turnedStyles.emplace_back(*s);
    for (int k = 0; k < 4; ++k) {
        t.margin[k] = s->margin[q[k]];
        t.padding[k] = s->padding[q[k]];
        t.border[k] = s->border[q[k]];
        t.borderStyle[k] = s->borderStyle[q[k]];
        t.borderColor[k] = s->borderColor[q[k]];
        t.inset[k] = s->inset[q[k]];
    }
    std::swap(t.width, t.height);
    std::swap(t.minWidth, t.minHeight);
    std::swap(t.maxWidth, t.maxHeight);
    std::swap(t.widthKw, t.heightKw);
    c.turnedOf[s] = &t;
    c.turnedOf[&t] = &t;
    return &t;
}
// A box and the boxes in it with their styles turned, and what was measured with the others forgotten
void turnTree(Ctx& c, Box& b) {
    b.st = turnedStyle(c, b.st);
    b.intrinsicDone = false;
    if (b.itemsBuilt) {
        b.items.clear();
        b.inlineAbs.clear();
        b.itemsBuilt = false;
    }
    for (auto& k : b.kids) turnTree(c, *k);
    for (auto& k : b.abs) turnTree(c, *k);
}

SvgImage svgFilters(Ctx& c, SvgImage img);

int listImageOf(Ctx& c, const Style& s);

// Whether a box has a background image to paint: a layer that is not none
bool hasBackgroundImage(const Style& s) {
    return s.bgImages && std::any_of(s.bgImages->images.begin(), s.bgImages->images.end(), [](const BgImage& im) { return im.k != BgImage::None; });
}

// What a box paints under its content (CSS Backgrounds 3): its colour with the outer shadows, its image layers (the
// last first, 2.2) and then the borders and inset shadows over them; bw and pad are its border and padding widths.
// Returns the first item. With images, [bgFirst, bgEnd) are their items and the borders' follows; else both SIZE_MAX.
// The items get their box (the border box) later.
size_t pushDecoration(Ctx& c, const Style& s, const float bw[4], const float pad[4], std::shared_ptr<const Radii> radii, size_t& bgFirst,
                      size_t& bgEnd) {
    // the colour is clipped as the bottom layer is (CSS Backgrounds 3, 3.10): inside the borders or the padding, it is
    // painted as a layer of its own
    size_t bottom = s.bgImages ? std::max<size_t>(1, s.bgImages->images.size()) - 1 : 0;
    uint8_t colourClip = s.bgImages && !s.bgImages->clip.empty() ? s.bgImages->clip[bottom % s.bgImages->clip.size()] : 0;
    bool clippedColour = !s.bg.transparent() && (colourClip == 1 || colourClip == 2);
    bool layers = hasBackgroundImage(s) || clippedColour;
    std::shared_ptr<const Shadows> shadows = boxShadows(s);
    auto layerPaint = [&](size_t layer) {
        auto paint = std::make_shared<BgPaint>();
        paint->bg = s.bgImages;
        paint->layer = layer;
        paint->radii = radii;
        for (int k = 0; k < 4; ++k) {
            paint->b[k] = bw[k];
            paint->p[k] = pad[k];
        }
        return paint;
    };
    DItem d;
    d.k = DItem::K::Box;
    d.shadows = shadows;
    d.shadowParts = layers ? 1 : 3;
    d.c = clippedColour ? Color{0, 0, 0, 0} : faded(s.bg, s);
    d.radii = radii;
    for (int i = 0; i < 4; ++i) {
        d.bw[i] = layers ? 0 : bw[i];  // with images over the colour, the borders come after them
        d.bc[i] = faded(s.borderColor[i], s);
        d.bs[i] = s.borderStyle[i];
    }
    size_t first = push(c, std::move(d));
    bgFirst = bgEnd = SIZE_MAX;
    if (!layers) return first;
    bgFirst = c.out.items.size();
    if (clippedColour) {
        DItem colour;
        colour.k = DItem::K::Background;
        colour.c = faded(s.bg, s);
        auto paint = layerPaint(bottom);
        paint->colour = true;
        colour.bg = std::move(paint);
        push(c, std::move(colour));
    }
    for (size_t i = s.bgImages->images.size(); i-- > 0;) {
        const BgImage& im = s.bgImages->images[i];
        if (im.k == BgImage::None) continue;
        auto paint = layerPaint(i);
        if (im.k == BgImage::Url && c.in.imgByUrl) {
            auto it = c.in.imgByUrl->find(resolve_url(c.in.doc->baseUrl, im.url));
            if (it != c.in.imgByUrl->end()) paint->img = it->second;
            if (paint->img < 0) continue;  // not here yet
        }
        DItem bgItem;
        bgItem.k = DItem::K::Background;
        bgItem.c = Color{0, 0, 0, s.alpha};
        bgItem.bg = std::move(paint);
        push(c, std::move(bgItem));
    }
    bgEnd = c.out.items.size();
    DItem borders;  // the borders over the images
    borders.k = DItem::K::Box;
    borders.radii = std::move(radii);
    borders.shadows = std::move(shadows);
    borders.shadowParts = 2;
    for (int i = 0; i < 4; ++i) {
        borders.bw[i] = bw[i];
        borders.bc[i] = faded(s.borderColor[i], s);
        borders.bs[i] = s.borderStyle[i];
    }
    push(c, std::move(borders));
    return first;
}

// The width of one side of an inline element's box: its border and padding, and its margin too when asked
float inlineEdge(const Style& s, int side, bool margin) {
    return (margin ? std::max(0.f, s.margin[side].resolve(0)) : 0.f) + s.border[side] + std::max(0.f, s.padding[side].resolve(0));
}
// Whether an inline element's box shows: a background, a border or a shadow
bool paintsInlineBox(const Style& s) {
    return !s.hidden && (!s.bg.transparent() || hasBackgroundImage(s) || s.border[0] > 0 || s.border[1] > 0 ||
                         s.border[2] > 0 || s.border[3] > 0 || boxShadows(s));
}

void walk(Ctx& c, Box& b, Node* n, const Style* st, Node* link, Node* inl) {
    if (n->type == Node::T::Text) {
        addText(b, n->text, st, link, inl, n);
        return;
    }
    if (n->type != Node::T::Element || !n->style) return;
    const Style* s = turnedStyle(c, n->style.get());
    if (s->display == Display::None) return;
    if (isAbs(s) && n != b.node) {
        b.inlineAbs.push_back({b.items.size(), addAbs(c, n, b.cb)});
        return;
    }
    if (s->floatSide && n != b.node) {
        Item it;
        it.k = Item::Float;
        it.st = s;
        it.node = n;
        it.inl = inl;
        it.w = 0;
        it.box = std::shared_ptr<Box>(buildBox(c, n, b.cb).release());
        if (c.turned) turnTree(c, *it.box);
        b.items.push_back(std::move(it));
        return;
    }
    const std::string& nm = n->name;
    if (nm == "br") {
        Item it;
        it.k = Item::Break;
        it.st = s;
        it.node = n;
        b.items.push_back(it);
        return;
    }
    Item it;
    it.brk = true;
    it.st = s;
    it.link = link;
    it.node = n;
    it.inl = n;
    if (nm == "::marker" && n->parent && n->parent->style) {
        // an inside marker whose list-style-image has loaded (CSS Lists 3, 3.2): the picture, then a space
        if (int pic = listImageOf(c, *n->parent->style); pic >= 0) {
            const ImageRes& im = (*c.in.images)[pic];
            it.k = Item::Image;
            it.w = (float)im.w, it.h = (float)im.h;
            it.img = pic;
            b.items.push_back(std::move(it));
            addText(b, " ", s, link, n);
            return;
        }
    }
    if (nm == "img") {
        int idx = -1;
        if (c.in.imgNode) {
            auto f = c.in.imgNode->find(n);
            if (f != c.in.imgNode->end()) idx = f->second;
        }
        const ImageRes* im = (idx >= 0 && c.in.images && idx < (int)c.in.images->size()) ? &(*c.in.images)[idx] : nullptr;
        if (im && im->w == 0) im = nullptr;
        replacedEdges(s, it.edge);
        float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2];
        float w = replacedSize(s, s->width, eH), h = replacedSize(s, s->height, eV);
        if (im) {
            if (w < 0 && h < 0) {
                w = (float)im->w;
                h = (float)im->h;
            } else if (w < 0)
                w = h * im->w / std::max(1, im->h);
            else if (h < 0)
                h = w * im->h / std::max(1, im->w);
        } else if (w < 0 || h < 0) {
            // No picture (HTML 15.4.2): an img whose alternative text says something is that text. Any other is a
            // replaced element with no natural size, so its own width and height (a percentage is resolved on the
            // line) are what it gets, and it shows nothing.
            auto alt = n->attr("alt");
            if (alt && !alt->empty()) {
                addText(b, *alt, s, link, n);
                return;
            }
            it.k = Item::Image;
            it.w = std::max(0.f, w) + eH;
            it.h = std::max(0.f, h) + eV;
            it.img = -2;
            b.items.push_back(std::move(it));
            return;
        }
        it.k = Item::Image;
        it.w = w + eH;
        it.h = h + eV;
        it.img = im ? idx : -1;
        b.items.push_back(std::move(it));
        return;
    }
    if (nm == "input" || nm == "select" || nm == "textarea") {  // a <button> lays its content out as an inline-block
        WidgetKind wk = widget_kind(n);
        if (wk == WidgetKind::None) return;
        it.k = Item::Widget;
        float lh = s->lh();
        float padH = std::max(0.f, s->padding[1].resolve(0)) + std::max(0.f, s->padding[3].resolve(0)) + s->border[1] + s->border[3];
        float padV = std::max(0.f, s->padding[0].resolve(0)) + std::max(0.f, s->padding[2].resolve(0)) + s->border[0] + s->border[2];
        float cw = 150, ch = lh;
        switch (wk) {
            case WidgetKind::Check:
            case WidgetKind::Radio:
                it.w = it.h = 13;
                b.items.push_back(std::move(it));
                return;
            case WidgetKind::Button:  // (a color input: a swatch of its colour)
                if (n->is("input") && input_type(n) == "file") {
                    // a file input (HTML 15.5.9): its button, then what was chosen; as wide as other browsers make it,
                    // 34 digits or both, whichever is wider, and as tall as its line or its button
                    FileButtonBox fb = file_button_box(n, *c.in.ts);
                    cw = std::ceil(std::max(34 * c.in.ts->width(*s, L"0"), fb.w + fb.gap + c.in.ts->width(*s, file_status(n))));
                    ch = std::max(lh, fb.h);
                    break;
                }
                cw = n->is("input") && input_type(n) == "color" ? 40.f : std::max(8.f, c.in.ts->width(*s, widget_label(n)));
                break;
            case WidgetKind::Select: {
                cw = 30;
                auto opts = select_options(n);
                for (size_t i = 0; i < opts.size() && i < 300; ++i)
                    cw = std::max(cw, c.in.ts->width(*s, widen(collapse_ws(text_content(opts[i])))));
                cw += 20;
                break;
            }
            case WidgetKind::TextArea: {
                int cols = n->attr("cols") ? atoi(n->attr("cols")->c_str()) : 0;
                int rows = n->attr("rows") ? atoi(n->attr("rows")->c_str()) : 0;
                cw = cols > 0 ? cols * s->fontSize * 0.55f : 180.f;
                ch = (rows > 0 ? rows : 2) * lh;
                break;
            }
            default: {
                int sz = n->attr("size") ? atoi(n->attr("size")->c_str()) : 0;
                cw = sz > 0 ? sz * s->fontSize * 0.55f : 150.f;
            }
        }
        if (s->width.u == Len::Px) cw = s->borderBox ? s->width.v - padH : s->width.v;
        if (s->height.u == Len::Px) ch = s->borderBox ? s->height.v - padV : s->height.v;
        it.w = std::max(4.f, cw + padH);
        it.h = std::max(4.f, ch + padV);
        b.items.push_back(std::move(it));
        return;
    }
    if (nm == "svg") {
        // An svg element is a replaced element (SVG 2, section 8.2): its width and height come from CSS, which its
        // own width and height attributes feed; auto is 100% for the width and, with a viewBox, follows its aspect
        // ratio for the height, else 150px. Sizes that depend on the line are settled there.
        it.k = Item::Image;
        it.img = -2;
        SvgImage drawn = svgFilters(c, svg_build(n, c.in.doc, c.out.svgShapes, c.in.imgNode));
        it.svg = (int)c.out.svgs.size();  // (after the svgs its filters may have added)
        c.out.svgs.push_back(std::move(drawn));
        it.aspect = svg_aspect(n);
        // an auto width with a fixed height follows the viewBox's ratio (CSS 2 10.3.2), also where no line settles it
        // (as a flex or grid item); its border and padding go round those sizes, as round any replaced element's
        replacedEdges(s, it.edge);
        float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2];
        float w = replacedSize(s, s->width, eH), h = replacedSize(s, s->height, eV);
        if (w < 0 && h >= 0 && it.aspect > 0) w = h * it.aspect;
        it.w = w >= 0 ? w + eH : 0;
        it.h = h >= 0 ? h + eV : -1;
        if (it.h < 0 && s->width.u == Len::Px) it.h = (it.aspect > 0 ? w / it.aspect : 150) + eV;
        b.items.push_back(std::move(it));
        return;
    }
    if (nm == "canvas" || nm == "video") {
        // A replaced element whose natural size is its bitmap's (HTML 4.12.5), with what a context drew as its
        // picture; a video's is its current frame, 300 by 150 before it has one (HTML 15.4.12)
        float nw = nm == "canvas" ? (float)canvas_dimension(n, false) : 300, nh = nm == "canvas" ? (float)canvas_dimension(n, true) : 150;
        if (nm == "video" && c.in.imgNode && c.in.images) {
            auto f = c.in.imgNode->find(n);
            if (f != c.in.imgNode->end() && f->second < (int)c.in.images->size() && (*c.in.images)[f->second].w > 0) {
                nw = (float)(*c.in.images)[f->second].w;
                nh = (float)(*c.in.images)[f->second].h;
            }
        }
        replacedEdges(s, it.edge);
        float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2];
        float w = replacedSize(s, s->width, eH), h = replacedSize(s, s->height, eV);
        if (w < 0 && h < 0) {
            w = nw;
            h = nh;
        } else if (w < 0)
            w = nh > 0 ? h * nw / nh : 0;
        else if (h < 0)
            h = nw > 0 ? w * nh / nw : 0;
        int idx = -2;  // nothing drawn yet: it shows nothing
        if (c.in.imgNode) {
            auto f = c.in.imgNode->find(n);
            if (f != c.in.imgNode->end()) idx = f->second;
        }
        it.k = Item::Image;
        it.w = w + eH;
        it.h = h + eV;
        it.img = idx;
        b.items.push_back(std::move(it));
        return;
    }
    if (frame_host(n)) {
        // A replaced element (HTML 15.4.13) that shows its nested document (an iframe, an object or an embed); without
        // natural dimensions, its default object size is 300 by 150 (CSS Images 3, 5.3)
        replacedEdges(s, it.edge);
        float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2];
        float w = replacedSize(s, s->width, eH), h = replacedSize(s, s->height, eV);
        it.k = Item::Image;
        it.img = -2;
        it.w = (w < 0 ? 300 : w) + eH;
        it.h = (h < 0 ? 150 : h) + eV;
        b.items.push_back(std::move(it));
        return;
    }
    if (nm == "audio" && n->attr("controls")) {  // its controls alone, 300 by 54 unless the style says otherwise, as others draw them
        replacedEdges(s, it.edge);
        float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2];
        float w = replacedSize(s, s->width, eH), h = replacedSize(s, s->height, eV);
        it.k = Item::Image;
        it.img = -2;
        it.w = (w < 0 ? 300 : w) + eH;
        it.h = (h < 0 ? 54 : h) + eV;
        b.items.push_back(std::move(it));
        return;
    }
    if (nm == "embed" || nm == "audio") {  // (an object without data shows its fallback content: its children)
        if (s->width.u == Len::Px && s->height.u == Len::Px) {
            it.k = Item::Image;
            it.w = s->width.v;
            it.h = s->height.v;
            b.items.push_back(std::move(it));
        }
        return;
    }
    Node* nlink = link;
    if (nm == "a" && n->attr("href")) nlink = n;
    if (n != b.node && (s->display == Display::InlineBlock || s->display == Display::InlineFlex || s->display == Display::InlineGrid ||
                        blockLevel(s->display))) {
        it.k = Item::Atomic;
        it.link = nlink;
        it.box = std::shared_ptr<Box>(buildBox(c, n, b.cb).release());
        if (c.turned) turnTree(c, *it.box);
        it.box->oof = true;
        b.items.push_back(std::move(it));
        return;
    }
    // the edges of its box: its margin, border and padding on each side, there also when they are 0 for a box that is
    // painted, so that its lines know where it starts and ends
    bool painted = paintsInlineBox(*s);
    auto gap = [&](int side) {
        float g = inlineEdge(*s, side, true);
        if (g <= 0.01f && !painted) return;
        Item gi;
        gi.k = Item::Gap;
        gi.st = s;
        gi.w = g;
        gi.inl = n;
        gi.gapSide = (uint8_t)side;
        b.items.push_back(std::move(gi));
    };
    gap(s->rtl ? 1 : 3);  // (its start: the right side when it reads right to left)
    for (Node* k : BoxKids(n)) walk(c, b, k, s, nlink, n);
    gap(s->rtl ? 3 : 1);
}

Node* enclosingLink(Node* n) {
    for (; n; n = n->parent)
        if (n->type == Node::T::Element && n->name == "a" && n->attr("href")) return n;
    return nullptr;
}

// Characters that are strongly right to left (Hebrew, Arabic and the scripts near them, their presentation forms, and
// the right-to-left blocks past the BMP), whose presence asks for the bidi algorithm
bool rightToLeftChar(wchar_t ch) {
    return (ch >= 0x0590 && ch <= 0x08FF) || (ch >= 0xFB1D && ch <= 0xFDFF) || (ch >= 0xFE70 && ch <= 0xFEFF) || ch == 0xD802 || ch == 0xD803 ||
           ch == 0xD83A || ch == 0xD83B;
}
// The bidi levels of a block's inline content (Unicode Bidirectional Algorithm, UAX #9, as CSS Writing Modes 4, 2.4
// applies it): over the text of its items in order, with an object replacement character for each atomic one, a
// paragraph separator for each forced break, and round each inline element whose unicode-bidi asks for it the
// controls that stand for that; the paragraphs at the block's direction (plaintext: their first strong character's).
// Each item takes its first character's level. Left all 0 when nothing in it reads right to left.
void bidiLevels(Box& b) {
    std::wstring text;
    std::vector<size_t> at(b.items.size());
    std::vector<Node*> open;  // the inline elements the item before was in, outermost first
    bool any = b.st->rtl || b.st->unicodeBidi == 5;
    auto chainOf = [&](const Item& it) {
        std::vector<Node*> chain;
        Node* p = it.inl;
        if (p && (it.k == Item::Image || it.k == Item::Widget || it.k == Item::Atomic)) p = p->parent;
        for (; p && p != b.node && p->type == Node::T::Element && p->style && p->style->display == Display::Inline; p = p->parent) chain.push_back(p);
        std::reverse(chain.begin(), chain.end());
        return chain;
    };
    auto opening = [&](const Style& s) {
        wchar_t iso = s.rtl ? L'\u2067' : L'\u2066', emb = s.rtl ? L'\u202B' : L'\u202A', over = s.rtl ? L'\u202E' : L'\u202D';
        switch (s.unicodeBidi) {
            case 1: text += emb; break;
            case 2: text += iso; break;
            case 3: text += over; break;
            case 4: text += iso, text += over; break;
            case 5: text += L'\u2068'; break;
        }
        any = any || (s.unicodeBidi && s.rtl) || s.unicodeBidi >= 3;
    };
    auto closing = [&](const Style& s) {
        switch (s.unicodeBidi) {
            case 1:
            case 3: text += L'\u202C'; break;
            case 2:
            case 5: text += L'\u2069'; break;
            case 4: text += L"\u202C\u2069"; break;
        }
    };
    for (size_t i = 0; i < b.items.size(); ++i) {
        Item& it = b.items[i];
        std::vector<Node*> chain = chainOf(it);
        size_t same = 0;
        while (same < open.size() && same < chain.size() && open[same] == chain[same]) ++same;
        for (; open.size() > same; open.pop_back()) closing(*open.back()->style);
        for (size_t k = same; k < chain.size(); ++k) {
            opening(*chain[k]->style);
            open.push_back(chain[k]);
        }
        at[i] = text.size();
        for (auto e = chain.rbegin(); e != chain.rend(); ++e)  // (the innermost element that sets how it reads)
            if (uint8_t ub = (*e)->style->unicodeBidi; ub && ub != 5) {
                b.items[i].override = ub == 3 || ub == 4 ? ((*e)->style->rtl ? 2 : 1) : 0;
                break;
            }
        if (it.k == Item::Word || it.k == Item::Space) {
            text += it.text.empty() ? std::wstring(1, L'\u2060') : it.text;
            for (wchar_t ch : it.text) any = any || rightToLeftChar(ch);
        } else {
            text += it.k == Item::Break ? L'\u2029' : it.k == Item::Gap || it.k == Item::Float ? L'\u2060' : L'\uFFFC';  // (a float is out of the flow)
        }
    }
    for (; !open.empty(); open.pop_back()) closing(*open.back()->style);
    if (!any || text.empty()) return;
    UErrorCode err = U_ZERO_ERROR;
    UBiDi* bidi = ubidi_openSized((int32_t)text.size(), 0, &err);
    if (U_FAILURE(err)) return;
    UBiDiLevel para = b.st->unicodeBidi == 5 ? (b.st->rtl ? UBIDI_DEFAULT_RTL : UBIDI_DEFAULT_LTR) : b.st->rtl ? 1 : 0;
    ubidi_setPara(bidi, reinterpret_cast<const UChar*>(text.data()), (int32_t)text.size(), para, nullptr, &err);
    const UBiDiLevel* levels = U_SUCCESS(err) ? ubidi_getLevels(bidi, &err) : nullptr;
    if (levels && U_SUCCESS(err))
        for (size_t i = 0; i < b.items.size(); ++i) b.items[i].level = levels[at[i]];
    ubidi_close(bidi);
}

void buildItems(Ctx& c, Box& b) {
    if (b.itemsBuilt) return;
    b.itemsBuilt = true;
    for (Node* n : b.inl) {
        // A replaced element wrapped by its own block box lists itself; start from its parent for link lookup.
        Node* from = (n == b.node) ? n->parent : b.node;
        walk(c, b, n, b.st, enclosingLink(from), nullptr);
    }
    bidiLevels(b);
}

void ensureW(Ctx& c, Item& it) {
    if (it.w >= 0) return;
    it.w = c.in.ts->width(*it.st, it.text);
}

bool wraps(const Style* s) { return s->whiteSpace == 0 || s->whiteSpace == 3 || s->whiteSpace == 4; }
// Whether a line of b may break between its items p and q, q being a break opportunity: the white-space of the nearest
// element holding both of them says (CSS Text 3, 3: "the white-space property on the nearest common ancestor of the two
// characters controls breaking")
bool wrapsBetween(const Box& b, const Item& p, const Item& q) {
    auto holder = [&](const Item& it) -> const Node* {
        const Node* n = it.inl;
        if (n && atomicLike(it.k)) n = n->parent;  // (an atomic item's inl is its own element)
        return n == b.node ? nullptr : n;
    };
    const Node* a = holder(p);
    for (const Node* e = holder(q); e && e != b.node; e = e->parent)
        for (const Node* n = a; n && n != b.node; n = n->parent)
            if (n == e) return wraps(e->style.get());
    return wraps(b.st);
}

// ---------------------------------------------------------------- intrinsic sizes

void intrinsic(Ctx& c, Box& b);

struct Cols {
    int n = 0;
    float spacing = 0, spacingY = 0;  // border-spacing across and down; none when borders collapse (CSS 2 17.6)
    std::vector<float> mn, mx, fixed, pct;
};

Cols tableCols(Ctx& c, Box& t) {
    Cols cs;
    if (t.st && *style_keyword(*t.st, "border-collapse") != "collapse") {
        cs.spacing = t.st->borderSpacing[0];
        cs.spacingY = t.st->borderSpacing[1];
    }
    cs.n = (int)t.cols.size();
    for (auto& r : t.kids) {
        int n = 0;
        for (auto& cell : r->kids) n += cell->span;
        cs.n = std::max(cs.n, n);
    }
    cs.mn.assign(cs.n, 0);
    cs.mx.assign(cs.n, 0);
    cs.fixed.assign(cs.n, 0);
    cs.pct.assign(cs.n, 0);
    for (size_t i = 0; i < t.cols.size(); ++i) {  // a column element's width counts as a cell's (CSS 2 17.5.2.2)
        if (t.cols[i].u == Len::Px) cs.fixed[i] = t.cols[i].v;
        else if (t.cols[i].u == Len::Pct && !t.cols[i].expr && t.cols[i].off == 0) cs.pct[i] = t.cols[i].v;
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (auto& r : t.kids) {
            int col = 0;
            for (auto& cp : r->kids) {
                Box& cell = *cp;
                int span = std::min(cell.span, cs.n - col);
                if (span <= 0) break;
                intrinsic(c, cell);
                if (pass == 0 && span == 1) {
                    cs.mn[col] = std::max(cs.mn[col], cell.minW);
                    cs.mx[col] = std::max(cs.mx[col], cell.maxW);
                    if (cell.st && cell.st->width.u == Len::Px) cs.fixed[col] = std::max(cs.fixed[col], cell.st->width.v);
                    if (cell.st && cell.st->width.u == Len::Pct) cs.pct[col] = std::max(cs.pct[col], cell.st->width.v);
                } else if (pass == 1 && span > 1) {
                    float smn = 0, smx = 0;
                    for (int i = col; i < col + span; ++i) {
                        smn += cs.mn[i];
                        smx += cs.mx[i];
                    }
                    float gap = cs.spacing * (span - 1);
                    if (cell.minW > smn + gap)
                        for (int i = col; i < col + span; ++i) cs.mn[i] += (cell.minW - smn - gap) / span;
                    if (cell.maxW > smx + gap)
                        for (int i = col; i < col + span; ++i) cs.mx[i] += (cell.maxW - smx - gap) / span;
                }
                col += span;
            }
        }
    }
    for (int i = 0; i < cs.n; ++i) cs.mx[i] = std::max(cs.mx[i], cs.mn[i]);
    return cs;
}

// A table whose columns table-layout: fixed sets (CSS 2 17.5.2.1; CSS Tables 3, 3.8): one with a width (else the
// automatic layout applies)
bool fixedLayout(const Box& t) { return t.st && t.st->width.u != Len::Auto && *style_keyword(*t.st, "table-layout") == "fixed"; }

// The column widths of the fixed table layout, in `avail` (the table's width but for the spacing; 0 while the table's
// own width is worked out, when percentages count as nothing): a column element's width, else that of the cell in the
// first row (a spanning one's divided evenly among its columns, but for the spacing between them), and the other
// columns share what room is left evenly. With no other columns, room left over goes to the columns in proportion to
// their widths. What the cells hold counts for nothing.
std::vector<float> fixedColumns(const Box& t, const Cols& cs, float avail) {
    int n = cs.n;
    std::vector<float> w(n, 0);
    std::vector<bool> set(n, false);
    for (int i = 0; i < n && i < (int)t.cols.size(); ++i)
        if (t.cols[i].definite()) w[i] = std::max(0.f, t.cols[i].resolve(avail)), set[i] = true;
    if (!t.kids.empty()) {
        int col = 0;
        for (auto& cp : t.kids.front()->kids) {
            const Box& cell = *cp;
            int span = std::min(cell.span, n - col);
            if (span <= 0) break;
            if (cell.st && cell.st->width.definite()) {
                float each = (cell.st->width.resolve(avail) + (cell.st->borderBox ? 0 : hpbOf(cell)) - cs.spacing * (span - 1)) / span;
                for (int i = col; i < col + span; ++i)
                    if (!set[i]) w[i] = std::max(0.f, each), set[i] = true;
            }
            col += span;
        }
    }
    float used = 0;
    int others = 0;
    for (int i = 0; i < n; ++i) used += w[i], others += !set[i];
    float room = avail - used;
    if (others > 0) {
        for (int i = 0; i < n; ++i)
            if (!set[i]) w[i] = std::max(0.f, room) / others;
    } else if (room > 0) {
        for (int i = 0; i < n; ++i) w[i] += used > 0 ? room * w[i] / used : room / n;
    }
    return w;
}

// The column widths of the automatic table layout (CSS 2 17.5.2.2), in `avail` (the table's width but for the
// spacing): percentage and fixed columns their widths (at least their content's minimum), and the others what is
// left, between their content's minimum and maximum widths; with none, more room goes to the columns in proportion
std::vector<float> autoColumns(const Cols& cs, float avail) {
    int n = cs.n;
    std::vector<float> w(n, 0);
    std::vector<int> autos;
    float assigned = 0;
    for (int i = 0; i < n; ++i) {
        if (cs.pct[i] > 0)
            w[i] = std::max(cs.mn[i], cs.pct[i] * avail / 100.f);
        else if (cs.fixed[i] > 0)
            w[i] = std::max(cs.mn[i], cs.fixed[i]);
        else {
            autos.push_back(i);
            continue;
        }
        assigned += w[i];
    }
    float rem = avail - assigned, smx = 0, smn = 0;
    for (int a : autos) {
        smx += cs.mx[a];
        smn += cs.mn[a];
    }
    if (autos.empty()) {
        if (rem > 0 && assigned > 0)
            for (int i = 0; i < n; ++i) w[i] += rem * w[i] / assigned;
    } else if (rem >= smx) {
        float extra = rem - smx;
        for (int a : autos) w[a] = cs.mx[a] + (smx > 0 ? extra * cs.mx[a] / smx : extra / autos.size());
    } else if (rem >= smn) {
        float range = smx - smn;
        for (int a : autos) w[a] = cs.mn[a] + (range > 0 ? (rem - smn) * (cs.mx[a] - cs.mn[a]) / range : 0);
    } else {
        for (int a : autos) w[a] = cs.mn[a];
    }
    return w;
}

// ---------------------------------------------------------------- grid (CSS Grid 1)

// Where the items of a grid container go (CSS Grid 1, section 8): the tracks of both axes and each item's lines
struct GridPlan {
    struct Item {
        Box* b;
        int line[2][2];  // [axis][start, end]: axis 0 rows, 1 columns; lines from 0
    };
    std::vector<Item> items;
    std::vector<GridTrack> tracks[2];
    std::vector<std::vector<std::string>> names[2];  // of the explicit grid's lines
};

// An axis of the explicit grid with its auto repeat written out `repeats` times, and the names of its lines.
// [autoFrom, autoTo) are the tracks the repeat made.
void expandTracks(const GridTrackList& L, int repeats, std::vector<GridTrack>& tracks, std::vector<std::vector<std::string>>& names,
                  int& autoFrom, int& autoTo) {
    autoFrom = autoTo = -1;
    if (L.autoAt < 0) {
        tracks = L.tracks;
        names = L.names;
        return;
    }
    tracks.clear();
    names.clear();
    auto add = [](std::vector<std::string>& to, const std::vector<std::string>& from) { to.insert(to.end(), from.begin(), from.end()); };
    for (int i = 0; i < L.autoAt; ++i) {
        names.push_back(L.names[i]);
        tracks.push_back(L.tracks[i]);
    }
    names.push_back(L.names[L.autoAt]);
    autoFrom = (int)tracks.size();
    for (int r = 0; r < repeats; ++r) {
        add(names.back(), L.autoNames[0]);
        for (size_t k = 0; k < L.autoTracks.size(); ++k) {
            tracks.push_back(L.autoTracks[k]);
            names.push_back(L.autoNames[k + 1]);
        }
    }
    autoTo = (int)tracks.size();
    add(names.back(), L.names[L.autoAt + 1]);
    for (size_t i = L.autoAt; i < L.tracks.size(); ++i) {
        tracks.push_back(L.tracks[i]);
        names.push_back(L.names[i + 2]);
    }
}

// How many times repeat(auto-fill | auto-fit) repeats (7.2.3.2): as often as fits in `avail`, at least once; once
// when the size of the container is not known
int autoRepeats(const GridTrackList& L, float avail, float gap) {
    if (L.autoAt < 0) return 0;
    if (avail < 0) return 1;
    auto fixedSize = [&](const GridTrack& t) {
        const GridBreadth& b = t.max.k == GridBreadth::Length ? t.max : t.min;
        return b.k == GridBreadth::Length ? b.len.resolve(avail) : 0.f;
    };
    float other = 0, each = 0;
    for (auto& t : L.tracks) other += fixedSize(t);
    for (auto& t : L.autoTracks) each += fixedSize(t);
    float step = each + gap * (float)L.autoTracks.size();
    if (step <= 0) return 1;
    float room = avail - other - gap * ((float)L.tracks.size() - 1);
    return std::clamp((int)std::floor((room + 0.01f) / step), 1, 10000);
}

// A flex or grid container's items in order-modified document order (Flexbox 5.4): by their order, then as they
// come; the absolutely positioned children's placeholders are left out
std::vector<Box*> orderedItems(Box& b) {
    std::vector<Box*> items;
    for (auto& k : b.kids)
        if (k->kind != BK::Marker) items.push_back(k.get());
    auto orderOf = [](const Box* it) { return it->kind == BK::Anon || !it->st ? 0 : it->st->order; };
    std::stable_sort(items.begin(), items.end(), [&](const Box* x, const Box* y) { return orderOf(x) < orderOf(y); });
    return items;
}

// A grid container whose style makes it a subgrid in an axis (0 rows, 1 columns): it is one when its parent is a grid
// that it is an item of (CSS Grid 2, 7.2)
bool wantsSubgrid(const Box& k, int axis) {
    return k.kind == BK::Grid && k.st && k.st->grid && (axis == 0 ? k.st->grid->rows : k.st->grid->cols).subgrid;
}
// A subgrid's gap along an axis it is subgridded in: its own, or with `normal` its parent's (CSS Grid 2, 9)
float subgridGap(const Box& s, int axis) {
    bool normal = axis == 0 ? s.st->rowGapNormal : s.st->columnGapNormal;
    return normal ? s.subParentGap[axis] : axis == 0 ? s.st->gapRow : s.st->gapCol;
}
// A grid's gap along an axis
float gridGap(const Box& b, int axis) { return b.subSpan[axis] ? subgridGap(b, axis) : axis == 0 ? b.st->gapRow : b.st->gapCol; }
// A box's margin, border and padding at the start and the end of an axis
float mbpStart(const Box& s, int axis) { return axis == 0 ? s.m[0] + s.b[0] + s.p[0] : s.m[3] + s.b[3] + s.p[3]; }
float mbpEnd(const Box& s, int axis) { return axis == 0 ? s.m[2] + s.b[2] + s.p[2] : s.m[1] + s.b[1] + s.p[1]; }
// The sets of names of a subgrid's lines (CSS Grid 2, 7.2 and 9): those of its line-name list, repeat(auto-fill)
// written out as often as fits, one per line and no more than it has; each with the names the parent's line has
std::vector<std::vector<std::string>> subgridLineNames(const GridTrackList& L, const std::vector<std::vector<std::string>>& parent, int span) {
    size_t lines = (size_t)span + 1;
    std::vector<std::vector<std::string>> local = subgrid_names(L, lines);
    local.resize(lines);
    for (size_t i = 0; i < lines && i < parent.size(); ++i) local[i].insert(local[i].begin(), parent[i].begin(), parent[i].end());
    return local;
}

GridPlan placeGrid(Box& b, float W, float H) {
    const Style& s = *b.st;
    static const GridTemplate none;
    static const GridTrackList noTracks;
    const GridTemplate& g = s.grid ? *s.grid : none;
    GridPlan plan;
    std::vector<std::vector<std::string>> names[2];
    int autoFrom[2], autoTo[2];
    for (int axis = 0; axis < 2; ++axis) {
        const GridTrackList& L = axis == 0 ? g.rows : g.cols;
        if (b.subSpan[axis]) {  // a subgrid: as many tracks as it spans, sized by the parent
            plan.tracks[axis].assign(b.subSpan[axis], GridTrack{});
            names[axis] = subgridLineNames(L, b.subNames[axis], b.subSpan[axis]);
            autoFrom[axis] = autoTo[axis] = -1;
        } else {  // (subgrid that is not one: none)
            const GridTrackList& own = L.subgrid ? noTracks : L;
            expandTracks(own, autoRepeats(own, axis == 0 ? H : W, axis == 0 ? s.gapRow : s.gapCol), plan.tracks[axis], names[axis], autoFrom[axis], autoTo[axis]);
        }
    }
    int templ[2] = {(int)plan.tracks[0].size(), (int)plan.tracks[1].size()};
    int nExplicit[2] = {std::max(templ[0], g.areaRows), std::max(templ[1], g.areaCols)};

    // the line a placement names (8.3), or INT_MIN when it is auto or a span
    auto lineOf = [&](int axis, const GridLine& gl, bool end) -> int {
        if (gl.span || gl.isAuto()) return INT_MIN;
        if (gl.name.empty()) return gl.line > 0 ? gl.line - 1 : std::max(0, nExplicit[axis] + 1 + gl.line);
        if (gl.line == 0) {  // an area of that name: its edge on this side; or the first line named name-start (-end)
            for (auto& a : g.areas)
                if (a.name == gl.name) return axis == 0 ? (end ? a.row1 : a.row0) : (end ? a.col1 : a.col0);
            std::string edge = gl.name + (end ? "-end" : "-start");
            for (int i = 0; i < (int)names[axis].size(); ++i)
                if (std::find(names[axis][i].begin(), names[axis][i].end(), edge) != names[axis][i].end()) return i;
        }
        std::vector<int> found;  // the lines of that name: named ones, and those the areas name x-start and x-end
        for (int i = 0; i < (int)names[axis].size(); ++i)
            if (std::find(names[axis][i].begin(), names[axis][i].end(), gl.name) != names[axis][i].end()) found.push_back(i);
        for (auto& a : g.areas) {
            int lo = axis == 0 ? a.row0 : a.col0, hi = axis == 0 ? a.row1 : a.col1;
            if (gl.name == a.name + "-start") found.push_back(lo);
            if (gl.name == a.name + "-end") found.push_back(hi);
        }
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        int n = gl.line ? gl.line : 1;
        // past the lines there are, every implicit line has the name
        if (n > 0) return n <= (int)found.size() ? found[n - 1] : nExplicit[axis] + n - (int)found.size();
        return -n <= (int)found.size() ? found[found.size() + n] : 0;
    };
    struct Pending {
        Box* b;
        int lo[2], span[2];
        bool fixed[2];
    };
    std::vector<Pending> pend;
    for (Box* k : orderedItems(b)) {  // (auto-placement goes in order-modified document order: CSS Grid 1, 8.5)
        Pending p{k, {0, 0}, {1, 1}, {false, false}};
        const Style* st = k->kind == BK::Anon ? nullptr : k->st;
        for (int axis = 0; axis < 2; ++axis) {
            if (!st) continue;
            const GridLine* gl = axis == 0 ? st->gridRow : st->gridCol;
            int a = lineOf(axis, gl[0], false), e = lineOf(axis, gl[1], true);
            if (a != INT_MIN && e != INT_MIN) {
                if (e < a) std::swap(a, e);
                if (e == a) e = a + 1;
            } else if (a != INT_MIN) {
                e = a + std::max(1, gl[1].span);
            } else if (e != INT_MIN) {
                a = std::max(0, e - std::max(1, gl[0].span));
                if (e <= a) e = a + 1;
            } else {
                p.span[axis] = std::max(1, gl[0].span ? gl[0].span : gl[1].span);
                if (!gl[0].span && !gl[1].span && wantsSubgrid(*k, axis)) {  // (a subgrid's automatic span: its line names')
                    const GridTrackList& L = axis == 0 ? k->st->grid->rows : k->st->grid->cols;
                    p.span[axis] = std::max(1, (int)L.names.size() - 1);
                }
                continue;
            }
            p.lo[axis] = a;
            p.span[axis] = e - a;
            p.fixed[axis] = true;
        }
        pend.push_back(p);
    }

    // Auto-placement (8.5). The major axis is the one auto-flow adds tracks to: rows, or columns for `column`.
    int major = g.flowColumn ? 1 : 0, minor = 1 - major;
    std::vector<std::vector<char>> occ;  // [major][minor]
    auto fits = [&](int a0, int a1, int b0, int b1) {
        for (int a = a0; a < a1 && a < (int)occ.size(); ++a)
            for (int m = b0; m < b1 && m < (int)occ[a].size(); ++m)
                if (occ[a][m]) return false;
        return true;
    };
    auto take = [&](Pending& p) {
        int a1 = p.lo[major] + p.span[major], b1 = p.lo[minor] + p.span[minor];
        if ((int)occ.size() < a1) occ.resize(a1);
        for (int a = p.lo[major]; a < a1; ++a) {
            if ((int)occ[a].size() < b1) occ[a].resize(b1, 0);
            for (int m = p.lo[minor]; m < b1; ++m) occ[a][m] = 1;
        }
        p.fixed[0] = p.fixed[1] = true;
    };
    for (auto& p : pend)  // 1. the items placed in both axes
        if (p.fixed[0] && p.fixed[1]) take(p);
    std::unordered_map<int, int> cursorOf;  // 2. the items locked to a major line, in their own track
    for (auto& p : pend) {
        if (p.fixed[minor] || !p.fixed[major]) continue;
        int m = g.dense ? 0 : cursorOf[p.lo[major]];
        while (!fits(p.lo[major], p.lo[major] + p.span[major], m, m + p.span[minor])) ++m;
        p.lo[minor] = m;
        cursorOf[p.lo[major]] = m + p.span[minor];
        take(p);
    }
    int minorCount = nExplicit[minor];  // 3. the minor tracks of the implicit grid
    for (auto& p : pend) minorCount = std::max(minorCount, p.fixed[minor] ? p.lo[minor] + p.span[minor] : p.span[minor]);
    int curMajor = 0, curMinor = 0;  // 4. the rest, in order
    for (auto& p : pend) {
        if (p.fixed[major] && p.fixed[minor]) continue;
        if (p.fixed[minor]) {
            if (g.dense) curMajor = 0;
            else if (curMinor > p.lo[minor]) ++curMajor;
            curMinor = p.lo[minor];
            while (!fits(curMajor, curMajor + p.span[major], p.lo[minor], p.lo[minor] + p.span[minor])) ++curMajor;
        } else {
            if (g.dense) curMajor = curMinor = 0;
            while (curMinor + p.span[minor] > minorCount ||
                   !fits(curMajor, curMajor + p.span[major], curMinor, curMinor + p.span[minor])) {
                if (++curMinor + p.span[minor] > minorCount) {
                    ++curMajor;
                    curMinor = 0;
                }
            }
            p.lo[minor] = curMinor;
        }
        p.lo[major] = curMajor;
        take(p);
        curMinor = p.lo[minor] + p.span[minor];
    }

    for (int axis = 0; axis < 2; ++axis)  // in a subgridded axis, an item past the tracks is put in them (CSS Grid 2, 9)
        if (int n = b.subSpan[axis])
            for (auto& p : pend) {
                p.lo[axis] = std::min(p.lo[axis], n - 1);
                p.span[axis] = std::clamp(p.span[axis], 1, n - p.lo[axis]);
            }
    // The tracks: those of the template, then those of grid-auto-rows / -columns over and over (7.6)
    int count[2] = {b.subSpan[0] ? b.subSpan[0] : nExplicit[0], b.subSpan[1] ? b.subSpan[1] : nExplicit[1]};
    for (auto& p : pend)
        for (int axis = 0; axis < 2; ++axis)
            if (!b.subSpan[axis]) count[axis] = std::max(count[axis], p.lo[axis] + p.span[axis]);
    for (int axis = 0; axis < 2; ++axis) {
        const auto& autoTracks = axis == 0 ? g.autoRows : g.autoCols;
        for (int i = templ[axis]; i < count[axis]; ++i) plan.tracks[axis].push_back(autoTracks[(i - templ[axis]) % autoTracks.size()]);
    }
    for (auto& p : pend) {
        GridPlan::Item it{p.b, {{p.lo[0], p.lo[0] + p.span[0]}, {p.lo[1], p.lo[1] + p.span[1]}}};
        plan.items.push_back(it);
    }
    // auto-fit: the repeated tracks no item is in collapse away (7.2.3.2)
    for (int axis = 0; axis < 2; ++axis) {
        const GridTrackList& L = axis == 0 ? g.rows : g.cols;
        if (!L.autoFit || autoFrom[axis] < 0) continue;
        for (int t = autoTo[axis] - 1; t >= autoFrom[axis]; --t) {
            bool used = false;
            for (auto& it : plan.items) used = used || (it.line[axis][0] <= t && t < it.line[axis][1]);
            if (used) continue;
            plan.tracks[axis].erase(plan.tracks[axis].begin() + t);
            for (auto& it : plan.items)
                for (int& l : it.line[axis])
                    if (l > t) --l;
        }
    }
    plan.names[0] = names[0];
    plan.names[1] = names[1];
    // the items that are subgrids: the tracks they span, the names of those lines (with those the areas give), the gap
    for (auto& it : plan.items)
        for (int axis = 0; axis < 2; ++axis) {
            Box& k = *it.b;
            int l0 = it.line[axis][0], l1 = it.line[axis][1];
            k.subSpan[axis] = wantsSubgrid(k, axis) ? l1 - l0 : 0;
            if (k.node) k.node->subgridSpan[axis] = (uint16_t)k.subSpan[axis];
            k.subNames[axis].clear();
            if (!k.subSpan[axis]) continue;
            k.subParentGap[axis] = gridGap(b, axis);
            for (int l = l0; l <= l1; ++l) k.subNames[axis].push_back(l < (int)names[axis].size() ? names[axis][l] : std::vector<std::string>{});
            for (auto& a : g.areas) {
                int lo = axis == 0 ? a.row0 : a.col0, hi = axis == 0 ? a.row1 : a.col1;
                if (lo >= l1 || hi <= l0) continue;
                k.subNames[axis][std::max(lo, l0) - l0].push_back(a.name + "-start");
                k.subNames[axis][std::min(hi, l1) - l0].push_back(a.name + "-end");
            }
        }
    return plan;
}

// The items that size a grid's columns, with a subgrid's items in place of the subgrid (CSS Grid 2, 9): it counts as
// empty, and each of its items counts as an item of the parent in the tracks it is in there, its contributions
// growing by the subgrid's margin, border and padding at the subgrid's edges (`pre` and `post` from subgrids it is
// in) and by half the difference of the gaps at its other sides
void subgridColumnItems(Ctx& c, Box& s, int at, float pre, float post, float W, GridPlan& plan, std::vector<float>& lo, std::vector<float>& hi) {
    GridPlan sp = placeGrid(s, -1, -1);
    edges(s, std::max(0.f, W));  // (percentages of an unknown width: of none)
    int span = s.subSpan[1];
    float half = (subgridGap(s, 1) - s.subParentGap[1]) / 2;
    for (auto& it : sp.items) {
        int l0 = it.line[1][0], l1 = it.line[1][1];
        float a = l0 == 0 ? pre + mbpStart(s, 1) : half, e = l1 == span ? post + mbpEnd(s, 1) : half;
        if (it.b->subSpan[1]) {
            subgridColumnItems(c, *it.b, at + l0, a, e, W, plan, lo, hi);
            continue;
        }
        intrinsic(c, *it.b);
        plan.items.push_back({it.b, {{0, 1}, {at + l0, at + l1}}});
        lo.push_back(it.b->minW + a + e);
        hi.push_back(it.b->maxW + a + e);
    }
}
// A grid's items and their min- and max-content widths, for sizing its columns: those of its subgrids in columns
// counting instead of them
void columnItems(Ctx& c, const GridPlan& plan, float W, GridPlan& out, std::vector<float>& lo, std::vector<float>& hi) {
    out = plan;
    lo.clear();
    hi.clear();
    for (auto& it : plan.items) {
        intrinsic(c, *it.b);
        bool sub = it.b->subSpan[1] != 0;
        lo.push_back(sub ? 0 : it.b->minW);
        hi.push_back(sub ? 0 : it.b->maxW);
    }
    for (auto& it : plan.items)
        if (it.b->subSpan[1]) subgridColumnItems(c, *it.b, it.line[1][0], 0, 0, W, out, lo, hi);
}

// The track sizing algorithm (11.3-11.8) for one axis. min and max are each item's minimum and maximum contributions
// along it (outer sizes). avail < 0 when the size of the container along the axis is not known. mode 0 lays out;
// 1 and 2 size the tracks under a min-content or max-content constraint, for the container's intrinsic sizes.
std::vector<float> sizeTracks(const std::vector<GridTrack>& defs, const GridPlan& plan, int axis, const std::vector<float>& minC,
                              const std::vector<float>& maxC, float avail, float gap, bool stretch, int mode) {
    size_t n = defs.size();
    const float inf = INFINITY;
    std::vector<float> base(n, 0), limit(n, inf), flex(n, 0);
    auto fixedOf = [&](const GridBreadth& b, float& out) {
        if (b.k != GridBreadth::Length || (b.len.u == Len::Pct && avail < 0)) return false;
        out = b.len.resolve(avail);
        return true;
    };
    auto intrinsicMin = [&](size_t t) {
        float v;
        return !fixedOf(defs[t].min, v);
    };
    for (size_t t = 0; t < n; ++t) {
        float v;
        if (fixedOf(defs[t].min, v)) base[t] = v;
        if (defs[t].max.k == GridBreadth::Fr) flex[t] = defs[t].max.fr;
        else if (fixedOf(defs[t].max, v)) limit[t] = std::max(v, base[t]);
    }
    float gaps = gap * (float)(n > 0 ? n - 1 : 0);
    // the items' contributions, those spanning one track first, then by span (11.5)
    std::vector<size_t> order(plan.items.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    auto spanOf = [&](size_t i) { return plan.items[i].line[axis][1] - plan.items[i].line[axis][0]; };
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return spanOf(a) < spanOf(b); });
    std::vector<float> grownLimit(n, -1);  // the limits that items set, for tracks with an intrinsic maximum
    for (size_t i : order) {
        int t0 = plan.items[i].line[axis][0], t1 = plan.items[i].line[axis][1];
        bool crossesFlex = false;
        for (int t = t0; t < t1; ++t) crossesFlex = crossesFlex || flex[t] > 0;
        float lo = minC[i], hi = maxC[i];
        if (mode == 2) lo = hi;  // under a max-content constraint an automatic minimum takes the max-content size
        if (t1 - t0 == 1) {
            size_t t = t0;
            if (intrinsicMin(t)) base[t] = std::max(base[t], defs[t].min.k == GridBreadth::MaxContent ? hi : lo);
            if (flex[t] == 0 && limit[t] == inf) {
                float want = defs[t].max.k == GridBreadth::MinContent ? lo : hi;
                if (defs[t].fitContent.definite()) want = std::max(lo, std::min(hi, defs[t].fitContent.resolve(std::max(0.f, avail))));
                grownLimit[t] = std::max(grownLimit[t], want);
            }
            continue;
        }
        // an item across several tracks: what its spanned tracks lack goes to those that can take it, evenly
        float have = gap * (float)(t1 - t0 - 1), haveLimit = have;
        std::vector<size_t> into, intoLimit;
        for (int t = t0; t < t1; ++t) {
            have += base[t];
            haveLimit += limit[t] == inf ? std::max(base[t], grownLimit[t]) : limit[t];
            if (intrinsicMin(t) && (!crossesFlex || flex[t] > 0)) into.push_back(t);
            if (!crossesFlex && limit[t] == inf && flex[t] == 0) intoLimit.push_back(t);
        }
        if (lo > have && !into.empty())
            for (size_t t : into) base[t] += (lo - have) / (float)into.size();
        if (hi > haveLimit && !intoLimit.empty())
            for (size_t t : intoLimit) grownLimit[t] = std::max(grownLimit[t], std::max(base[t], grownLimit[t]) + (hi - haveLimit) / (float)intoLimit.size());
    }
    for (size_t t = 0; t < n; ++t) {
        if (limit[t] == inf && flex[t] == 0) limit[t] = std::max(base[t], grownLimit[t]);
        if (flex[t] == 0) limit[t] = std::max(limit[t], base[t]);
    }
    // maximize the tracks (11.6): up to their limits, as far as the free space goes
    if (mode == 2 || (mode == 0 && avail < 0)) {
        for (size_t t = 0; t < n; ++t)
            if (flex[t] == 0) base[t] = limit[t];
    } else if (mode == 0) {
        for (int round = 0; round < 8; ++round) {
            float used = gaps, open = 0;
            for (size_t t = 0; t < n; ++t) {
                used += base[t];
                if (flex[t] == 0 && limit[t] > base[t] + 0.01f) ++open;
            }
            float freeSpace = avail - used;
            if (freeSpace <= 0.01f || open == 0) break;
            for (size_t t = 0; t < n; ++t)
                if (flex[t] == 0 && limit[t] > base[t] + 0.01f) base[t] = std::min(limit[t], base[t] + freeSpace / open);
        }
    }
    // flexible tracks (11.7): the size of 1fr is what the space left gives, or what the content wants
    bool anyFlex = false;
    for (float f : flex) anyFlex = anyFlex || f > 0;
    if (anyFlex && mode != 1) {
        float fr = 0;
        if (mode == 0 && avail >= 0) {
            std::vector<char> inflexible(n, 0);
            for (int round = 0; round <= (int)n; ++round) {
                float left = avail - gaps, sumFlex = 0;
                for (size_t t = 0; t < n; ++t) {
                    if (flex[t] > 0 && !inflexible[t]) sumFlex += flex[t];
                    else left -= base[t];
                }
                fr = std::max(0.f, left) / std::max(1.f, sumFlex);
                bool again = false;
                for (size_t t = 0; t < n; ++t)
                    if (flex[t] > 0 && !inflexible[t] && fr * flex[t] < base[t]) inflexible[t] = again = true;
                if (!again) break;
            }
        } else {
            for (size_t t = 0; t < n; ++t)
                if (flex[t] > 0) fr = std::max(fr, flex[t] > 1 ? base[t] / flex[t] : base[t]);
            for (size_t i = 0; i < plan.items.size(); ++i) {
                int t0 = plan.items[i].line[axis][0], t1 = plan.items[i].line[axis][1];
                float sumFlex = 0, fixedPart = gap * (float)(t1 - t0 - 1);
                for (int t = t0; t < t1; ++t) {
                    if (flex[t] > 0) sumFlex += flex[t];
                    else fixedPart += base[t];
                }
                if (sumFlex > 0) fr = std::max(fr, (maxC[i] - fixedPart) / std::max(1.f, sumFlex));
            }
        }
        for (size_t t = 0; t < n; ++t)
            if (flex[t] > 0) base[t] = std::max(base[t], fr * flex[t]);
    }
    // auto tracks stretch over what is left (11.8)
    if (mode == 0 && avail >= 0 && stretch) {
        float used = gaps;
        int autos = 0;
        for (size_t t = 0; t < n; ++t) {
            used += base[t];
            if (defs[t].max.k == GridBreadth::Auto && flex[t] == 0) ++autos;
        }
        if (avail > used && autos)
            for (size_t t = 0; t < n; ++t)
                if (defs[t].max.k == GridBreadth::Auto && flex[t] == 0) base[t] += (avail - used) / (float)autos;
    }
    return base;
}

// The start of each track and the end of the last (lines[n]), with justify-content / align-content spreading the
// space that is left (Box Alignment 3, 5.1)
std::vector<float> trackLines(const std::vector<float>& size, float start, float gap, float avail, uint8_t distribute) {
    size_t n = size.size();
    float total = gap * (float)(n > 0 ? n - 1 : 0);
    for (float v : size) total += v;
    float freeSpace = avail >= 0 ? avail - total : 0, lead = 0, between = 0;
    if (freeSpace > 0.01f && n > 0)
        switch (distribute) {
            case 1: lead = freeSpace / 2; break;
            case 2: lead = freeSpace; break;
            case 3: between = n > 1 ? freeSpace / (float)(n - 1) : 0; break;
            case 4: between = freeSpace / (float)n; lead = between / 2; break;
            case 5: between = freeSpace / (float)(n + 1); lead = between; break;
        }
    std::vector<float> lines(n + 1);
    float x = start + lead;
    for (size_t t = 0; t < n; ++t) {
        lines[t] = x;
        x += size[t] + gap + between;
    }
    lines[n] = n ? lines[n - 1] + size[n - 1] : start;
    return lines;
}

void layoutTurned(Ctx& c, Box& b, float cx, float top, float cw);

void intrinsic(Ctx& c, Box& b) {
    if (b.intrinsicDone) return;
    if (b.st && b.st->writingMode && !c.turned && b.node && b.kind != BK::Anon && b.kind != BK::Marker && &b != c.root) {
        // vertical content in horizontal content: as wide as its columns come out, which laying it out tells
        Mark m = mark(c);
        layoutTurned(c, b, 0, 0, 0);
        rollback(c, m);
        b.minW = b.maxW = b.contentMinW = b.w + b.m[1] + b.m[3];
        b.intrinsicDone = true;
        return;
    }
    b.intrinsicDone = true;
    edges(b, 0);
    float hpb = hpbOf(b) + (b.kind == BK::Cell ? 0 : b.m[1] + b.m[3]);
    float mn = 0, mx = 0;
    switch (b.kind) {
        case BK::Marker: break;
        case BK::Anon: {
            buildItems(c, b);
            // (space: the width of a space with nothing after it on its line yet, which goes if nothing comes, as a
            // space at the end of a line does: CSS Text 3, 4.1.3)
            float line = 0, word = 0, space = 0;
            bool spaceBreaks = false;
            for (auto& it : b.items) {
                if (it.k == Item::Break) {
                    mx = std::max(mx, line);
                    line = word = space = 0;
                    continue;
                }
                if (it.k == Item::Space) {
                    ensureW(c, it);
                    space = line > 0 ? it.w : 0;
                    spaceBreaks = wraps(it.st);
                    if (spaceBreaks) word = 0;
                    continue;
                }
                line += space;
                if (!spaceBreaks) word += space;
                space = 0;
                if (it.k == Item::Float) {
                    intrinsic(c, *it.box);
                    line += it.box->maxW;
                    mn = std::max(mn, it.box->minW);
                    continue;
                }
                if (it.k == Item::Atomic) {
                    intrinsic(c, *it.box);
                    line += it.box->maxW;
                    bool wr = wraps(b.st);
                    word = (wr ? 0 : word) + it.box->minW;
                    mn = std::max(mn, word);
                    if (wr) word = 0;
                    continue;
                }
                ensureW(c, it);
                // Percentage-sized replaced content contributes nothing to the minimum.
                bool pct = (it.k == Item::Image || it.k == Item::Widget) && it.st &&
                           (it.st->width.u == Len::Pct || it.st->maxWidth.u == Len::Pct);
                float w = it.w;
                line += w;
                word = (it.brk && wraps(it.st)) ? (pct ? 0 : w) : word + (pct ? 0 : w);
                mn = std::max(mn, word);
            }
            mx = std::max(mx, line);
            break;
        }
        case BK::Table: {
            Cols cs = tableCols(c, b);
            float sp = cs.n ? cs.spacing * (cs.n + 1) : 0;
            if (fixedLayout(b)) {  // (as wide as the widths the columns are given, whatever the cells hold)
                for (float w : fixedColumns(b, cs, 0)) mn += w;
                mn += sp;
                mx = mn;
                break;
            }
            // The max-content width (CSS Tables 3, 3.9): wide enough that each percentage column gets its percentage
            // of it while the other columns get their max-content widths
            float pctSum = 0, rest = 0, widest = 0;
            for (int i = 0; i < cs.n; ++i) {
                mn += cs.mn[i];
                float colMax = std::max(cs.mx[i], cs.fixed[i]);
                mx += colMax;
                if (cs.pct[i] > 0) {
                    pctSum += cs.pct[i];
                    widest = std::max(widest, colMax * 100.f / cs.pct[i]);
                } else
                    rest += colMax;
            }
            if (pctSum > 0) {
                if (pctSum < 100) widest = std::max(widest, rest * 100.f / (100.f - pctSum));
                mx = std::max(mx, widest);
            }
            mn += sp;
            mx += sp;
            break;
        }
        case BK::Flex: {
            bool colDir = b.st->flexDir >= 2;
            float sumMin = 0, sumMax = 0;
            int cnt = 0;
            for (auto& k : b.kids) {
                if (k->kind == BK::Marker) continue;
                intrinsic(c, *k);
                float kmn = k->minW, kmx = k->maxW;
                // What an item adds to the container's width (Flexbox 9.9.3) is its own intrinsic width, capped by
                // its flex base size when it cannot grow and floored by it when it cannot shrink.
                if (!colDir && k->kind != BK::Anon && k->st && k->st->flexBasis.u == Len::Px) {
                    float base = k->st->flexBasis.v + (k->st->borderBox ? 0 : hpbOf(*k)) + k->m[1] + k->m[3];
                    if (k->st->flexGrow <= 0) kmn = std::min(kmn, base), kmx = std::min(kmx, base);
                    if (k->st->flexShrink <= 0) kmn = std::max(kmn, base), kmx = std::max(kmx, base);
                }
                if (colDir) {
                    mn = std::max(mn, kmn);
                    mx = std::max(mx, kmx);
                } else {
                    sumMin += kmn;
                    sumMax += kmx;
                    mn = std::max(mn, kmn);
                    ++cnt;
                }
            }
            if (!colDir) {
                float g = b.st->gapCol * std::max(0, cnt - 1);
                mx = sumMax + g;
                if (!b.st->flexWrap) mn = sumMin + g;
            }
            break;
        }
        case BK::Grid: {  // the columns sized under a min-content and a max-content constraint (11.1)
            GridPlan plan = placeGrid(b, -1, -1), sizing;
            std::vector<float> lo, hi;
            columnItems(c, plan, -1, sizing, lo, hi);
            float gap = gridGap(b, 1), gaps = gap * (float)(plan.tracks[1].empty() ? 0 : plan.tracks[1].size() - 1);
            mn = mx = gaps;
            for (float v : sizeTracks(plan.tracks[1], sizing, 1, lo, hi, -1, gap, false, 1)) mn += v;
            for (float v : sizeTracks(plan.tracks[1], sizing, 1, lo, hi, -1, gap, false, 2)) mx += v;
            break;
        }
        default:
            for (auto& k : b.kids) {
                if (k->kind == BK::Marker) continue;
                intrinsic(c, *k);
                mn = std::max(mn, k->minW);
                mx = std::max(mx, k->maxW);
            }
    }
    if (b.st && b.kind != BK::Anon && !b.replaced && b.st->aspectRatio > 0 && b.st->width.u == Len::Auto && b.st->height.u == Len::Px) {
        // a preferred aspect ratio with a height: the width that height makes, through the ratio, is the width it
        // asks for (CSS Sizing 4, 5.1 and 5.2), of the box box-sizing names
        float vpb = vpbOf(b), h = b.st->height.v - (b.st->borderBox ? vpb : 0);
        if (b.st->maxHeight.u == Len::Px) h = std::min(h, b.st->maxHeight.v - (b.st->borderBox ? vpb : 0));
        if (b.st->minHeight.u == Len::Px) h = std::max(h, b.st->minHeight.v - (b.st->borderBox ? vpb : 0));
        mn = mx = std::max(0.f, b.st->borderBox ? (h + vpb) * b.st->aspectRatio - hpb : h * b.st->aspectRatio);
    }
    b.contentMinW = mn + hpb;
    if (b.st && b.kind != BK::Anon && !b.replaced) {
        if (b.st->width.u == Len::Px) {
            float w = b.st->width.v;
            if (b.st->borderBox) w -= hpbOf(b);
            mn = b.st->overflow != 0 ? w : std::max(mn, w);
            mx = std::max(w, mn);
        } else if (b.st->overflow != 0) {
            mn = 0;
        }
        // CSS Sizing 3, 5.2: both contributions are clamped by max-width and then min-width (what does not fit
        // overflows the box)
        if (b.st->maxWidth.u == Len::Px) {
            float w = std::max(0.f, b.st->maxWidth.v - (b.st->borderBox ? hpbOf(b) : 0));
            mn = std::min(mn, w);
            mx = std::min(mx, w);
        }
        if (b.st->minWidth.u == Len::Px) {
            float w = b.st->minWidth.v - (b.st->borderBox ? hpbOf(b) : 0);
            mn = std::max(mn, w);
            mx = std::max(mx, w);
        }
    }
    b.minW = mn + hpb;
    b.maxW = std::max(mx, mn) + hpb;
}

// ---------------------------------------------------------------- layout

void layoutBox(Ctx& c, Box& b, float cx, float top, float cw, bool center = false);
float floatWidth(Ctx& c, Box& k, float contentW);
void placeFloat(Ctx& c, Box& k, float ix, float contentW, float top);

// A character that stands upright in vertical writing (UAX #50, Vertical_Orientation U and Tu): the CJK scripts
// (ideographs, kana, hangul, bopomofo, yi), their symbols, punctuation and full-width forms; but the brackets, the
// wave dash and the long vowel mark, which turn with the line
bool uprightChar(uint32_t cp) {
    if ((cp >= 0x3008 && cp <= 0x3011) || (cp >= 0x3014 && cp <= 0x301C) || cp == 0x30FC || cp == 0xFF08 || cp == 0xFF09 || cp == 0xFF3B ||
        cp == 0xFF3D || cp == 0xFF5B || cp == 0xFF5D || cp == 0xFF5E || cp == 0xFF0D || cp == 0xFF1C || cp == 0xFF1E)
        return false;
    return (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x2E80 && cp <= 0x2FFF) || (cp >= 0x3000 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) ||
           (cp >= 0xA960 && cp <= 0xA97F) || (cp >= 0xAC00 && cp <= 0xD7FF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF01 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFF);
}

void emitText(Ctx& c, float x, float y, float w, float h, const Style& st, const std::wstring& txt, float lineTop = 0, float lineHeight = 0,
              const std::vector<TextPiece>* pieces = nullptr, bool rtl = false) {
    DItem d;
    d.k = DItem::K::Text;
    d.lineTop = lineTop - y;
    d.lineHeight = lineHeight;
    if (st.textShadow) {  // CSS Text Decoration 3, 4: the colours resolved against the text's own
        auto list = std::make_shared<Shadows>(*st.textShadow);
        for (auto& sh : *list) sh.c = faded(sh.currentColor ? st.color : sh.c, st);
        d.shadows = std::move(list);
    }
    d.x = x;
    d.y = y;
    d.w = w;
    d.h = h;
    d.c = faded(st.color, st);
    if (st.selStyled) {  // ::selection (CSS Pseudo 4, 3.6): what it does not give is the text's own colour, no background
        d.selFg = st.selColor.a >= 0 ? st.selColor : st.color;
        d.selBg = st.selBg.a >= 0 ? st.selBg : Color{0, 0, 0, 0};
    }
    d.tl = c.in.ts->layout(st, txt, st.underline, st.strike, rtl);
    if (!d.tl) return;
    // in vertical writing (not sideways), each upright character goes in an item of its own (DItem::turn 2), which is
    // drawn upright where it shows, and the runs between them in others, which turn
    std::vector<std::pair<size_t, bool>> cuts;  // where each part starts, and whether it stands upright
    if (c.turned == 1 || c.turned == 2)
        for (size_t i = 0; i < txt.size();) {
            uint32_t cp = txt[i];
            size_t n = 1;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < txt.size()) cp = 0x10000 + ((cp - 0xD800) << 10) + (txt[i + 1] - 0xDC00), n = 2;
            bool up = uprightChar(cp);
            if (up || cuts.empty() || cuts.back().second) cuts.push_back({i, up});
            i += n;
        }
    bool split = std::any_of(cuts.begin(), cuts.end(), [](auto& k) { return k.second; });
    if (!split) {
        if (pieces && !pieces->empty()) {  // (and after them one for where the text ends)
            d.pieceFirst = (uint32_t)c.out.textPieces.size();
            d.pieceCount = (uint32_t)pieces->size() + 1;
            c.out.textPieces.insert(c.out.textPieces.end(), pieces->begin(), pieces->end());
            c.out.textPieces.push_back({(uint32_t)txt.size(), nullptr, 0});
        }
        push(c, std::move(d));
        return;
    }
    auto offset = [&](size_t at) {
        float px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS m{};
        if (at >= txt.size()) {
            DWRITE_TEXT_METRICS tm{};
            d.tl->GetMetrics(&tm);
            return tm.widthIncludingTrailingWhitespace;
        }
        return SUCCEEDED(d.tl->HitTestTextPosition((UINT32)at, FALSE, &px, &py, &m)) ? px : 0.f;
    };
    for (size_t k = 0; k < cuts.size(); ++k) {
        size_t s = cuts[k].first, e = k + 1 < cuts.size() ? cuts[k + 1].first : txt.size();
        DItem part = d;
        float x0 = offset(s), x1 = offset(e);
        part.x = x + x0;
        part.w = x1 - x0;
        part.tl = c.in.ts->layout(st, std::wstring_view(txt).substr(s, e - s), st.underline, st.strike, rtl);
        part.turn = cuts[k].second ? 2 : 0;
        part.pieceFirst = part.pieceCount = 0;
        if (pieces && !pieces->empty()) {  // (the pieces it has of the text's, from its own start)
            std::vector<TextPiece> mine;
            for (size_t p = 0; p < pieces->size(); ++p) {
                uint32_t a = (*pieces)[p].at, b = p + 1 < pieces->size() ? (*pieces)[p + 1].at : (uint32_t)txt.size();
                if (b <= s || a >= e) continue;
                uint32_t from = std::max<uint32_t>(a, (uint32_t)s);
                mine.push_back({from - (uint32_t)s, (*pieces)[p].node, (*pieces)[p].off + (from - a)});
            }
            if (!mine.empty()) {
                part.pieceFirst = (uint32_t)c.out.textPieces.size();
                part.pieceCount = (uint32_t)mine.size() + 1;
                c.out.textPieces.insert(c.out.textPieces.end(), mine.begin(), mine.end());
                c.out.textPieces.push_back({(uint32_t)(e - s), nullptr, 0});
            }
        }
        if (part.tl) push(c, std::move(part));
    }
}

// How far below `top` the nth line box with text in it ends, among the items laid out from `from` on; FLT_MAX when
// there are not that many lines
float nthLineBottom(const Ctx& c, size_t from, int n, float top) {
    std::vector<std::pair<float, float>> lines;  // top and bottom of each text item's line box
    for (size_t i = from; i < c.out.items.size(); ++i) {
        const DItem& d = c.out.items[i];
        if (d.k == DItem::K::Text && d.lineHeight > 0) lines.push_back({d.y + d.lineTop, d.y + d.lineTop + d.lineHeight});
    }
    std::sort(lines.begin(), lines.end());
    lines.erase(std::unique(lines.begin(), lines.end(), [](auto& p, auto& q) { return std::abs(p.first - q.first) < 0.01f; }), lines.end());
    return (int)lines.size() > n ? std::max(0.f, lines[n - 1].second - top) : FLT_MAX;
}

void addLink(Ctx& c, float x, float y, float w, float h, Node* a) {
    c.out.links.push_back({x, y, w, h, a, (int16_t)std::clamp(c.layer, -30000, 30000)});
}

float layoutInline(Ctx& c, Box& b, float x0, float y0, float avail) {
    buildItems(c, b);
    // a positioned box in the lines goes where it stands (CSS 2 10.3.7): at the start of the item after it, on that
    // item's line, or after the last line's content when nothing follows it
    for (auto& [at, a] : b.inlineAbs) {
        a->staticX = x0;
        a->staticY = y0;
    }
    size_t nextAbs = 0;
    auto placeAbs = [&](size_t upTo, float sx, float sy) {
        for (; nextAbs < b.inlineAbs.size() && b.inlineAbs[nextAbs].first <= upTo; ++nextAbs) {
            b.inlineAbs[nextAbs].second->staticX = sx;
            b.inlineAbs[nextAbs].second->staticY = sy;
        }
    };
    float lastEndX = x0, lastLineY = y0;
    const Style& bs = *b.st;
    float sasc, sdesc;
    c.in.ts->metrics(bs, sasc, sdesc);
    struct Placed {
        Item* it;
        float x;
    };
    std::vector<Placed> line;
    auto lineHasContent = [&] { return std::any_of(line.begin(), line.end(), [](const Placed& p) { return p.it->k != Item::Gap; }); };
    std::deque<Item> pieces;  // items made while laying out: parts of words broken across lines, ellipses
    // ::first-line (CSS Pseudo 4, 2.1): the text of the block's first line is measured and drawn in its styles on
    // that line, and what does not go on it gets its own back once that line is done
    const Style* lineSt = b.firstLines && b.node ? b.node->firstLine.get() : nullptr;
    if (lineSt && b.ownItems.size() != b.items.size()) {
        b.ownItems.clear();
        for (auto& it : b.items) b.ownItems.push_back({it.st, it.text});
    }
    size_t at = 0;  // the item being laid out
    auto onFirstLine = [&](size_t from, bool on) {
        for (size_t i = from; i < b.items.size(); ++i) {
            Item& it = b.items[i];
            if (it.k != Item::Word && it.k != Item::Space) continue;
            const Box::OwnItem& own = b.ownItems[i];
            const Node* holder = it.inl ? it.inl : b.node;
            const Style* st = on && holder->firstLine ? holder->firstLine.get() : own.st;
            bool measured = it.w >= 0;
            it.st = st;
            it.bg = on ? lineSt->bg : Color{};
            it.text = on && st->textTransform && st->textTransform != own.st->textTransform ? transformText(own.text, st->textTransform) : own.text;
            it.w = measured ? c.in.ts->width(*st, it.text) : -1;
        }
    };
    if (lineSt) onFirstLine(0, true);
    float indent = b.firstLines ? bs.textIndent.resolve(avail) : 0;  // CSS Text 3, 8.1
    float x = indent, y = y0;
    bool first = true;
    // the room of the current line between the floats (CSS 2 9.5): lineX0 and lineAvail replace x0 and avail
    float lineX0 = x0, lineAvail = avail;
    auto band = [&]() {
        auto [L, R] = floatBand(c, y, bs.lh(), x0, x0 + avail);
        lineX0 = L;
        lineAvail = std::max(0.f, R - L);
    };
    // a line too narrow for what comes next moves down below a float, while one is beside it
    auto makeRoom = [&](float need) {
        for (int guard = 0; guard < 100 && !lineHasContent() && need > lineAvail + 0.01f && lineAvail < avail; ++guard) {
            float next = nextFloatBottom(c, y, x0, x0 + avail);
            if (!std::isfinite(next)) break;
            y = next;
            band();
        }
    };
    band();
    // floats among the content (CSS 2 9.5.1): one goes on the line it comes on when it fits beside what is on that line
    // already, and the line is shortened round it; one that does not fit waits, as do the floats after it, and goes
    // below the line, at the top of the next one
    std::vector<Box*> waiting;
    size_t lastBreak = 0;  // the item of the line before which the line last may break (0: none)
    auto placeWaiting = [&] {
        for (Box* f : waiting) placeFloat(c, *f, x0, avail, y);
        waiting.clear();
    };

    // vertical-align (CSS 2 10.8.1): how far below its parent's baseline a box's baseline goes, the box reaching
    // `above` over its baseline and `below` under it. top and bottom align with the line box instead (lineEdge).
    auto alignShift = [&](const Style& s, const Style& parent, float above, float below) -> float {
        float pa, pd;
        switch (s.vAlign) {
            case 2: return (above - below) / 2 - c.in.ts->xHeight(parent) / 2;
            case 4: return parent.fontSize / 5 + 1;  // (sub and super where Chrome puts them, by the parent's font size)
            case 5: return -(parent.fontSize / 3 + 1);
            case 6: c.in.ts->metrics(parent, pa, pd); return above - pa;
            case 7: c.in.ts->metrics(parent, pa, pd); return pd - below;
            case 8: return -s.vAlignLen.resolve(s.lh());
            default: return 0.f;
        }
    };
    // the inline element whose box holds element n's, or null for the line's own box
    auto inlineParent = [&](const Node* n) -> const Node* {
        for (const Node* p = n ? n->parent : nullptr; p && p != b.node && p->type == Node::T::Element && p->style; p = p->parent) {
            if (p->style->display == Display::Inline) return p;
            if (p->style->display != Display::Contents) break;
        }
        return nullptr;
    };
    auto styleOf = [&](const Node* inlineEl) -> const Style& { return inlineEl ? *inlineEl->style : bs; };
    // Each inline box aligns with its parent's, so the shifts of inline element n and those round it add up
    auto chainShift = [&](const Node* n) {
        float sh = 0;
        for (int guard = 0; n && n != b.node && n->style && n->style->display == Display::Inline && guard < 64; ++guard) {
            const Node* p = inlineParent(n);
            const Style& s = *n->style;
            if (s.vAlign != 0 && s.vAlign != 1 && s.vAlign != 3) {
                float a, d;
                c.in.ts->metrics(s, a, d);
                float half = (s.lh() - (a + d)) / 2;
                sh += alignShift(s, styleOf(p), a + half, d + half);
            }
            n = p;
        }
        return sh;
    };
    // For an image, a form control or an inline-block: 1 when it aligns with the top of the line box, 3 the bottom
    auto lineEdge = [](const Item& it) -> int { return atomicLike(it.k) && it.st && (it.st->vAlign == 1 || it.st->vAlign == 3) ? it.st->vAlign : 0; };
    std::vector<float> shifts;  // for each item of the line being committed, how far below the baseline it sits
    auto baseOf = [&](Item& it) -> float {
        // (in vertical writing a box or a picture sits on the central baseline, its middle halfway up the font's em box:
        // CSS Writing Modes 4, 4.2)
        if (c.turned && atomicLike(it.k) && it.st && it.st->vAlign == 0) return it.h / 2 + (sasc - sdesc) / 2;
        if (it.k == Item::Atomic) return it.base;
        if (it.k == Item::Widget) {
            WidgetKind wk = widget_kind(it.node);
            if (wk == WidgetKind::Check || wk == WidgetKind::Radio) return it.h - 2;
            if (wk == WidgetKind::TextArea) return it.h;
            float a, d;
            c.in.ts->metrics(*it.st, a, d);
            return (it.h - (a + d)) / 2 + a;
        }
        return it.h;
    };

    auto commit = [&](bool forced) {
        // spaces at the end of the line go, also those inside inline boxes that end there (CSS Text 3, 4.1.3)
        for (size_t k = line.size(); k-- > 0 && (line[k].it->k == Item::Space || line[k].it->k == Item::Gap);)
            if (line[k].it->k == Item::Space) {
                float w = line[k].it->w;
                line.erase(line.begin() + (std::ptrdiff_t)k);
                for (size_t m = k; m < line.size(); ++m) line[m].x -= w;
            }
        // a line with nothing on it but the edges of empty inline boxes with no margin, border or padding is no line
        // (CSS 2 9.4.2)
        if (!lineHasContent() && std::all_of(line.begin(), line.end(), [](const Placed& p) { return p.it->w <= 0.01f; })) {
            for (const Placed& p : line) unionBox(c, p.it->inl, lineX0 + p.x, y, 0, 0);  // (their boxes are empty, where the line is)
            line.clear();
        }
        if (line.empty() && !forced) {
            x = first ? indent : 0;
            return;
        }
        float lineW = line.empty() ? 0 : line.back().x + line.back().it->w;
        if (bs.textOverflow == 1 && bs.overflow != 0 && lineW > lineAvail + 0.5f) {
            // text-overflow: ellipsis (CSS Overflow 4, 3.1): what does not fit ends in an ellipsis instead
            const Style* last = line.back().it->st;
            float ew = c.in.ts->width(*last, L"\u2026");
            while (!line.empty() && line.back().x + line.back().it->w + ew > lineAvail + 0.5f) {
                Placed p = line.back();
                line.pop_back();
                if (p.it->k != Item::Word || p.x + ew >= lineAvail) continue;
                std::wstring keep = p.it->text;  // as much of the word as fits
                while (!keep.empty() && p.x + c.in.ts->width(*p.it->st, keep) + ew > lineAvail + 0.5f) keep.pop_back();
                if (keep.empty()) continue;
                Item cut = *p.it;
                cut.text = keep;
                cut.w = c.in.ts->width(*cut.st, keep);
                pieces.push_back(std::move(cut));
                line.push_back({&pieces.back(), p.x});
                break;
            }
            Item dots = line.empty() ? Item{} : *line.back().it;
            dots.k = Item::Word;
            dots.st = line.empty() ? last : dots.st;
            dots.text = L"\u2026";
            dots.src = nullptr;
            dots.w = ew;
            pieces.push_back(std::move(dots));
            line.push_back({&pieces.back(), line.empty() ? 0.f : line.back().x + line.back().it->w});
            lineW = line.back().x + ew;
        }
        const Style& strut = first && lineSt ? *lineSt : bs;  // the line's own box (a first line's: ::first-line's)
        float sa = sasc, sd = sdesc;
        if (&strut != &bs) c.in.ts->metrics(strut, sa, sd);
        float lh = strut.lh();
        float A = sa + (lh - (sa + sd)) / 2, D = lh - A;
        if (b.fillItem) A = D = 0;  // a block-level replaced element is a box of its own, in no line box (CSS 2 10.6.2)
        shifts.assign(line.size(), 0.f);
        for (size_t k = 0; k < line.size(); ++k) {
            Item& it = *line[k].it;
            if (it.k == Item::Gap || lineEdge(it)) continue;
            if (atomicLike(it.k)) {
                float bse = baseOf(it);
                const Node* p = inlineParent(it.inl);
                float sh = (it.st ? alignShift(*it.st, styleOf(p), bse, it.h - bse) : 0.f) + chainShift(p);
                shifts[k] = sh;
                A = std::max(A, bse - sh);
                D = std::max(D, it.h - bse + sh);
            } else {
                float a, d;
                c.in.ts->metrics(*it.st, a, d);
                float l = it.st->lh(), half = (l - (a + d)) / 2, sh = chainShift(it.inl);
                shifts[k] = sh;
                A = std::max(A, a + half - sh);
                D = std::max(D, d + half + sh);
            }
        }
        // boxes aligned with the top or bottom of the line box make it as tall as they need
        for (auto& p : line)
            if (int edge = lineEdge(*p.it)) {
                if (edge == 1) D = std::max(D, p.it->h - A);
                else A = std::max(A, p.it->h - D);
            }
        float baseline = y + A, lineH = A + D;
        // where an image, a form control or an inline-block goes: by its baseline, or at the line box's top or bottom
        auto topOf = [&](size_t k, float bse) {
            int edge = lineEdge(*line[k].it);
            return edge == 1 ? y : edge == 3 ? y + lineH - line[k].it->h : baseline + shifts[k] - bse;
        };
        // in the order it shows in (UAX #9, L2): from the highest level to the lowest odd one, each run of items at
        // that level or higher reversed; a line that reads right to left starts at its right end (its text-indent
        // there), and text-align's start and end are its right and left
        bool rtlLine = bs.rtl;
        uint8_t top = 0, lowOdd = 255;
        for (auto& p : line) {
            top = std::max(top, p.it->level);
            if (p.it->level & 1) lowOdd = std::min(lowOdd, p.it->level);
        }
        if (top > 0 || rtlLine) {
            std::vector<float> w(line.size());
            for (size_t k = 0; k < line.size(); ++k) w[k] = k + 1 < line.size() ? line[k + 1].x - line[k].x : line[k].it->w;
            std::vector<size_t> order(line.size());
            for (size_t k = 0; k < order.size(); ++k) order[k] = k;
            for (int lv = top; lv >= (int)lowOdd && lv > 0; --lv)
                for (size_t k = 0; k < order.size();) {
                    if (line[order[k]].it->level < lv) {
                        ++k;
                        continue;
                    }
                    size_t e = k;
                    while (e < order.size() && line[order[e]].it->level >= lv) ++e;
                    std::reverse(order.begin() + k, order.begin() + e);
                    k = e;
                }
            std::vector<Placed> shown;
            float px = rtlLine || line.empty() ? 0 : line[0].x;
            for (size_t k : order) {
                shown.push_back({line[k].it, px});
                px += w[k];
            }
            line = std::move(shown);
        }
        uint8_t align = bs.textAlign;
        if (rtlLine) align = align == 0 || align == 4 ? 1 : align == 5 ? 3 : align;
        float off = 0;
        if (align == 1 || align == 5) off = lineAvail - lineW;
        else if (align == 2) off = (lineAvail - lineW) / 2;
        if (off < 0) off = 0;
        // ::first-line's background, behind the text of the line and the boxes on it
        size_t lastRect = SIZE_MAX;
        for (size_t k = 0; k < line.size(); ++k) {
            const Item& it = *line[k].it;
            if ((it.k != Item::Word && it.k != Item::Space) || it.bg.transparent() || it.st->hidden) continue;
            float a, de;
            c.in.ts->metrics(*it.st, a, de);
            float rx = lineX0 + off + line[k].x, ry = baseline - a + shifts[k];
            Color col = faded(it.bg, *it.st);
            if (lastRect != SIZE_MAX) {  // (one rectangle for a run with the same colour and height, without seams)
                DItem& r = c.out.items[lastRect];
                if (std::fabs(r.x + r.w - rx) < 0.01f && r.y == ry && r.h == a + de && r.c.r == col.r && r.c.g == col.g && r.c.b == col.b && r.c.a == col.a) {
                    r.w += it.w;
                    continue;
                }
            }
            DItem d;
            d.k = DItem::K::Rect;
            d.x = rx;
            d.y = ry;
            d.w = it.w;
            d.h = a + de;
            d.c = col;
            lastRect = push(c, std::move(d));
        }
        // The boxes of the inline elements on the line (CSS 2 10.6.1; CSS Break 3, 5.4, box-decoration-break: slice):
        // each as wide as its items there and as tall as its font's ascent and descent, with its padding and borders
        // over and under that. The line that has its left edge has its left border, padding and corners, and the one
        // that has its right edge its right ones. The outermost come first, under those inside them.
        struct Fragment {
            Node* el;
            float x0, x1;
            bool left, right;
        };
        std::vector<Fragment> fragments;
        std::vector<Node*> around;
        for (size_t k = 0; k < line.size(); ++k) {
            const Item& it = *line[k].it;
            float fx = lineX0 + off + line[k].x;
            around.clear();
            for (Node* p = atomicLike(it.k) ? (it.inl ? it.inl->parent : nullptr) : it.inl; p && p != b.node; p = p->parent)
                if (p->type == Node::T::Element && p->style && p->style->display == Display::Inline) around.push_back(p);
            for (size_t e = around.size(); e-- > 0;) {
                Node* el = around[e];
                auto f = std::find_if(fragments.begin(), fragments.end(), [&](const Fragment& g) { return g.el == el; });
                if (f == fragments.end()) f = fragments.insert(fragments.end(), {el, FLT_MAX, -FLT_MAX, false, false});
                float from = fx, to = fx + it.w;
                if (it.k == Item::Gap && it.inl == el) {  // its own edge, outside which its margin is
                    if (it.gapSide == 3) from += std::max(0.f, it.st->margin[3].resolve(0)), f->left = true;
                    else to -= std::max(0.f, it.st->margin[1].resolve(0)), f->right = true;
                }
                f->x0 = std::min(f->x0, from);
                f->x1 = std::max(f->x1, to);
            }
        }
        for (const Fragment& f : fragments) {
            const Style& es = *turnedStyle(c, first && lineSt && f.el->firstLine ? f.el->firstLine.get() : f.el->style.get());
            float a, de;
            c.in.ts->metrics(es, a, de);
            float top = baseline + chainShift(f.el) - a - inlineEdge(es, 0, false);
            float h = inlineEdge(es, 0, false) + a + de + inlineEdge(es, 2, false);
            float w = std::max(0.f, f.x1 - f.x0);
            unionBox(c, f.el, f.x0, top, w, h);
            if (!paintsInlineBox(es)) continue;
            float bw[4] = {es.border[0], f.right ? es.border[1] : 0, es.border[2], f.left ? es.border[3] : 0};
            float pad[4] = {std::max(0.f, es.padding[0].resolve(0)), f.right ? std::max(0.f, es.padding[1].resolve(0)) : 0,
                            std::max(0.f, es.padding[2].resolve(0)), f.left ? std::max(0.f, es.padding[3].resolve(0)) : 0};
            std::shared_ptr<const Radii> radii = es.radii;
            if (radii && !(f.left && f.right)) {  // (the corners on a side the box goes on past are square)
                auto cut = std::make_shared<Radii>(*radii);
                if (!f.left)
                    for (int k : {0, 3}) cut->x[k] = cut->y[k] = Len{Len::Px, 0};
                if (!f.right)
                    for (int k : {1, 2}) cut->x[k] = cut->y[k] = Len{Len::Px, 0};
                radii = std::move(cut);
            }
            size_t bgFirst, bgEnd;
            size_t from = pushDecoration(c, es, bw, pad, std::move(radii), bgFirst, bgEnd);
            for (size_t d = from; d < c.out.items.size(); ++d) {
                c.out.items[d].x = f.x0;
                c.out.items[d].y = top;
                c.out.items[d].w = w;
                c.out.items[d].h = h;
            }
        }
        size_t i = 0;
        while (i < line.size()) {
            Item& it = *line[i].it;
            float fx = lineX0 + off + line[i].x;
            if (!b.items.empty() && &it >= b.items.data() && &it < b.items.data() + b.items.size()) placeAbs((size_t)(&it - b.items.data()), fx, y);
            if (it.k == Item::Gap) {
                ++i;
                continue;
            }
            if (it.k == Item::Atomic) {
                float topY = topOf(i, baseOf(it));
                shift(c, it.m0, it.m1, fx, topY);
                if (it.link) addLink(c, fx, topY, it.w, it.h, it.link);
                for (Node* p = it.inl ? it.inl->parent : nullptr; p && p != b.node; p = p->parent) unionBox(c, p, fx, topY, it.w, it.h);
                ++i;
                continue;
            }
            if (it.k == Item::Image || it.k == Item::Widget) {
                float iy = topOf(i, baseOf(it));
                if (!it.st->hidden) {
                    if (it.k == Item::Image) {
                        const Style& is = *it.st;
                        std::shared_ptr<const Shadows> shadows = boxShadows(is);
                        bool borders = is.border[0] > 0 || is.border[1] > 0 || is.border[2] > 0 || is.border[3] > 0;
                        if (!is.bg.transparent() || borders || shadows) {
                            DItem deco;
                            deco.k = DItem::K::Box;
                            deco.x = fx;
                            deco.y = iy;
                            deco.w = it.w;
                            deco.h = it.h;
                            deco.c = faded(is.bg, is);
                            deco.radii = is.radii;
                            deco.shadows = shadows;
                            deco.shadowParts = 3;
                            for (int k = 0; k < 4; ++k) {
                                deco.bw[k] = is.border[k];
                                deco.bc[k] = faded(is.borderColor[k], is);
                                deco.bs[k] = is.borderStyle[k];
                            }
                            push(c, std::move(deco));
                        }
                        // the content box; rounded corners trim the picture (CSS Backgrounds 3, 5.3)
                        float cx = fx + it.edge[3], cy = iy + it.edge[0];
                        float cw = std::max(0.f, it.w - it.edge[1] - it.edge[3]), ch = std::max(0.f, it.h - it.edge[0] - it.edge[2]);
                        CornerRadii inner = is.radii ? moved_radii(used_radii(*is.radii, it.w, it.h), it.edge[0], it.edge[1], it.edge[2], it.edge[3]) : CornerRadii{};
                        if (inner.any()) {
                            auto shape = std::make_shared<ClipShape>();
                            auto round = std::make_shared<Radii>();
                            for (int k = 0; k < 4; ++k) {
                                round->x[k] = Len{Len::Px, inner.x[k]};
                                round->y[k] = Len{Len::Px, inner.y[k]};
                            }
                            shape->round = std::move(round);
                            DItem clip;
                            clip.k = DItem::K::PushClip;
                            clip.shape = std::move(shape);
                            clip.x = cx;
                            clip.y = cy;
                            clip.w = cw;
                            clip.h = ch;
                            push(c, std::move(clip));
                        }
                        DItem d;
                        d.k = it.svg >= 0 ? DItem::K::Svg : it.node && frame_host(it.node) ? DItem::K::Frame : DItem::K::Image;
                        d.node = it.node;
                        d.objectFit = it.st->objectFit;
                        d.objectPos[0] = it.st->objectPos[0];
                        d.objectPos[1] = it.st->objectPos[1];
                        d.x = cx;
                        d.y = cy;
                        d.w = cw;
                        d.h = ch;
                        d.img = it.svg >= 0 ? it.svg : it.img;
                        push(c, std::move(d));
                        // the elements inside an svg: boxes around what they draw, for getBoundingClientRect
                        if (it.svg >= 0 && it.svg < (int)c.out.svgs.size())
                            svg_element_boxes(c.out.svgs[it.svg], c.out.svgShapes, cx, cy, cw, ch,
                                              [&](const Node* shape, float bx, float by, float bw, float bh) {
                                                  for (const Node* p = shape; p && p != it.node; p = p->parent)
                                                      unionBox(c, const_cast<Node*>(p), bx, by, bw, bh);
                                              });
                        if (inner.any()) {
                            DItem pop;
                            pop.k = DItem::K::PopClip;
                            push(c, std::move(pop));
                        }
                        if (it.node && widget_kind(it.node) == WidgetKind::Media) {  // its controls, over the content box
                            c.out.widgets.push_back({it.node, cx, cy, cw, ch, it.st, (int16_t)std::clamp(c.layer, -30000, 30000)});
                            DItem bar;
                            bar.k = DItem::K::Widget;
                            bar.x = cx;
                            bar.y = cy;
                            bar.w = cw;
                            bar.h = ch;
                            bar.img = (int)c.out.widgets.size() - 1;
                            push(c, std::move(bar));
                        }
                    } else {
                        c.out.widgets.push_back({it.node, fx, iy, it.w, it.h, it.st, (int16_t)std::clamp(c.layer, -30000, 30000)});
                        DItem d;
                        d.k = DItem::K::Widget;
                        d.x = fx;
                        d.y = iy;
                        d.w = it.w;
                        d.h = it.h;
                        d.img = (int)c.out.widgets.size() - 1;
                        push(c, std::move(d));
                    }
                }
                if (it.link) addLink(c, fx, iy, it.w, it.h, it.link);
                for (Node* p = it.inl; p && p != b.node; p = p->parent) unionBox(c, p, fx, iy, it.w, it.h);
                if (it.inl == b.node && it.inl) setBox(c, it.inl, fx, iy, it.w, it.h);
                ++i;
                continue;
            }
            float wsum = it.w;
            size_t j = i + 1;
            while (j < line.size()) {
                Item& n = *line[j].it;
                if (n.k != Item::Word && n.k != Item::Space) break;
                if (n.st != it.st || n.link != it.link || n.inl != it.inl || n.level != it.level || n.override != it.override) break;
                wsum = line[j].x + n.w - line[i].x;
                ++j;
            }
            bool rtlRun = it.level & 1;  // (its items show in the reverse of their order in the text)
            std::wstring txt;
            std::vector<TextPiece> srcs;  // where its characters come from
            if (it.override) txt = it.override == 2 ? L'\u202E' : L'\u202D';  // (its characters in the order of the override)
            for (size_t k = 0; k < j - i; ++k) {
                Item& n = *line[rtlRun ? j - 1 - k : i + k].it;
                if (n.src) srcs.push_back({(uint32_t)txt.size(), n.src, n.srcOff});
                txt += n.text;
            }
            if (it.override) txt += L'\u202C';
            float a, de;
            c.in.ts->metrics(*it.st, a, de);
            float ty = baseline - a + shifts[i];
            if (!it.st->hidden) emitText(c, fx, ty, wsum, a + de, *it.st, txt, y, lineH, &srcs, rtlRun);
            if (it.link) addLink(c, fx, ty, wsum, a + de, it.link);
            for (Node* p = it.inl; p && p != b.node; p = p->parent) {  // (an enclosing inline is as tall as its own font)
                float pa = a, pd = de;
                if (p != it.inl && p->style) c.in.ts->metrics(*p->style, pa, pd);
                unionBox(c, p, fx, ty + a - pa, wsum, pa + pd);
            }
            i = j;
        }
        b.lastBaseline = baseline;
        if (first) {
            b.firstBaseline = baseline;
            first = false;
            if (lineSt) onFirstLine(at, false);
        }
        lastEndX = lineX0 + off + lineW;
        lastLineY = y;
        y += lineH;
        line.clear();
        lastBreak = 0;
        x = 0;
        placeWaiting();
        band();
    };
    // The line ends before the item at hand: the starts of the inline boxes it opens go on with it to the next line
    // or before its item `from`, which goes on to the next line with what follows it: a word whose pieces are in
    // different inline boxes moves down whole (CSS Text 3, 5.1: their edges are no soft wrap opportunity)
    auto wrap = [&](size_t from) {
        size_t keep = from;
        while (keep > 0 && line[keep - 1].it->k == Item::Gap && line[keep - 1].it->gapSide == (line[keep - 1].it->st->rtl ? 1 : 3)) --keep;
        std::vector<Placed> carried(line.begin() + (std::ptrdiff_t)keep, line.end());
        line.erase(line.begin() + (std::ptrdiff_t)keep, line.end());
        // (words moved off the first line take the styles of the line they go on)
        size_t at0 = at;
        for (const Placed& p : carried)
            if (p.it >= b.items.data() && p.it < b.items.data() + b.items.size()) at = std::min(at, (size_t)(p.it - b.items.data()));
        commit(false);
        at = at0;
        for (const Placed& p : carried) {
            line.push_back({p.it, x});
            x += p.it->w;
        }
    };
    // The item at hand does not fit on the line: the line ends at the last place it may, before this item or before
    // an earlier one (lastBreak); with none, the item overflows the line
    auto breaksBefore = [&](const Item& it) {
        for (size_t k = line.size(); k-- > 0;)
            if (line[k].it->k != Item::Gap) return it.brk && wrapsBetween(b, *line[k].it, it);
        return false;
    };
    auto makeBreak = [&](const Item& it) {
        if (!lineHasContent() || x + it.w <= lineAvail + 0.01f) return;
        if (breaksBefore(it)) wrap(line.size());
        else if (lastBreak > 0) wrap(lastBreak);
    };
    // an item goes on the line, noting whether the line may break before it
    auto place = [&](Item& it) {
        if (lineHasContent() && breaksBefore(it)) lastBreak = line.size();
        line.push_back({&it, x});
        x += it.w;
    };
    // A word too long for any line breaks where it has to (overflow-wrap: anywhere) or anywhere (word-break:
    // break-all): the part that fits goes on this line, the rest on the next ones
    auto breakWord = [&](Item& it) {
        std::wstring rest = it.text;
        while (!rest.empty()) {
            float room = lineAvail - x;
            size_t n = 0;
            while (n < rest.size() && c.in.ts->width(*it.st, rest.substr(0, n + 1)) <= room + 0.01f) ++n;
            if (n > 0 && n < rest.size() && (rest[n - 1] & 0xFC00) == 0xD800) --n;  // not inside a surrogate pair
            if (n == 0 && !lineHasContent()) n = rest.size() > 1 && (rest[0] & 0xFC00) == 0xD800 ? 2 : 1;
            if (n == 0) {
                wrap(line.size());
                continue;
            }
            Item part = it;
            part.srcOff = it.srcOff + (uint32_t)(it.text.size() - rest.size());
            part.text = rest.substr(0, n);
            part.w = c.in.ts->width(*it.st, part.text);
            pieces.push_back(std::move(part));
            line.push_back({&pieces.back(), x});
            x += pieces.back().w;
            rest.erase(0, n);
            if (!rest.empty()) commit(false);
        }
    };

    for (auto& it : b.items) {
        at = (size_t)(&it - b.items.data());
        switch (it.k) {
            case Item::Break: {  // (its box, as other engines give it: where it ends the line, from the line's top as tall
                                 // as its font; the caret shows there on a line with nothing else)
                commit(true);
                float a, de;
                c.in.ts->metrics(*it.st, a, de);
                setBox(c, it.node, lastEndX, lastLineY, 0, a + de);
                break;
            }
            case Item::Space:
                if (!lineHasContent()) break;
                ensureW(c, it);
                line.push_back({&it, x});
                x += it.w;
                break;
            case Item::Gap:
                line.push_back({&it, x});
                x += it.w;
                break;
            case Item::Float: {
                Box& fb = *it.box;
                edges(fb, avail);
                // whether it fits beside the line's content: less the spaces at its end, which go if the line ends
                // there, and with the ends of the inline boxes that close right after the float (as Chrome has it)
                float used = x + floatWidth(c, fb, avail) + fb.m[1] + fb.m[3];
                for (size_t k = line.size(); k-- > 0 && (line[k].it->k == Item::Space || line[k].it->k == Item::Gap);)
                    if (line[k].it->k == Item::Space) used -= line[k].it->w;
                for (size_t k = at + 1; k < b.items.size() && b.items[k].k == Item::Gap && b.items[k].gapSide == (b.items[k].st->rtl ? 3 : 1); ++k)
                    used += b.items[k].w;
                if (waiting.empty() && (!lineHasContent() || used <= lineAvail + 0.01f)) {
                    placeFloat(c, fb, x0, avail, y);
                    band();
                } else {
                    waiting.push_back(&fb);
                }
                break;
            }
            case Item::Atomic: {
                Box& ab = *it.box;
                ab.forcedW = ab.forcedH = -1;
                if (!ab.st->width.definite()) {
                    intrinsic(c, ab);
                    edges(ab, avail);
                    float hm = ab.m[1] + ab.m[3], hpb = hpbOf(ab);
                    float fit = std::min(std::max(ab.minW, avail), ab.maxW) - hm;
                    if (ab.st->maxWidth.definite()) fit = std::min(fit, ab.st->maxWidth.resolve(avail) + (ab.st->borderBox ? 0 : hpb));
                    if (ab.st->minWidth.definite()) fit = std::max(fit, ab.st->minWidth.resolve(avail) + (ab.st->borderBox ? 0 : hpb));
                    ab.forcedW = std::max(0.f, fit);
                } else {
                    edges(ab, avail);
                }
                it.m0 = mark(c);
                layoutBox(c, ab, 0, ab.m[0], avail);
                it.m1 = mark(c);
                it.w = ab.m[3] + ab.w + ab.m[1];
                it.h = ab.y + ab.h + ab.m[2];
                // an inline-block by its last baseline; an inline table, flex or grid container by its first (CSS Align
                // 3, 4.2); one that has none, or is a scroll container, by its bottom margin edge (9.1)
                float base = ab.kind == BK::Block && !ab.replaced ? ab.lastBaseline : ab.firstBaseline;
                it.base = (base >= 0 && !ab.st->scrollContainer()) ? base : it.h;
                makeBreak(it);
                makeRoom(it.w);
                place(it);
                break;
            }
            default: {
                if ((it.k == Item::Image || it.k == Item::Widget) && it.st) {
                    // Percentage sizes and max-width are relative to the line box.
                    float ow = it.w, oh = it.h;
                    float eH = it.edge[1] + it.edge[3], eV = it.edge[0] + it.edge[2], outer = it.st->borderBox ? 0 : eH;
                    if (it.st->width.u == Len::Pct) it.w = it.st->width.resolve(avail) + outer;
                    if (it.st->maxWidth.u == Len::Pct || it.st->maxWidth.u == Len::Px) it.w = std::min(it.w, it.st->maxWidth.resolve(avail) + outer);
                    if (b.fillItem && avail > 0) {
                        WidgetKind wk = it.k == Item::Widget ? widget_kind(it.node) : WidgetKind::None;
                        if (wk != WidgetKind::Check && wk != WidgetKind::Radio) it.w = avail;
                    }
                    if (it.k == Item::Image && it.w != ow && ow > eH && it.st->height.u != Len::Px) it.h = (oh - eV) * (it.w - eH) / (ow - eH) + eV;
                    if (it.k == Item::Image && it.st->height.u == Len::Pct && c.lineBlockH >= 0)
                        it.h = it.st->height.resolve(c.lineBlockH) + (it.st->borderBox ? 0 : eV);
                    if (it.svg >= 0) {
                        if (it.st->width.u == Len::Auto && !b.fillItem)
                            it.w = (it.st->height.definite() && it.h >= 0 && it.aspect > 0 ? (it.h - eV) * it.aspect : avail) + eH;
                        if (it.h < 0) it.h = (it.aspect > 0 ? std::max(0.f, it.w - eH) / it.aspect : 150) + eV;
                    }
                }
                ensureW(c, it);
                bool breakable = it.k == Item::Word && wraps(it.st) && it.text.size() > 1;
                if (breakable && it.st->wordBreak == 1 && x + it.w > lineAvail + 0.01f) {  // fills this line first
                    breakWord(it);
                    break;
                }
                makeBreak(it);
                if (breakable && (it.st->overflowWrap != 0 || it.st->wordBreak == 3) && !lineHasContent() && x + it.w > lineAvail + 0.01f) {
                    breakWord(it);
                    break;
                }
                if (it.k == Item::Word || atomicLike(it.k)) makeRoom(it.w);
                place(it);
            }
        }
    }
    at = b.items.size();
    if (!line.empty()) commit(false);
    placeWaiting();
    placeAbs(SIZE_MAX, lastEndX, lastLineY);
    return y - y0;
}

// A table's rows and cells (CSS 2 17.5). A table taller than its rows (minHeight) gives them the rest, in proportion
// to their heights.
float layoutTable(Ctx& c, Box& t, float ix, float iy, float availW, float minHeight) {
    Cols cs = tableCols(c, t);
    int n = cs.n;
    float sp = cs.spacing, spY = cs.spacingY;
    if (n == 0) return 0;
    float avail = availW - sp * (n + 1);
    std::vector<float> w = fixedLayout(t) ? fixedColumns(t, cs, avail) : autoColumns(cs, avail);

    struct CI {
        Box* cell;
        Mark m0, m1;
    };
    struct RowDone {
        Box* row;
        Mark m0, m1;
        size_t paint;
        float y, h;
        std::vector<CI> cells;
    };
    std::vector<RowDone> done;
    float y = iy + spY;
    for (auto& rp : t.kids) {
        Box& r = *rp;
        Mark rowStart = mark(c);
        size_t rowPaint = SIZE_MAX;
        if (r.st && !r.st->bg.transparent() && !r.st->hidden) {
            DItem d;
            d.k = DItem::K::Rect;
            d.c = faded(r.st->bg, *r.st);
            rowPaint = push(c, std::move(d));
        }
        // (the columns go from the right when the table reads right to left: CSS 2 17.5, CSS Tables 3)
        bool rtl = t.st && t.st->rtl;
        float x = rtl ? ix + availW - sp : ix + sp, rowH = 0;
        int col = 0;
        std::vector<CI> infos;
        for (auto& cp : r.kids) {
            Box& cell = *cp;
            if (col >= n) break;
            int span = std::min(cell.span, n - col);
            float cwid = sp * (span - 1);
            for (int i = col; i < col + span; ++i) cwid += w[i];
            Mark a = mark(c);
            layoutBox(c, cell, rtl ? x - cwid : x, y, cwid);
            infos.push_back({&cell, a, mark(c)});
            rowH = std::max(rowH, cell.h);
            x += rtl ? -(cwid + sp) : cwid + sp;
            col += span;
        }
        if (r.st && r.st->height.u == Len::Px) rowH = std::max(rowH, r.st->height.v);
        for (auto& ci : infos) {
            Box& cell = *ci.cell;
            float extra = rowH - cell.h;
            if (extra > 0.01f) {
                uint8_t va = cell.st ? cell.st->vAlign : 2;
                float dy = va == 3 ? extra : va == 2 ? extra / 2 : 0;
                if (dy > 0) shift(c, ci.m0, ci.m1, 0, dy, cell.paintIdx, cell.node);
                setHeight(c, cell, rowH);
            }
        }
        if (rowPaint != SIZE_MAX) {
            DItem& d = c.out.items[rowPaint];
            d.x = ix;
            d.y = y;
            d.w = availW;
            d.h = rowH;
        }
        if (r.node) setBox(c, r.node, ix, y, availW, rowH);
        done.push_back({&r, rowStart, mark(c), rowPaint, y, rowH, std::move(infos)});
        y += rowH + spY;
    }
    float extra = minHeight - (y - iy), total = 0;
    for (auto& d : done) total += d.h;
    if (extra > 0.5f && !done.empty()) {  // the rows grow, the ones below move down, and their cells align again
        float moved = 0;
        for (auto& d : done) {
            float grow = total > 0 ? extra * d.h / total : extra / done.size();
            shift(c, d.m0, d.m1, 0, moved);
            float h = d.h + grow;
            for (auto& ci : d.cells) {
                Box& cell = *ci.cell;
                uint8_t va = cell.st ? cell.st->vAlign : 2;
                float dy = va == 3 ? grow : va == 2 ? grow / 2 : 0;
                if (dy > 0) shift(c, ci.m0, ci.m1, 0, dy, cell.paintIdx, cell.node);
                cell.y += moved;
                setHeight(c, cell, h);
                if (cell.node) cell.node->by += moved;
            }
            if (d.paint != SIZE_MAX) c.out.items[d.paint].h = h;
            if (d.row->node) setBox(c, d.row->node, ix, d.y + moved, availW, h);
            moved += grow;
        }
        y += moved;
    }
    return y - iy;
}

bool hasGrowKid(const Box& b) {
    for (auto& k : b.kids)
        if (k->kind != BK::Anon && k->kind != BK::Marker && k->st && k->st->flexGrow > 0) return true;
    return false;
}
// Whether the layout of what is inside a box depends on the box's height: positioned boxes it is the containing
// block of that are placed from its bottom edge or sized from its height, or children with percentage heights.
// Such a flex item, once stretched, is laid out again with its stretched height (Flexbox 9.4 step 11).
bool dependsOnHeight(const Box& b) {
    auto pct = [](const Style* st) { return st->height.u == Len::Pct || st->minHeight.u == Len::Pct || st->maxHeight.u == Len::Pct; };
    for (auto& a : b.abs)
        if (const Style* st = a->st; st && (st->inset[2].u != Len::Auto || st->inset[0].u == Len::Pct || pct(st))) return true;
    for (auto& k : b.kids)
        if (k->kind != BK::Anon && k->kind != BK::Marker && k->st && pct(k->st)) return true;
    return false;
}

// Flexbox: single- and multi-line rows, columns, grow/shrink, gaps, justify-content, align-items, auto margins.
// `lower` is the main (column) or cross (row) size the container must reach and `upper` the one it may not pass; -1
// stands for none. They are equal when the container's height is definite.
// A flex or grid container whose inline direction is right to left lays its items out left to right and then mirrors
// them: each one's margin box goes to the other side of the content box, x to ix + W (CSS Writing Modes 4, 2.1: its
// inline axis starts on the right, and with it flex rows and grid columns)
void mirrorItem(Ctx& c, Box& it, const Mark& m0, const Mark& m1, float ix, float W) {
    float left = it.x - it.m[3], right = it.x + it.w + it.m[1];
    moveBox(c, it, m0, m1, (2 * ix + W - right) - left, 0);
}

float layoutFlex(Ctx& c, Box& b, float ix, float iy, float W, float lower, float upper) {
    const Style& s = *b.st;
    bool col = s.flexDir >= 2, rev = s.flexDir == 1 || s.flexDir == 3;
    for (auto& k : b.kids)
        if (k->kind == BK::Marker && k->target) {
            k->target->staticX = ix;
            k->target->staticY = iy;
            k->target->staticRight = ix + W, k->target->staticRtl = s.rtl;
        }
    std::vector<Box*> items = orderedItems(b);
    if (rev) std::reverse(items.begin(), items.end());
    size_t n = items.size();
    if (!n) return std::max(0.f, lower);
    auto fst = [](Box* it) -> const Style* { return it->kind == BK::Anon ? nullptr : it->st; };
    auto alignOf = [&](Box* it) -> uint8_t {
        const Style* st = fst(it);
        return (st && st->alignSelf != 255) ? st->alignSelf : s.alignItems;
    };

    if (col) {
        float gap = s.gapRow, y = iy;
        const bool definiteH = lower >= 0 && lower == upper;  // (else the container is as tall as its items make it)
        struct CI {
            Box* b;
            Mark m0, m1;
            float base, floor;  // the flex base size and the automatic or given minimum, both border-box heights
        };
        std::vector<CI> ci;
        for (Box* it : items) {
            const Style* st = fst(it);
            uint8_t al = alignOf(it);
            it->oof = true;
            it->forcedW = it->forcedH = -1;
            bool defW = st && st->width.definite();
            bool mlA = st && st->margin[3].u == Len::Auto, mrA = st && st->margin[1].u == Len::Auto;
            if (!defW && (al != 0 || mlA || mrA)) {
                intrinsic(c, *it);
                edges(*it, W);
                it->forcedW = std::max(0.f, std::min(std::max(it->minW, W), it->maxW) - it->m[1] - it->m[3]);
            } else if (!defW) {
                edges(*it, W);
                it->forcedW = std::max(0.f, W - it->m[1] - it->m[3]);
            } else {
                edges(*it, W);
            }
            if (st && it->forcedW >= 0 && st->maxWidth.definite())
                it->forcedW = std::min(it->forcedW, st->maxWidth.resolve(W) + (st->borderBox ? 0 : hpbOf(*it)));
            // base: a flex-basis the item starts from (9.2 A), its border-box height; a percentage is of the
            // container's height when that is definite (flex: 1 is 0%), else the item counts with its content
            float cap = -1, floor = -1, base = -1;
            if (st && !it->replaced) {
                bool pxBasis = st->flexBasis.u == Len::Px, pctBasis = st->flexBasis.u == Len::Pct;
                float edge = st->borderBox ? 0 : vpbOf(*it);
                if (definiteH && (pxBasis || pctBasis)) {
                    base = st->flexBasis.resolve(lower) + edge;
                    it->forcedH = base;
                } else if (pxBasis) {
                    // Flexbox 9.9.1: in a container whose height is not definite an item counts with its content
                    // height; its flex basis only caps one that cannot grow and floors one that cannot shrink
                    if (st->flexGrow <= 0) cap = st->flexBasis.v + edge;
                    if (st->flexShrink <= 0) floor = st->flexBasis.v + edge;
                } else if (st->height.u == Len::Px) {
                    it->forcedH = st->height.v + edge;
                }
            }
            Mark a = mark(c);
            layoutBox(c, *it, ix, y + it->m[0], W);
            if (cap >= 0 && it->h > cap) setHeight(c, *it, cap);
            else if (floor >= 0 && it->h < floor) setHeight(c, *it, floor);
            // the least the item may take (Flexbox 4.5): its min-height, else nothing for a scroll container and its
            // content's height for any other
            float edge = vpbOf(*it), least = it->naturalH + edge;
            if (st && st->minHeight.definite() && (st->minHeight.u == Len::Px || definiteH))
                least = st->minHeight.resolve(lower) + (st->borderBox ? 0 : edge);
            else if (st && st->scrollContainer())
                least = edge;
            if (base >= 0) {  // the hypothetical size (9.2 C): the base, but not below the minimum or above max-height
                float hyp = std::max(base, least);
                if (st->maxHeight.u == Len::Px) hyp = std::min(hyp, std::max(least, st->maxHeight.v + (st->borderBox ? 0 : edge)));
                if (std::fabs(hyp - it->h) > 0.01f) setHeight(c, *it, hyp);
            } else {
                base = it->h;
            }
            float freeX = W - (it->m[3] + it->w + it->m[1]), dx = 0;
            if (freeX > 0.01f) {
                if (mlA && mrA) dx = freeX / 2;
                else if (mlA) dx = freeX;
                else if (mrA) dx = 0;
                else if (al == 2) dx = freeX / 2;
                else if (al == 3) dx = freeX;
            }
            moveBox(c, *it, a, mark(c), dx, 0);
            ci.push_back({it, a, mark(c), base, std::min(least, it->h)});
            y = it->y + it->h + it->m[2] + gap;
            if (b.firstBaseline < 0 && it->firstBaseline >= 0) b.firstBaseline = it->firstBaseline;
        }
        float total = y - gap - iy;
        if (lower > total + 0.5f) {
            float freeY = lower - total, sumGrow = 0;
            for (auto& e : ci)
                if (const Style* st = fst(e.b)) sumGrow += st->flexGrow;
            if (sumGrow > 0) {
                // Resolving the flexible lengths (9.7): the free space is what the flex base sizes leave (the
                // hypothetical size of an item that cannot grow, or whose base is above it), shared by flex-grow
                // (all of it only when the factors add up to 1 or more); an item that would come out below its
                // minimum is held there, and the rest is shared again
                std::vector<float> target(ci.size());
                std::vector<bool> frozen(ci.size());
                for (size_t i = 0; i < ci.size(); ++i) {
                    const Style* st = fst(ci[i].b);
                    frozen[i] = !st || st->flexGrow <= 0 || ci[i].base > ci[i].b->h;
                    target[i] = ci[i].b->h;
                }
                for (size_t round = 0; round <= ci.size(); ++round) {
                    float free = lower - total, grows = 0;
                    for (size_t i = 0; i < ci.size(); ++i) {
                        free += ci[i].b->h - (frozen[i] ? target[i] : ci[i].base);
                        if (!frozen[i]) grows += fst(ci[i].b)->flexGrow;
                    }
                    if (grows <= 0) break;
                    if (grows < 1) free *= grows;
                    bool violated = false;
                    for (size_t i = 0; i < ci.size(); ++i) {
                        if (frozen[i]) continue;
                        target[i] = ci[i].base + std::max(0.f, free) * fst(ci[i].b)->flexGrow / grows;
                        if (target[i] < ci[i].floor) target[i] = ci[i].floor, frozen[i] = violated = true;
                    }
                    if (!violated) break;
                }
                float acc = 0;
                for (size_t i = 0; i < ci.size(); ++i) {
                    moveBox(c, *ci[i].b, ci[i].m0, ci[i].m1, 0, acc);
                    float extra = target[i] - ci[i].b->h;
                    if (std::fabs(extra) > 0.01f) {
                        setHeight(c, *ci[i].b, target[i]);
                        acc += extra;
                    }
                }
            } else {
                float lead = 0, between = 0;
                switch (s.justify) {
                    case 1: lead = freeY / 2; break;
                    case 2: lead = freeY; break;
                    case 3: between = n > 1 ? freeY / (n - 1) : 0; break;
                    case 4: between = freeY / n; lead = between / 2; break;
                    case 5: between = freeY / (n + 1); lead = between; break;
                }
                float off = lead;
                for (auto& e : ci) {
                    moveBox(c, *e.b, e.m0, e.m1, 0, off);
                    off += between;
                }
            }
            total = lower;
        } else if (upper >= 0 && total > upper + 0.5f) {
            // Negative free space (Flexbox 9.7): items give up height in proportion to flex-shrink times their inner
            // size, each down to its minimum: its min-height, or when that is automatic (4.5) nothing for a scroll
            // container and the height of its content for any other item.
            struct Part {
                float size, target, floor, weight;
                bool frozen;
            };
            std::vector<Part> parts;
            for (auto& e : ci) {
                const Style* st = fst(e.b);
                float size = e.b->h, edge = vpbOf(*e.b);
                float floor = e.b->naturalH + edge;
                if (st && st->minHeight.u == Len::Px) floor = st->minHeight.v + (st->borderBox ? 0 : edge);
                else if (st && st->scrollContainer()) floor = edge;
                float weight = (st ? st->flexShrink : 1) * std::max(0.f, size - edge);
                parts.push_back({size, size, std::min(floor, size), weight, weight <= 0});
            }
            float over = total - upper;
            for (size_t round = 0; round <= parts.size(); ++round) {
                float given = 0, weights = 0;
                for (auto& part : parts) {
                    if (part.frozen) given += part.size - part.target;
                    else weights += part.weight;
                }
                if (weights <= 0 || over - given <= 0) break;
                bool violated = false;
                for (auto& part : parts) {
                    if (part.frozen) continue;
                    part.target = part.size - (over - given) * part.weight / weights;
                    if (part.target < part.floor) {
                        part.target = part.floor;
                        part.frozen = violated = true;
                    }
                }
                if (!violated) break;
            }
            float cut = 0;
            for (size_t i = 0; i < ci.size(); ++i) {
                moveBox(c, *ci[i].b, ci[i].m0, ci[i].m1, 0, -cut);
                if (parts[i].target >= parts[i].size) continue;
                setHeight(c, *ci[i].b, parts[i].target);
                cut += parts[i].size - parts[i].target;
            }
            total -= cut;
        }
        if (s.rtl)
            for (auto& e : ci) mirrorItem(c, *e.b, e.m0, e.m1, ix, W);
        return std::max(0.f, total);
    }

    // ---- row direction
    float gap = s.gapCol, gapCross = s.gapRow;
    struct FI {
        Box* b = nullptr;
        const Style* st = nullptr;
        float base = 0, hyp = 0, mn = 0, mx = 0, main = 0, hm = 0, grow = 0, shrink = 1, outerH = 0;
        bool frozen = false, mlA = false, mrA = false;
        Mark m0, m1;
    };
    std::vector<FI> fi(n);
    for (size_t i = 0; i < n; ++i) {
        Box* it = items[i];
        FI& f = fi[i];
        f.b = it;
        f.st = fst(it);
        it->oof = true;
        it->forcedH = -1;
        intrinsic(c, *it);
        edges(*it, W);
        f.hm = it->m[1] + it->m[3];
        float hpb = hpbOf(*it);
        float cMin = std::max(0.f, it->minW - f.hm), cMax = std::max(cMin, it->maxW - f.hm);
        const Style* st = f.st;
        f.grow = st ? st->flexGrow : 0;
        f.shrink = st ? st->flexShrink : 1;
        bool defBasis = st && st->flexBasis.definite(), defW = st && st->width.definite() && !it->replaced;
        // an item with an aspect ratio whose height is that of a stretched single line in a container of definite
        // height: its width through the ratio (Flexbox 9.2 B; CSS Sizing 4, 5.1)
        float stretchedW = -1;
        if (st && !it->replaced && st->aspectRatio > 0 && st->height.u == Len::Auto && alignOf(it) == 0 && !s.flexWrap && lower >= 0 &&
            lower == upper && st->margin[0].u != Len::Auto && st->margin[2].u != Len::Auto) {
            float vpb = vpbOf(*it), h = std::max(0.f, lower - it->m[0] - it->m[2]) - (st->borderBox ? 0 : vpb);
            stretchedW = std::max(0.f, st->borderBox ? h * st->aspectRatio : h * st->aspectRatio + hpb);
        }
        if (defBasis) f.base = st->flexBasis.resolve(W) + (st->borderBox ? 0 : hpb);
        else if (defW) f.base = st->width.resolve(W) + (st->borderBox ? 0 : hpb);
        else if (stretchedW >= 0) f.base = stretchedW;
        else f.base = cMax;
        f.base = std::max(f.base, hpb);
        f.mx = (st && st->maxWidth.definite()) ? st->maxWidth.resolve(W) + (st->borderBox ? 0 : hpb) : 1e9f;
        if (st && st->minWidth.definite()) {
            f.mn = st->minWidth.resolve(W) + (st->borderBox ? 0 : hpb);
            f.mx = std::max(f.mx, f.mn);
        } else if (st && st->scrollContainer()) {
            f.mn = hpb;
        } else {
            // The automatic minimum (Flexbox 4.5): the width the content needs at least, capped by the item's own
            // width when it has one and by its max-width. A flex-basis does not lower it.
            f.mn = std::max(hpb, it->contentMinW - f.hm);
            if (defW) f.mn = std::min(f.mn, st->width.resolve(W) + (st->borderBox ? 0 : hpb));
            f.mn = std::min(f.mn, f.mx);
        }
        f.hyp = std::clamp(f.base, f.mn, f.mx);
        f.mlA = st && st->margin[3].u == Len::Auto;
        f.mrA = st && st->margin[1].u == Len::Auto;
        f.main = f.hyp;
    }
    std::vector<std::pair<size_t, size_t>> lines;
    if (!s.flexWrap) {
        lines.push_back({0, n});
    } else {
        size_t st0 = 0;
        float sum = 0;
        for (size_t i = 0; i < n; ++i) {
            float o = fi[i].hyp + fi[i].hm;
            if (i > st0 && sum + gap + o > W + 0.5f) {
                lines.push_back({st0, i});
                st0 = i;
                sum = o;
            } else {
                sum += (i > st0 ? gap : 0) + o;
            }
        }
        lines.push_back({st0, n});
    }
    bool single = lines.size() == 1;
    float y = iy;
    for (auto [a, e] : lines) {
        float gaps = gap * (float)(e - a - 1);
        float sumHyp = gaps;
        for (size_t i = a; i < e; ++i) sumHyp += fi[i].hyp + fi[i].hm;
        bool growing = sumHyp < W;
        for (size_t i = a; i < e; ++i) {
            FI& f = fi[i];
            f.main = f.hyp;
            f.frozen = (growing ? f.grow : f.shrink) <= 0 || (growing ? f.base > f.hyp : f.base < f.hyp);
        }
        for (int iter = 0; iter < 12; ++iter) {
            float used = gaps, sumF = 0, sumG = 0;
            for (size_t i = a; i < e; ++i) {
                FI& f = fi[i];
                used += (f.frozen ? f.main : f.base) + f.hm;
                if (!f.frozen) {
                    sumF += growing ? f.grow : f.shrink * f.base;
                    sumG += f.grow;
                }
            }
            if (sumF <= 0) break;
            float freeS = W - used;
            if (growing && sumG < 1) freeS *= sumG;
            if ((growing && freeS <= 0) || (!growing && freeS >= 0)) {
                for (size_t i = a; i < e; ++i)
                    if (!fi[i].frozen) fi[i].main = std::clamp(fi[i].base, fi[i].mn, fi[i].mx);
                break;
            }
            bool violated = false;
            for (size_t i = a; i < e; ++i) {
                FI& f = fi[i];
                if (f.frozen) continue;
                float t = f.base + freeS * (growing ? f.grow : f.shrink * f.base) / sumF;
                float cl = std::clamp(t, f.mn, f.mx);
                f.main = cl;
                if (std::fabs(cl - t) > 0.01f) {
                    f.frozen = true;
                    violated = true;
                }
            }
            if (!violated) break;
        }
        float usedMain = gaps;
        int autos = 0;
        for (size_t i = a; i < e; ++i) {
            usedMain += fi[i].main + fi[i].hm;
            autos += (fi[i].mlA ? 1 : 0) + (fi[i].mrA ? 1 : 0);
        }
        float freeM = W - usedMain, lead = 0, between = 0, perAuto = 0;
        size_t cnt = e - a;
        if (freeM > 0.01f) {
            if (autos) perAuto = freeM / autos;
            else
                switch (s.justify) {
                    case 0: lead = rev ? freeM : 0; break;
                    case 1: lead = freeM / 2; break;
                    case 2: lead = rev ? 0 : freeM; break;
                    case 3: between = cnt > 1 ? freeM / (cnt - 1) : 0; break;
                    case 4: between = freeM / cnt; lead = between / 2; break;
                    case 5: between = freeM / (cnt + 1); lead = between; break;
                }
        }

        float lineH = 0;
        std::vector<float> forcedH(cnt, -1.f);
        auto pass = [&] {
            float x = ix + lead;
            lineH = 0;
            for (size_t i = a; i < e; ++i) {
                FI& f = fi[i];
                Box* it = f.b;
                if (f.mlA) x += perAuto;
                edges(*it, W);
                it->forcedW = std::max(0.f, f.main);
                it->forcedH = forcedH[i - a];
                if (it->forcedH < 0 && f.st && f.st->height.u == Len::Px && !it->replaced)
                    it->forcedH = f.st->height.v + (f.st->borderBox ? 0 : vpbOf(*it));
                f.m0 = mark(c);
                layoutBox(c, *it, x, y + it->m[0], W);
                f.m1 = mark(c);
                f.outerH = it->m[0] + it->h + it->m[2];
                lineH = std::max(lineH, f.outerH);
                x += f.hm + it->w + gap + between;
                if (f.mrA) x += perAuto;
            }
            if (single && lower > lineH) lineH = lower;
        };
        pass();
        // A stretched item whose contents depend on its height (a column container that distributes space, or one
        // with positioned boxes or percentage heights inside) needs a second pass with its final height.
        bool redo = false;
        for (size_t i = a; i < e; ++i) {
            FI& f = fi[i];
            Box* it = f.b;
            if (lineH - f.outerH <= 0.5f || alignOf(it) != 0 || (f.st && f.st->height.definite())) continue;
            if ((it->kind == BK::Flex && it->st && it->st->flexDir >= 2 && (it->st->justify != 0 || hasGrowKid(*it))) || dependsOnHeight(*it)) {
                forcedH[i - a] = lineH - it->m[0] - it->m[2];
                redo = true;
            }
        }
        if (redo) {
            float keep = lineH;
            rollback(c, fi[a].m0);
            pass();
            lineH = std::max(lineH, keep);
        }
        for (size_t i = a; i < e; ++i) {
            FI& f = fi[i];
            Box* it = f.b;
            float extra = lineH - f.outerH;
            if (b.firstBaseline < 0 && it->firstBaseline >= 0) b.firstBaseline = it->firstBaseline;
            if (extra <= 0.01f) continue;
            const Style* st = f.st;
            bool mtA = st && st->margin[0].u == Len::Auto, mbA = st && st->margin[2].u == Len::Auto;
            uint8_t al = alignOf(it);
            if (mtA || mbA) {
                moveBox(c, *it, f.m0, f.m1, 0, mtA && mbA ? extra / 2 : mtA ? extra : 0);
            } else if (al == 0 && !(st && st->height.definite()) && !it->replaced) {
                setHeight(c, *it, lineH - it->m[0] - it->m[2]);
            } else {
                moveBox(c, *it, f.m0, f.m1, 0, al == 2 ? extra / 2 : al == 3 ? extra : 0);
            }
        }
        y += lineH + gapCross;
    }
    if (s.rtl)
        for (auto& f : fi) mirrorItem(c, *f.b, f.m0, f.m1, ix, W);
    return std::max(0.f, y - gapCross - iy);
}

// A grid container's content (CSS Grid 1, section 11): its columns are sized from the items' widths, the items are
// laid out in their columns, the rows are sized from their heights, and the items are moved into their rows and
// aligned in their areas. H is the content height when it is definite, else -1; minH and maxH bound it.
// The items of a subgrid in rows put in its parent's rows (CSS Grid 2, 9): each in the rows it is in there, less its
// extra margins, and aligned there as in its own grid (a subgrid inside it is stretched); r0 is the subgrid's first
// row, rowY and rows the parent's
void subgridRows(Ctx& c, Box& s, int r0, const std::vector<float>& rowY, const std::vector<float>& rows) {
    for (size_t i = 0; i < s.subItems.size(); ++i) {
        Box::SubItem& r = s.subItems[i];
        Box& it = *r.b;
        int a = r0 + r.line[0], e = r0 + r.line[1];
        float top = rowY[a] + r.pre, areaH = std::max(0.f, rowY[e - 1] + rows[e - 1] - r.post - top);
        float dy = top + it.m[0] - (s.y + r.relY), extra = areaH - r.outer;
        if (!r.grid) {
            setHeight(c, it, std::max(0.f, areaH - it.m[0] - it.m[2]));
        } else {
            const Style* st = it.kind == BK::Anon ? nullptr : it.st;
            uint8_t as = st && st->alignSelf != 255 ? st->alignSelf : r.grid->alignItems;
            bool mt = st && st->margin[0].u == Len::Auto, mb = st && st->margin[2].u == Len::Auto;
            if (!mt && !mb && as == 0 && !(st && st->height.definite()) && !it.replaced)
                setHeight(c, it, std::max(r.outer, areaH) - it.m[0] - it.m[2]);
            else if (extra > 0.01f)
                dy += mt || mb ? (mt && mb ? extra / 2 : mt ? extra : 0) : as == 2 ? extra / 2 : as == 3 ? extra : 0;
        }
        moveBox(c, it, r.m0, r.m1, 0, dy);
        r.relY += dy;
        for (size_t q = i + 1; q < s.subItems.size(); ++q)  // (the items of a subgrid inside it moved with it)
            if (s.subItems[q].m0.d >= r.m0.d && s.subItems[q].m1.d <= r.m1.d) s.subItems[q].relY += dy;
    }
}

float layoutGrid(Ctx& c, Box& b, float ix, float iy, float W, float H, float minH, float maxH) {
    const Style& s = *b.st;
    for (auto& k : b.kids)
        if (k->kind == BK::Marker && k->target) {
            k->target->staticX = ix;
            k->target->staticY = iy;
            k->target->staticRight = ix + W, k->target->staticRtl = s.rtl;
        }
    if (b.node) b.node->subgridSpan[0] = (uint16_t)b.subSpan[0], b.node->subgridSpan[1] = (uint16_t)b.subSpan[1];
    GridPlan plan = placeGrid(b, W, H);
    size_t n = plan.items.size();
    auto styleOf = [](const Box* it) -> const Style* { return it->kind == BK::Anon ? nullptr : it->st; };
    float gapC = gridGap(b, 1), gapR = gridGap(b, 0);

    // columns, from the items' min-content and max-content widths; a subgrid's are its parent's
    std::vector<float> cols, colX;
    if (b.subSpan[1] && (int)b.subCols.size() == b.subSpan[1]) {
        for (auto& [x0, x1] : b.subCols) {
            colX.push_back(x0);
            cols.push_back(x1 - x0);
        }
        colX.push_back(b.subCols.back().second);
    } else {
        GridPlan sizing;
        std::vector<float> clo, chi;
        columnItems(c, plan, W, sizing, clo, chi);
        cols = sizeTracks(plan.tracks[1], sizing, 1, clo, chi, W, gapC, s.justifyNormal, 0);
        colX = trackLines(cols, ix, gapC, W, s.justifyNormal ? 0 : s.justify);
    }
    // (in a subgrid, its items at its edges are inside its margin, border and padding, and the others half the
    // difference of its gap and its parent's further in: CSS Grid 2, 9)
    float halfC = b.subSpan[1] ? (gapC - b.subParentGap[1]) / 2 : 0;

    // each item in its columns, at the top for now
    struct Placed {
        Mark m0, m1;
        float areaX, areaW;
    };
    std::vector<Placed> placed(n);
    std::vector<float> outer(n);
    for (size_t i = 0; i < n; ++i) {
        Box* it = plan.items[i].b;
        const Style* st = styleOf(it);
        int c0 = plan.items[i].line[1][0], c1 = plan.items[i].line[1][1];
        float x0 = colX[c0], x1 = colX[c1 - 1] + cols[c1 - 1];
        if (b.subSpan[1]) {
            x0 = c0 == 0 ? ix : x0 + halfC;
            x1 = c1 == b.subSpan[1] ? ix + W : x1 - halfC;
        }
        float areaW = std::max(0.f, x1 - x0);
        uint8_t js = st && st->justifySelf != 255 ? st->justifySelf : s.justifyItems;
        bool autoMargin = st && (st->margin[1].u == Len::Auto || st->margin[3].u == Len::Auto);
        it->oof = true;
        it->forcedW = it->forcedH = -1;
        edges(*it, areaW);
        float hm = it->m[1] + it->m[3], hpb = hpbOf(*it);
        if (it->subSpan[1]) {  // a subgrid fills its columns, whatever its width (CSS Grid 2, 9), and takes their places
            it->forcedW = std::max(0.f, areaW - hm);
            it->subCols.clear();
            for (int k = c0; k < c1; ++k) it->subCols.push_back({colX[k], colX[k] + cols[k]});
        } else if (!(st && st->width.definite()) && !it->replaced) {
            if (js == 0 && !autoMargin) it->forcedW = std::max(0.f, areaW - hm);  // stretched (Box Alignment 3, 6.1)
            else it->forcedW = std::max(0.f, std::min(std::max(it->minW, areaW), it->maxW) - hm);
            if (st && st->maxWidth.definite()) it->forcedW = std::min(it->forcedW, st->maxWidth.resolve(areaW) + (st->borderBox ? 0 : hpb));
            if (st && st->minWidth.definite()) it->forcedW = std::max(it->forcedW, st->minWidth.resolve(areaW) + (st->borderBox ? 0 : hpb));
        }
        if (!it->subSpan[0] && st && st->height.u == Len::Px && !it->replaced) it->forcedH = st->height.v + (st->borderBox ? 0 : vpbOf(*it));
        placed[i].m0 = mark(c);
        layoutBox(c, *it, x0, iy + it->m[0], areaW);
        placed[i].m1 = mark(c);
        placed[i].areaX = x0;
        placed[i].areaW = areaW;
        float freeX = areaW - (hm + it->w), dx = 0;
        if (freeX > 0.01f) {
            bool ml = st && st->margin[3].u == Len::Auto, mr = st && st->margin[1].u == Len::Auto;
            if (ml && mr) dx = freeX / 2;
            else if (ml) dx = freeX;
            else if (!mr && js == 2) dx = freeX / 2;
            else if (!mr && js == 3) dx = freeX;
        }
        moveBox(c, *it, placed[i].m0, placed[i].m1, dx, 0);
        outer[i] = it->m[0] + it->h + it->m[2];
    }

    // rows, from the items' heights (a subgrid in rows counting as empty, its items instead: CSS Grid 2, 9); a
    // definite min-height is the room auto rows stretch into (11.8)
    GridPlan rowPlan = plan;
    std::vector<float> want = outer;
    for (size_t i = 0; i < n; ++i) {
        Box* it = plan.items[i].b;
        if (!it->subSpan[0]) continue;
        want[i] = 0;
        int r0 = plan.items[i].line[0][0];
        for (auto& r : it->subItems)
            if (r.grid) {
                rowPlan.items.push_back({r.b, {{r0 + r.line[0], r0 + r.line[1]}, {0, 1}}});
                want.push_back(r.outer + r.pre + r.post);
            }
    }
    bool spreadRows = s.alignContentNormal || b.subSpan[0];
    float rowAvail = H;
    std::vector<float> rows = sizeTracks(plan.tracks[0], rowPlan, 0, want, want, rowAvail, gapR, spreadRows, 0);
    auto total = [&](const std::vector<float>& v) {
        float t = gapR * (float)(v.empty() ? 0 : v.size() - 1);
        for (float x : v) t += x;
        return t;
    };
    if (H < 0 && minH > total(rows) + 0.5f) rowAvail = minH;
    else if (H < 0 && maxH >= 0 && total(rows) > maxH + 0.5f) rowAvail = maxH;
    if (rowAvail != H) rows = sizeTracks(plan.tracks[0], rowPlan, 0, want, want, rowAvail, gapR, spreadRows, 0);
    std::vector<float> rowY = trackLines(rows, iy, gapR, rowAvail, spreadRows ? 0 : s.alignContent);

    // each item into its rows, aligned in its area
    for (size_t i = 0; i < n; ++i) {
        Box* it = plan.items[i].b;
        const Style* st = styleOf(it);
        int r0 = plan.items[i].line[0][0], r1 = plan.items[i].line[0][1];
        float y0 = rowY[r0], areaH = std::max(0.f, rowY[r1 - 1] + rows[r1 - 1] - y0);
        moveBox(c, *it, placed[i].m0, placed[i].m1, 0, y0 - iy);
        if (it->subSpan[0]) {  // a subgrid fills its rows, whatever its height, and its items go in them
            setHeight(c, *it, std::max(0.f, areaH - it->m[0] - it->m[2]));
            subgridRows(c, *it, r0, rowY, rows);
        } else {
            float extra = areaH - outer[i];
            uint8_t as = st && st->alignSelf != 255 ? st->alignSelf : s.alignItems;
            bool mt = st && st->margin[0].u == Len::Auto, mb = st && st->margin[2].u == Len::Auto;
            if (extra > 0.01f) {
                if (mt || mb) moveBox(c, *it, placed[i].m0, placed[i].m1, 0, mt && mb ? extra / 2 : mt ? extra : 0);
                else if (as == 0 && !(st && st->height.definite()) && !it->replaced) setHeight(c, *it, areaH - it->m[0] - it->m[2]);
                else if (as == 2 || as == 3) moveBox(c, *it, placed[i].m0, placed[i].m1, 0, as == 2 ? extra / 2 : extra);
            }
        }
        if (r0 == 0 && b.firstBaseline < 0 && it->firstBaseline >= 0) b.firstBaseline = it->firstBaseline;
    }

    if (s.rtl)
        for (size_t i = 0; i < n; ++i) mirrorItem(c, *plan.items[i].b, placed[i].m0, placed[i].m1, ix, W);
    if (b.node) {
        auto used = std::make_shared<GridUsed>();
        used->size[0] = rows;
        used->size[1] = cols;
        used->names[0] = plan.names[0];
        used->names[1] = plan.names[1];
        b.node->gridUsed = std::move(used);
    }
    // a subgrid in rows: what it laid out, for its parent to size its rows by and put in them (the items of a
    // subgrid inside it in rows too with them, in its rows)
    b.subItems.clear();
    if (int span = b.subSpan[0]) {
        float half = (gapR - b.subParentGap[0]) / 2;
        for (size_t i = 0; i < n; ++i) {
            Box* it = plan.items[i].b;
            int l0 = plan.items[i].line[0][0], l1 = plan.items[i].line[0][1];
            float pre = l0 == 0 ? mbpStart(b, 0) : half, post = l1 == span ? mbpEnd(b, 0) : half;
            b.subItems.push_back({it, placed[i].m0, placed[i].m1, {l0, l1}, pre, post, outer[i], it->y - b.y, it->subSpan[0] ? nullptr : &s});
            if (!it->subSpan[0]) continue;
            for (Box::SubItem r : it->subItems) {
                if (r.line[0] == 0) r.pre += pre;
                if (r.line[1] == it->subSpan[0]) r.post += post;
                r.line[0] += l0;
                r.line[1] += l0;
                r.relY += it->y - b.y;
                b.subItems.push_back(r);
            }
        }
    }
    return std::max(0.f, rowY.back() - iy);
}

void layoutAbs(Ctx& c, Box& cbBox, Box& A) {
    const Style* s = A.st;
    float px, py, pw, ph;
    // A fixed box is held by the viewport, wherever the page is scrolled to (CSS Positioned Layout 3, section 2.1).
    float viewportY = A.fixed ? c.in.scrollY : 0;
    if (A.fixed || &cbBox == c.root) {
        px = 0;
        py = viewportY;
        pw = c.in.vw;
        ph = c.in.vh;
    } else {
        px = cbBox.x + cbBox.b[3];
        py = cbBox.y + cbBox.b[0];
        pw = cbBox.w - cbBox.b[1] - cbBox.b[3];
        ph = cbBox.h - cbBox.b[0] - cbBox.b[2];
    }
    edges(A, pw);
    bool L = s->inset[3].definite(), R = s->inset[1].definite(), T = s->inset[0].definite(), Bm = s->inset[2].definite();
    float l = s->inset[3].resolve(pw), r = s->inset[1].resolve(pw), t = s->inset[0].resolve(ph), bo = s->inset[2].resolve(ph);
    A.forcedW = A.forcedH = -1;
    A.oof = true;
    float hm = A.m[1] + A.m[3], hpb = hpbOf(A);
    if (!s->width.definite() || A.replaced) {
        if (L && R && !A.replaced && !s->widthKw) {  // stretched between its insets (CSS 2 10.3.7)
            A.forcedW = std::max(0.f, pw - l - r - hm);
        } else {  // shrink-to-fit, or the intrinsic width its keyword names
            intrinsic(c, A);
            edges(A, pw);
            hm = A.m[1] + A.m[3];
            float avail = std::max(0.f, pw - (L ? l : 0) - (R ? r : 0));
            float fit = s->widthKw == 1 ? A.minW : s->widthKw == 2 ? A.maxW : std::min(std::max(A.minW, avail), A.maxW);
            A.forcedW = std::max(0.f, fit - hm);
        }
        if (s->maxWidth.definite()) A.forcedW = std::min(A.forcedW, s->maxWidth.resolve(pw) + (s->borderBox ? 0 : hpb));
        if (s->minWidth.definite()) A.forcedW = std::max(A.forcedW, s->minWidth.resolve(pw) + (s->borderBox ? 0 : hpb));
    }
    if (!s->height.definite() && T && Bm && !A.replaced && !s->heightKw) A.forcedH = std::max(0.f, ph - t - bo - A.m[0] - A.m[2]);
    else if (s->height.u == Len::Pct && !A.replaced) A.forcedH = std::max(0.f, s->height.resolve(ph) + (s->borderBox ? 0 : vpbOf(A)));
    float bw = A.forcedW >= 0 ? A.forcedW : s->width.resolve(pw) + (s->borderBox ? 0 : hpb);
    float cx = L ? px + l : R ? px + pw - r - bw - hm : A.staticRtl ? A.staticRight - bw - hm : A.staticX;
    if (L && R && s->margin[3].u == Len::Auto && s->margin[1].u == Len::Auto) cx = px + l + std::max(0.f, (pw - l - r - bw) / 2);
    float topY = T ? py + t + A.m[0] : (Bm ? 0 : viewportY + A.staticY + A.m[0]);
    Mark a0 = mark(c);
    layoutBox(c, A, cx, topY, pw);
    if (!T && Bm) moveBox(c, A, a0, mark(c), 0, (py + ph - bo - A.m[2] - A.h) - A.y);
    else if (T && Bm && (s->height.definite() || s->heightKw) && s->margin[0].u == Len::Auto && s->margin[2].u == Len::Auto)
        moveBox(c, A, a0, mark(c), 0, std::max(0.f, (ph - t - bo - A.h) / 2));
    if (!s->hidden && A.x + A.w > 0 && A.x < c.in.vw && A.w > 0 && A.h > 0 && !A.fixed) c.maxBottom = std::max(c.maxBottom, A.y + A.h);
}

// The transform of a box that has just been laid out (CSS Transforms 1). A translation moves everything the box
// painted, as relative positioning does, so element boxes and hit testing follow it. Any other transform is left to
// the painter through the PushTransform item; element boxes then keep their untransformed place.
void applyTransform(Ctx& c, Box& b, size_t pushIdx, const Mark& m0) {
    const Style& s = *b.st;
    // translate, rotate, scale, then transform, about the transform origin (CSS Transforms 2, 6)
    Matrix4 m = element_matrix(s, s.transform.get(), b.w, b.h);
    bool translation = m.is2d() && m.m[0] == 1 && m.m[1] == 0 && m.m[4] == 0 && m.m[5] == 1;
    if (translation) {
        shift(c, m0, mark(c), (float)m.m[12], (float)m.m[13]);
    } else {
        float x = b.node && b.node->hasBox ? b.node->bx : b.x, y = b.node && b.node->hasBox ? b.node->by : b.y;
        DItem& d = c.out.items[pushIdx];
        d.x = x + s.transformOrigin[0].resolve(b.w);
        d.y = y + s.transformOrigin[1].resolve(b.h);
        d.matrix = std::make_shared<Matrix4>(m);
        d.node = b.node;
        d.backfaceHidden = s.backfaceHidden;
    }
    DItem pop;
    pop.k = DItem::K::PopTransform;
    push(c, std::move(pop));
}

// perspective (CSS Transforms 2, 7): the transforms of the element's children are seen from that far in front of the
// perspective origin, which goes before each of them (6, the accumulated 3D transformation matrix). Children that are
// not transformed lie in the plane z = 0, where the perspective changes nothing; the matrix of a transform painting
// works out (an animation's) takes it along.
void applyPerspective(Ctx& c, Box& b, const Mark& m0) {
    const Style& s = *b.st;
    float x = b.node->hasBox ? b.node->bx : b.x, y = b.node->hasBox ? b.node->by : b.y;
    float px = x + s.perspectiveOrigin[0].resolve(b.w), py = y + s.perspectiveOrigin[1].resolve(b.h);
    for (size_t i = m0.d; i < c.out.items.size(); ++i) {
        DItem& d = c.out.items[i];
        if (!d.node || d.node->parent != b.node) continue;
        if (d.k == DItem::K::PushTransform && d.matrix) {  // (about the child's transform origin d.x d.y)
            d.matrix = std::make_shared<Matrix4>(perspective_matrix(s.perspective, px - d.x, py - d.y) * *d.matrix);
        } else if (d.k == DItem::K::PushAnim && d.anim && d.anim->transform) {  // (about the child's border box corner)
            auto paint = std::make_shared<AnimPaint>(*d.anim);
            paint->perspective = std::make_shared<Matrix4>(perspective_matrix(s.perspective, px - d.x, py - d.y));
            d.anim = std::move(paint);
        }
    }
}

// The border box width of a float (its edges worked out) in a containing block contentW wide: its own, or one that
// shrinks to fit (CSS 2 10.3.5)
float floatWidth(Ctx& c, Box& k, float contentW) {
    const Style* ks = k.node->style.get();
    float hm = k.m[1] + k.m[3], hpb = hpbOf(k);
    float bw;
    if (ks->width.definite() && !k.replaced) bw = ks->width.resolve(contentW) + (ks->borderBox ? 0 : hpb);
    else {
        intrinsic(c, k);
        bw = std::min(std::max(k.minW, contentW), k.maxW) - hm;
        if (ks->maxWidth.definite()) bw = std::min(bw, ks->maxWidth.resolve(contentW) + (ks->borderBox ? 0 : hpb));
        if (ks->minWidth.definite()) bw = std::max(bw, ks->minWidth.resolve(contentW) + (ks->borderBox ? 0 : hpb));
    }
    return std::max(bw, hpb);
}
// A float (CSS 2 9.5.1): it goes as high as it may and as far to its side as the floats already placed let it, and
// joins them.
void placeFloat(Ctx& c, Box& k, float ix, float contentW, float top) {
    const Style* ks = k.node->style.get();
    float bw = floatWidth(c, k, contentW);  // the border box width
    float outer = bw + k.m[1] + k.m[3];
    if (c.floats) {  // a float is not higher than an earlier one (9.5.1 rule 5)
        for (const auto& f : *c.floats) top = std::max(top, f.y0);
    }
    if (ks->clear) top = std::max(top, clearBelow(c, ks->clear));
    float x = ix;
    for (int guard = 0; guard < 200; ++guard) {
        auto [L, R] = floatBand(c, top, 1, ix, ix + contentW);
        if (R - L >= outer || (L == ix && R == ix + contentW)) {
            x = ks->floatSide == 1 ? L : R - outer;
            break;
        }
        float next = nextFloatBottom(c, top, ix, ix + contentW);
        if (!std::isfinite(next)) {
            x = ks->floatSide == 1 ? L : R - outer;
            break;
        }
        top = next;
    }
    k.forcedW = bw;
    layoutBox(c, k, x, top + k.m[0], outer);
    k.forcedW = -1;
    if (c.floats) c.floats->push_back({ks->floatSide, x, x + outer, top, k.y + k.h + k.m[2]});
}

// Multi-column layout (CSS Multicol 1). The content of a multi-column container is laid out as one column, a strip
// as wide as a column; this then breaks the strip into columns (CSS Fragmentation 3): each takes as much of it as
// fits in the column height, ending before a line box or a picture that would be cut (unless one alone is taller
// than a column). The height is the least that fits the content in the columns there are (column-fill: balance)
// or the container's own (auto). Column k shows its part of the strip moved beside the first: the first column is
// the strip itself, clipped, and each other one a copy of it, clipped and moved, so that boxes that go on from one
// column to the next are sliced between them. Element boxes, links and controls go where their top went. In
// right-to-left content the columns run from the right (4.1): the first is the strip moved to the right edge.
// Returns the height of the columns.
float fragmentColumns(Ctx& c, Box& b, const Mark& from, size_t clipIdx, float ix, float iy, float colW, float gap, int count, float stripH, float definiteH) {
    const Style& s = *b.st;
    std::vector<std::pair<float, float>> mono;  // what must not be cut: line boxes and pictures, top and bottom
    for (size_t i = from.d; i < c.out.items.size(); ++i) {
        const DItem& d = c.out.items[i];
        if (d.k == DItem::K::Text) {
            float t = d.lineHeight > 0 ? d.y + d.lineTop : d.y, h = d.lineHeight > 0 ? d.lineHeight : d.h;
            mono.push_back({t, t + h});
        } else if (d.k == DItem::K::Image || d.k == DItem::K::Svg || d.k == DItem::K::Widget || d.k == DItem::K::Frame)
            mono.push_back({d.y, d.y + d.h});
    }
    std::sort(mono.begin(), mono.end());
    mono.erase(std::unique(mono.begin(), mono.end()), mono.end());
    const float top = iy, bottom = iy + stripH;
    std::vector<float> at;  // where each column starts in the strip, and where the last one ends
    auto breakAt = [&](float h) {
        at.assign(1, top);
        for (float pos = top; at.size() < 1000;) {
            float cut = pos + std::max(h, 1.f);
            if (cut >= bottom - 0.5f) break;
            bool forced = false;  // a line or a picture taller than the column: it goes in whole
            for (int guard = 0; guard < 64; ++guard) {
                bool moved = false;
                for (auto& [r0, r1] : mono) {
                    if (r0 >= cut - 0.01f) break;
                    if (r1 <= cut + 0.01f) continue;
                    cut = !forced && r0 > pos + 0.01f ? r0 : r1;
                    forced = forced || cut == r1;
                    moved = true;
                }
                if (!moved) break;
            }
            at.push_back(cut);
            pos = cut;
        }
        at.push_back(bottom);
        return (int)at.size() - 1;
    };
    float h = stripH;
    if (definiteH >= 0 && s.columnFillAuto) h = definiteH;
    else {  // the least height that fits the content in `count` columns, found by halving
        float lo = stripH / count, hi = stripH;
        for (int i = 0; i < 24 && hi - lo > 0.25f; ++i) {
            float mid = (lo + hi) / 2;
            if (breakAt(mid) <= count) hi = mid;
            else lo = mid;
        }
        h = definiteH >= 0 ? std::min(hi, definiteH) : hi;
    }
    int cols = breakAt(h);
    float colH = 0;
    for (int k = 0; k < cols; ++k) colH = std::max(colH, at[k + 1] - at[k]);
    if (definiteH >= 0) colH = definiteH;
    const float step = colW + gap, outside = 1e6f;
    const bool rtl = s.rtl;
    auto colX = [&](int k) { return rtl ? (count - 1 - k) * step : k * step; };  // (column k from where the strip is)
    auto clipFor = [&](int k, DItem& d) {  // column k's box, open to the outside on the first and the last column's far sides
        float l = ix + colX(k) - gap / 2, r = ix + colX(k) + colW + gap / 2;
        if (k == 0) (rtl ? r : l) = rtl ? ix + outside : ix - outside;
        if (k == cols - 1) (rtl ? l : r) = rtl ? ix - outside : ix + outside;
        d.x = l, d.w = r - l;
        d.y = k == 0 ? iy - outside : iy;
        d.h = (k == cols - 1 ? iy + outside : iy + at[k + 1] - at[k]) - d.y;
    };
    clipFor(0, c.out.items[clipIdx]);
    std::vector<DItem> strip(c.out.items.begin() + (ptrdiff_t)from.d, c.out.items.end());
    shift(c, from, mark(c), colX(0), 0);  // (the first column where it goes: moved only from the right)
    DItem pop;
    pop.k = DItem::K::PopClip;
    push(c, DItem(pop));
    for (int k = 1; k < cols; ++k) {
        DItem clip, move, back;
        clip.k = DItem::K::PushClip;
        clipFor(k, clip);
        push(c, std::move(clip));
        move.k = DItem::K::PushTransform;
        move.bw[0] = move.bw[3] = 1;
        move.w = colX(k);
        move.h = iy - at[k];
        push(c, std::move(move));
        for (const DItem& d : strip) c.out.items.push_back(d);
        back.k = DItem::K::PopTransform;
        push(c, std::move(back));
        push(c, DItem(pop));
    }
    // what the content's elements, links and controls are found by: in the column their top went to
    auto columnOf = [&](float y) {
        int k = 0;
        while (k + 1 < cols && y >= at[k + 1] - 0.01f) ++k;
        return k;
    };
    for (size_t i = from.l; i < c.out.links.size(); ++i)
        if (int k = columnOf(c.out.links[i].y)) c.out.links[i].x += colX(k) - colX(0), c.out.links[i].y += iy - at[k];
    for (size_t i = from.w; i < c.out.widgets.size(); ++i)
        if (int k = columnOf(c.out.widgets[i].y)) c.out.widgets[i].x += colX(k) - colX(0), c.out.widgets[i].y += iy - at[k];
    for (size_t i = from.b; i < c.boxed.size(); ++i)
        if (int k = columnOf(c.boxed[i]->by)) c.boxed[i]->bx += colX(k) - colX(0), c.boxed[i]->by += iy - at[k];
    // column-rule (4.1): in the middle of each gap between two columns with content
    if (s.columnRuleStyle && s.columnRuleWidth > 0 && !s.hidden)
        for (int k = 0; k + 1 < cols; ++k) {
            DItem rule;
            rule.k = DItem::K::Rect;
            rule.x = ix + std::max(colX(k), colX(k + 1)) - gap / 2 - s.columnRuleWidth / 2;
            rule.y = iy;
            rule.w = s.columnRuleWidth;
            rule.h = colH;
            rule.c = faded(s.columnRuleColor.a < 0 ? s.color : s.columnRuleColor, s);
            push(c, std::move(rule));
        }
    return colH;
}

// The SVG element of a kind (its name in lower case, as the engine keeps it; null: any) a url() refers to: the first
// element of the document with the id of its fragment, when it is one. A reference into another document is not
// followed.
const Node* svgReference(Ctx& c, const std::string& ref, const char* kind) {
    if (ref.size() < 2 || ref[0] != '#') return nullptr;
    std::string id = ref.substr(1);
    std::vector<Node*> st{c.in.doc->root.get()};
    while (!st.empty()) {
        Node* n = st.back();
        st.pop_back();
        if (n->type == Node::T::Element && n->id == id) return n->ns == 1 && (!kind || n->name == kind) ? n : nullptr;
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
    }
    return nullptr;
}
const Node* filterElement(Ctx& c, const std::string& ref) { return svgReference(c, ref, "filter"); }
// An SVG filter as its <filter> element and the primitive elements in it give it (Filter Effects 1, 9-15): attributes
// as written, with the declarations of the presentation properties in their style attributes over them; and the
// pictures of feImage elements that name one, or the drawings of the elements they refer to
std::shared_ptr<const SvgFilter> svgFilter(Ctx& c, const Node* f) {
    auto out = std::make_shared<SvgFilter>();
    auto attrsOf = [](const Node* n) {  // (named as the DOM spells them: stdDeviation; the engine keeps them in lower case)
        std::unordered_map<std::string, std::string> a;
        for (auto& [k, v] : n->attrs) a[std::string(foreign_attribute_name(1, k))] = v;
        if (const std::string* style = n->attr("style"))
            for (const Decl& d : parse_decls(*style)) a[d.prop] = d.val;
        return a;
    };
    auto fa = attrsOf(f);
    auto get = [&](const char* k) -> const std::string* { auto it = fa.find(k); return it == fa.end() ? nullptr : &it->second; };
    if (auto v = get("filterUnits")) out->regionUser = *v == "userSpaceOnUse";
    if (auto v = get("primitiveUnits")) out->primitivesBox = *v == "objectBoundingBox";
    if (auto v = get("color-interpolation-filters")) out->linear = lower(trim(*v)) != "srgb";
    if (auto v = get("x")) out->x = *v;
    if (auto v = get("y")) out->y = *v;
    if (auto v = get("width")) out->w = *v;
    if (auto v = get("height")) out->h = *v;
    for (auto& k : f->kids) {
        if (k->type != Node::T::Element || k->ns != 1 || k->name.rfind("fe", 0) != 0) continue;
        SvgFilterPrimitive p{std::string(foreign_element_name(1, k->name)), attrsOf(k.get()), {}};
        if (std::string source = fe_image_source(k.get()); !source.empty() && c.in.imgByUrl) {
            auto it = c.in.imgByUrl->find(resolve_url(c.in.doc->baseUrl, source));
            if (it != c.in.imgByUrl->end()) p.img = it->second;
        } else if (const std::string* href = k->name == "feimage" ? svg_href(k.get()) : nullptr) {
            // (an element of the document, drawn as a use element would draw it; not one holding the filter)
            const Node* e = svgReference(c, std::string(trim(*href)), nullptr);
            for (const Node* a = f; e && a; a = a->parent)
                if (a == e) e = nullptr;
            // (an element whose filter draws it again through feImage goes only so deep)
            static thread_local int depth = 0;
            if (e && depth < 4) {
                ++depth;
                SvgImage drawn = svgFilters(c, svg_build_element(e, c.in.doc, c.out.svgShapes, c.in.imgNode));
                p.svg = (int)c.out.svgs.size();  // (after the svgs its filters may have added)
                c.out.svgs.push_back(std::move(drawn));
                --depth;
            }
        }
        for (auto& g : k->kids)
            if (g->type == Node::T::Element && g->ns == 1) p.kids.push_back({std::string(foreign_element_name(1, g->name)), attrsOf(g.get()), {}});
        out->prims.push_back(std::move(p));
    }
    return out;
}

// The functions of an element's filter that are painted, drop-shadow()'s currentcolor made the element's colour and a
// url() the SVG filter it refers to. None when a url() refers to no <filter> element (Filter Effects 1, 5: the whole
// filter chain is then ignored).
std::shared_ptr<const FilterOps> appliedFilter(Ctx& c, const FilterOps& ops, const Style& s) {
    auto list = std::make_shared<FilterOps>();
    for (const FilterOp& op : ops) {
        if (op.kind == FilterOp::Kind::Url) {
            const Node* f = filterElement(c, op.name);
            if (!f) return nullptr;
            list->push_back(op);
            list->back().svg = svgFilter(c, f);
            continue;
        }
        list->push_back(op);
        if (op.kind == FilterOp::Kind::Drop) list->back().c = faded(op.c.a < 0 ? s.color : op.c, s);
    }
    return list->empty() ? nullptr : list;
}

// An svg with the filters of the elements it draws through one resolved, as an element's filter is, and the size of
// each image element without a width or a height (auto, SVG 2, 12.3) from its picture's: both missing, its size; one,
// the other by its ratio
SvgImage svgFilters(Ctx& c, SvgImage img) {
    for (SvgFiltered& f : img.filtered)
        if (f.node->style && f.node->style->filter) f.ops = appliedFilter(c, *f.node->style->filter, *f.node->style);
    for (size_t i = img.first; i < img.first + img.count && i < c.out.svgShapes.size(); ++i) {
        SvgShape& s = c.out.svgShapes[i];
        if (s.img < 0 || !c.in.images || s.img >= (int)c.in.images->size()) continue;
        const ImageRes& pic = (*c.in.images)[s.img];
        float w = s.box[2] - s.box[0], h = s.box[3] - s.box[1];
        if ((w > 0 && h > 0) || pic.w <= 0 || pic.h <= 0) continue;
        if (w <= 0 && h <= 0) w = (float)pic.w, h = (float)pic.h;
        else if (w <= 0) w = h * pic.w / pic.h;
        else h = w * pic.h / pic.w;
        s.box[2] = s.box[0] + w, s.box[3] = s.box[1] + h;
    }
    return img;
}

// The picture a list item's list-style-image names, once it has loaded: its place in the page's pictures, else -1
int listImageOf(Ctx& c, const Style& s) {
    if (s.listImage.empty() || !c.in.imgByUrl || !c.in.images) return -1;
    auto it = c.in.imgByUrl->find(resolve_url(c.in.doc->baseUrl, s.listImage));
    if (it == c.in.imgByUrl->end() || it->second < 0 || it->second >= (int)c.in.images->size() || (*c.in.images)[it->second].w <= 0) return -1;
    return it->second;
}

void layoutTurned(Ctx& c, Box& b, float cx, float top, float cw);

void layoutBox(Ctx& c, Box& b, float cx, float top, float cw, bool center) {
    if (b.st && b.st->writingMode && !c.turned && b.node && b.kind != BK::Anon && b.kind != BK::Marker && &b != c.root) {
        layoutTurned(c, b, cx, top, cw);
        return;
    }
    edges(b, cw);
    const Style* s = b.st;
    b.paintIdx = b.clipIdx = SIZE_MAX;
    b.bgFirst = b.bgEnd = SIZE_MAX;
    b.firstBaseline = b.lastBaseline = -1;
    bool own = s && b.kind != BK::Anon && b.kind != BK::Marker;
    Mark m0 = mark(c);
    int savedLayer = c.layer;
    // An element whose opacity or transform animations and transitions run: painting works them out (anim.h), and
    // its own transform is theirs to apply
    bool animated = own && (s->animOpacity || s->animTransform) && &b != c.root && b.node && b.node->anim;
    // an element with opacity below 1 is painted as a group, as one whose opacity runs is (CSS Color 4, 14.1)
    bool grouped = own && b.node && s->opacityGroup && !animated && &b != c.root;
    // A transformed box is painted like a positioned one with z-index auto (CSS Transforms 1, section 2).
    bool transformed = own && s->transformed() && !(animated && s->animTransform) && &b != c.root;
    if (own && (s->position != 0 || transformed || animated || grouped || s->transformContainer()) && &b != c.root) {
        int L = s->position == 0 || s->zAuto ? 1 : std::clamp(s->zIndex >= 0 ? s->zIndex + 1 : s->zIndex, -30000, 30000);
        c.layer = L < 0 ? L : std::max(c.layer, L);
    }
    if (own && b.node && b.node->type == Node::T::Element && (b.node->overlay || b.node->name == "::backdrop")) {
        int rank = topLayerRank(b.node);  // over all the page's z-indexes
        if (rank >= 0) c.layer = rank;
    }
    bool filtered = own && s->filter, backdrop = own && s->backdropFilter && &b != c.root;
    // a filter or a backdrop filter makes a stacking context (Filter Effects 1, 5 and 2, 3)
    if ((filtered || backdrop) && s->position == 0 && !transformed && !animated && &b != c.root) c.layer = std::max(c.layer, 1);
    size_t backdropIdx = SIZE_MAX;  // (placed on the border box once its height is known)
    if (backdrop)
        if (auto applied = appliedFilter(c, *s->backdropFilter, *s)) {
            DItem d;
            d.k = DItem::K::Backdrop;
            d.filter = std::move(applied);
            d.radii = s->radii;
            backdropIdx = push(c, std::move(d));
        }
    size_t filterIdx = SIZE_MAX;  // (its box, the border box, is set once it is known: an SVG filter's region goes by it)
    if (filtered) {
        DItem d;
        d.k = DItem::K::PushFilter;
        d.filter = appliedFilter(c, *s->filter, *s);
        filterIdx = push(c, std::move(d));
    }
    size_t animIdx = SIZE_MAX;
    if (animated || grouped) {
        auto paint = std::make_shared<AnimPaint>();
        if (animated) paint->anims = s->animations, paint->state = *b.node->anim;
        paint->baseOpacity = s->opacity;
        paint->baseTransform = s->transform;
        paint->translate = s->translate, paint->rotate = s->rotate, paint->scale = s->scale;
        paint->origin[0] = s->transformOrigin[0];
        paint->origin[1] = s->transformOrigin[1];
        paint->originZ = s->transformOriginZ;
        paint->backfaceHidden = s->backfaceHidden;
        paint->opacity = animated ? s->animOpacity : true;
        paint->transform = animated && s->animTransform;
        DItem d;
        d.k = DItem::K::PushAnim;
        d.anim = std::move(paint);
        d.node = b.node;
        animIdx = push(c, std::move(d));
        if (animated) c.out.animations = true;
    }
    size_t transformIdx = SIZE_MAX;
    if (transformed) {
        DItem d;
        d.k = DItem::K::PushTransform;
        d.bw[0] = d.bw[3] = 1;  // the identity, which a translation keeps: it moves the items themselves instead
        transformIdx = push(c, std::move(d));
    }
    float hpb = hpbOf(b), vpb = vpbOf(b);
    bool normal = own && b.kind != BK::Cell && !b.oof;
    // A box that makes a block formatting context of its own (CSS 2 9.4.1) has floats of its own
    std::vector<Ctx::Float> ownFloats;
    std::vector<Ctx::Float>* outerFloats = c.floats;
    bool bfcRoot = &b == c.root || b.forcedW >= 0 ||
                   (own && (b.oof || b.kind == BK::Cell || b.kind == BK::Table || b.kind == BK::Flex || b.kind == BK::Grid || b.replaced || s->floatSide ||
                            s->scrollContainer() || s->flowRoot || s->display == Display::InlineBlock || s->multicol()));
    if (bfcRoot) c.floats = &ownFloats;
    bool autoW = true;
    float contentW;
    if (b.forcedW >= 0) {
        contentW = b.forcedW - hpb;
        autoW = false;
    } else if (b.kind == BK::Cell) {
        contentW = cw - hpb;
    } else if (own && s->width.definite() && !b.replaced) {
        contentW = s->width.resolve(cw);
        if (s->borderBox) contentW -= hpb;
        autoW = false;
    } else if (own && s->widthKw && !b.replaced && b.kind != BK::Cell) {
        intrinsic(c, b);
        edges(b, cw);
        float ownW = hpb + b.m[1] + b.m[3];
        float fit = s->widthKw == 1 ? b.minW : s->widthKw == 2 ? b.maxW : std::min(std::max(b.minW, cw), b.maxW);
        contentW = fit - ownW;
        autoW = false;
    } else {
        contentW = cw - b.m[1] - b.m[3] - hpb;
    }
    if (own && b.kind != BK::Cell && b.forcedW < 0 && !b.replaced) {
        if (s->maxWidth.definite()) {
            float mx = s->maxWidth.resolve(cw);
            if (s->borderBox) mx -= hpb;
            if (contentW > mx) {
                contentW = mx;
                autoW = false;
            }
        }
        if (s->minWidth.definite()) {
            float mn = s->minWidth.resolve(cw);
            if (s->borderBox) mn -= hpb;
            if (contentW < mn) contentW = mn;
        }
        if (b.kind == BK::Table && !s->width.definite()) {
            intrinsic(c, b);
            edges(b, cw);
            float ownW = hpbOf(b) + b.m[1] + b.m[3];
            float want = std::max(b.minW - ownW, std::min(contentW, b.maxW - ownW));
            if (want < contentW) {
                contentW = want;
                autoW = false;
            }
        } else if (b.kind == BK::Table) {  // a table is never narrower than its columns need (CSS 2 17.5.2)
            intrinsic(c, b);
            contentW = std::max(contentW, b.contentMinW - hpbOf(b));
        }
    }
    if (b.replaced && own && b.forcedW < 0) {
        // Block-level replaced element: the box hugs the image/control so auto margins can centre it.
        intrinsic(c, b);
        edges(b, cw);
        float e[4];
        replacedEdges(s, e);
        float want = s->width.u == Len::Pct ? s->width.resolve(cw) + (s->borderBox ? 0 : e[1] + e[3]) : b.maxW - b.m[1] - b.m[3];
        if (s->maxWidth.definite()) want = std::min(want, s->maxWidth.resolve(cw));
        if (want < contentW) {
            contentW = want;
            autoW = false;
        }
    }
    contentW = std::max(0.f, contentW);
    if (normal && !autoW) {
        float freeSpace = cw - (contentW + hpb);
        bool ml = s->margin[3].u == Len::Auto, mr = s->margin[1].u == Len::Auto;
        if (ml && mr) b.m[3] = b.m[1] = std::max(0.f, freeSpace / 2);
        else if (ml) b.m[3] = std::max(0.f, freeSpace - b.m[1]);
        else if (center && !mr) b.m[3] += std::max(0.f, freeSpace - b.m[3] - b.m[1]) / 2;
        else if (!mr && b.node && b.node->parent && b.node->parent->style && b.node->parent->style->rtl)
            b.m[3] = freeSpace - b.m[1];  // over-constrained in a right-to-left containing block: margin-left gives (CSS 2 10.3.3)
    }
    b.x = cx + b.m[3];
    b.y = top;
    b.w = contentW + hpb;
    float ix = b.x + b.b[3] + b.p[3], iy = top + b.b[0] + b.p[0];

    // clip-path (CSS Masking 1): everything the box paints is clipped to the shape; placed once the box's size is known
    size_t shapeIdx = SIZE_MAX;
    if (own && s->clipPath && &b != c.root) {
        DItem d;
        d.k = DItem::K::PushClip;
        d.shape = s->clipPath;
        if (d.shape->k == ClipShape::Url) {  // (a url(): the shapes of the clipPath it refers to; to none, no clip at all)
            const Node* cp = svgReference(c, d.shape->ref, "clippath");
            if (cp) {
                auto shape = std::make_shared<ClipShape>(*d.shape);
                svg_clip_outlines(cp, c.in.doc, *shape);
                d.shape = std::move(shape);
            }
            if (cp) shapeIdx = push(c, std::move(d));
        } else {
            shapeIdx = push(c, std::move(d));
        }
    }
    // mask-image (CSS Masking 1, 7): likewise, through the alpha of the mask layers
    size_t maskIdx = SIZE_MAX;
    bool masked = false;
    if (own && s->mask && &b != c.root)
        for (const BgImage& im : s->mask->images) masked = masked || im.k != BgImage::None;
    if (masked) {
        auto paint = std::make_shared<MaskPaint>();
        paint->layers = s->mask;
        for (const BgImage& im : s->mask->images) {
            int idx = -1;
            if (im.k == BgImage::Url && c.in.imgByUrl) {
                auto it = c.in.imgByUrl->find(resolve_url(c.in.doc->baseUrl, im.url));
                if (it != c.in.imgByUrl->end()) idx = it->second;
            }
            paint->img.push_back(idx);  // a picture still on its way masks everything out, as an empty one would
        }
        for (int k = 0; k < 4; ++k) {
            paint->b[k] = b.b[k];
            paint->p[k] = b.p[k];
        }
        DItem d;
        d.k = DItem::K::PushMask;
        d.mask = std::move(paint);
        maskIdx = push(c, std::move(d));
    }
    if (own && !b.replaced && !s->hidden && (!s->bg.transparent() || hasBackgroundImage(*s) || boxShadows(*s) ||
                                             b.b[0] > 0 || b.b[1] > 0 || b.b[2] > 0 || b.b[3] > 0))
        b.paintIdx = pushDecoration(c, *s, b.b, b.p, s->radii, b.bgFirst, b.bgEnd);
    bool clips = own && !b.replaced && s->overflow != 0 && &b != c.root && !(b.node && b.node->name == "body");
    if (clips) {
        DItem d;
        d.k = DItem::K::PushClip;
        d.radii = s->radii;  // (the content is clipped to the padding box's curve: CSS Backgrounds 3, 5.3)
        std::copy(b.b, b.b + 4, d.bw);
        b.clipIdx = push(c, std::move(d));
        b.scroll0 = mark(c);
    }

    // CSS 2 10.5 and 10.7: percentages of the containing block's height, when that height does not depend on the
    // content (c.lineBlockH is it then, else -1); otherwise a percentage height is auto, min-height 0, max-height none
    const float cbH = c.lineBlockH;
    auto heightOf = [&](const Len& l) { return l.u == Len::Px ? l.v : l.u == Len::Pct && cbH >= 0 ? l.resolve(cbH) : -1.f; };
    float defH = -1;
    if (b.forcedH >= 0) defH = std::max(0.f, b.forcedH - vpb);
    else if (own && !b.replaced && heightOf(s->height) >= 0) defH = std::max(0.f, heightOf(s->height) - (s->borderBox ? vpb : 0));
    float minH = (own && !b.replaced && heightOf(s->minHeight) >= 0) ? std::max(0.f, heightOf(s->minHeight) - (s->borderBox ? vpb : 0)) : 0;
    if (own && !b.replaced && defH < 0 && s->aspectRatio > 0) {
        // CSS Sizing 4, 5: the height the width and the ratio give (of the box box-sizing names), which the content
        // may still stretch unless the box scrolls
        float h = (s->borderBox ? contentW + hpb : contentW) / s->aspectRatio - (s->borderBox ? vpb : 0);
        if (s->scrollContainer()) defH = std::max(0.f, h);
        else minH = std::max(minH, h);
    }
    float maxH = (own && !b.replaced && heightOf(s->maxHeight) >= 0) ? std::max(0.f, heightOf(s->maxHeight) - (s->borderBox ? vpb : 0)) : -1;
    // CSS 2 section 10.7: a height is held to max-height first and then raised to min-height.
    auto bounded = [&](float h) { return std::max(maxH >= 0 ? std::min(h, maxH) : h, minH); };

    float contentH = 0;
    const size_t itemsFrom = c.out.items.size();
    const float outerCbH = c.lineBlockH;  // the children's containing block is this box: its height, when definite
    switch (b.kind) {
        case BK::Marker: break;
        case BK::Anon: contentH = layoutInline(c, b, ix, iy, contentW); break;  // lineBlockH was set by the parent
        case BK::Table:
            c.lineBlockH = -1;  // (percentage heights in tables: not resolved)
            contentH = layoutTable(c, b, ix, iy, contentW, defH >= 0 ? bounded(defH) : minH);
            break;
        case BK::Flex:
            c.lineBlockH = defH >= 0 ? bounded(defH) : -1;
            if (defH >= 0) contentH = layoutFlex(c, b, ix, iy, contentW, bounded(defH), bounded(defH));
            else contentH = layoutFlex(c, b, ix, iy, contentW, minH > 0 ? minH : -1.f, maxH);
            break;
        case BK::Grid:
            c.lineBlockH = defH >= 0 ? bounded(defH) : -1;
            contentH = layoutGrid(c, b, ix, iy, contentW, defH >= 0 ? bounded(defH) : -1.f, minH, maxH);
            break;
        default: {
            // a multi-column container (CSS Multicol 1, 3.4): its content is laid out as wide as a column, then
            // put in columns (fragmentColumns)
            bool multicol = own && s->multicol() && b.kind == BK::Block && !b.replaced;
            float colGap = s && s->columnGapNormal ? s->fontSize : s ? s->gapCol : 0, flowW = contentW;
            int columns = 1;
            size_t columnClip = SIZE_MAX;
            Mark columnsFrom;
            if (multicol) {
                int n = s->columnCount;
                float w = s->columnWidth;
                if (w >= 0) {
                    int fit = std::max(1, (int)std::floor((contentW + colGap) / (w + colGap)));
                    n = n > 0 ? std::min(n, fit) : fit;
                }
                columns = std::max(1, n);
                flowW = std::max(0.f, (contentW + colGap) / columns - colGap);
                DItem clip;
                clip.k = DItem::K::PushClip;
                columnClip = push(c, std::move(clip));
                columnsFrom = mark(c);
            }
            float y = iy, pend = 0;
            // an outside marker's picture taller than the first line's text makes that line taller (it stands on
            // the line's baseline, as other browsers make it): the content starts lower by the difference
            if (own && s && s->display == Display::ListItem && b.node && b.node->outsideMarker)
                if (int pic = listImageOf(c, *s); pic >= 0) {
                    float a0, d0;
                    c.in.ts->metrics(*s, a0, d0);
                    float half = std::max(0.f, (s->lh() - (a0 + d0)) / 2);  // (the half-leading above the text)
                    y += std::max(0.f, (float)(*c.in.images)[pic].h - a0 - half);
                }
            bool firstKid = true;
            // (multi-column) where the column set being filled begins, and whether a spanner just ended the one before
            float segTop = iy;
            bool spanners = false, afterSpanner = false;
            c.lineBlockH = defH >= 0 && !multicol ? bounded(defH) : -1;
            for (auto& k : b.kids) {
                if (k->kind == BK::Marker) {
                    if (k->target) {
                        k->target->staticX = ix;
                        k->target->staticY = y + (firstKid ? 0 : pend);
                        k->target->staticRight = ix + flowW, k->target->staticRtl = s && s->rtl;
                    }
                    continue;
                }
                edges(*k, flowW);
                const Style* ks = k->node && k->node->style ? k->node->style.get() : nullptr;
                if (ks && ks->floatSide && k->kind != BK::Anon) {
                    placeFloat(c, *k, ix, flowW, firstKid ? y : y + pend);
                    continue;
                }
                if (multicol && ks && ks->columnSpanAll && k->kind != BK::Anon && !isAbs(ks)) {
                    // a spanner (CSS Multicol 6): what came before it goes into columns above it, as tall as they
                    // need; it goes across them all; what follows goes into a new set of columns below it
                    spanners = true;
                    float stripH = firstKid || afterSpanner ? 0 : std::max(0.f, y + pend - segTop);
                    for (const auto& f : ownFloats) stripH = std::max(stripH, f.y1 - segTop);
                    float colH = fragmentColumns(c, b, columnsFrom, columnClip, ix, segTop, flowW, colGap, columns, stripH, -1);
                    ownFloats.clear();
                    edges(*k, contentW);
                    layoutBox(c, *k, ix, segTop + colH + k->m[0], contentW, s && s->centerBlocks);
                    takeBaselines(b, *k);
                    y = segTop = k->y + k->h + k->m[2];
                    pend = 0;
                    firstKid = false;
                    afterSpanner = true;
                    DItem clip;
                    clip.k = DItem::K::PushClip;
                    columnClip = push(c, std::move(clip));
                    columnsFrom = mark(c);
                    continue;
                }
                float mt = k->m[0];
                bool through;  // the child's top margin and its first child's adjoin: they are one margin, outside it
                float inner = absorbedTop(*k, flowW, through);
                edges(*k, flowW);
                if (through) {
                    mt = collapse(mt, inner);
                    k->topAbsorbed = true;
                }
                // the first child's margin went out through this box's top when this box absorbed it
                float gap = firstKid ? (b.topAbsorbed ? 0 : mt) : afterSpanner ? mt : collapse(pend, mt);
                afterSpanner = false;
                float top = y + gap, kx = ix, kw = flowW;
                if (ks && ks->clear && k->kind != BK::Anon) {  // clearance (CSS 2 9.5.2): the border edge below the floats
                    float below = clearBelow(c, ks->clear);
                    if (below > top) top = below;
                }
                // a box that makes its own formatting context does not overlap the floats: it narrows or moves down
                bool avoids = k->kind != BK::Anon && (k->kind == BK::Table || k->kind == BK::Flex || k->kind == BK::Grid || k->replaced ||
                                                      (ks && (ks->scrollContainer() || ks->flowRoot)));
                if (avoids && c.floats && !c.floats->empty()) {
                    for (int guard = 0; guard < 100; ++guard) {
                        auto [L, R] = floatBand(c, top, 1, ix, ix + flowW);
                        float need = ks && ks->width.definite() ? ks->width.resolve(flowW) + (ks->borderBox ? 0 : hpbOf(*k)) + k->m[1] + k->m[3] : 0;
                        if (R - L >= need || (L == ix && R == ix + flowW)) {
                            kx = L;
                            kw = R - L;
                            break;
                        }
                        float next = nextFloatBottom(c, top, ix, ix + flowW);
                        if (!std::isfinite(next)) break;
                        top = next;
                    }
                }
                layoutBox(c, *k, kx, top, kw, s && s->centerBlocks);
                y = k->y + k->h;
                pend = k->m[2];
                firstKid = false;
                takeBaselines(b, *k);
            }
            contentH = firstKid ? 0 : std::max(0.f, y + pend - iy);
            // the last child's bottom margin and this box's adjoin when its height is auto (CSS 2 8.3.1): the
            // margin goes out below the box instead
            if (!firstKid && defH < 0 && minH <= 0 && !bfcRoot && collapsesWithKids(b, 2)) {
                contentH = std::max(0.f, y - iy);
                b.m[2] = collapse(b.m[2], pend);
            }
            if (multicol) {
                float stripH = std::max(0.f, contentH - (segTop - iy));
                for (const auto& f : ownFloats) stripH = std::max(stripH, f.y1 - segTop);  // (the floats are in the strip too)
                contentH = segTop - iy +
                           fragmentColumns(c, b, columnsFrom, columnClip, ix, segTop, flowW, colGap, columns, stripH, defH >= 0 && !spanners ? bounded(defH) : -1);
                ownFloats.clear();
            }
        }
    }
    c.lineBlockH = outerCbH;
    // CSS Overflow 4, 4.2: -webkit-line-clamp on a vertical -webkit-box ends its automatic height at the bottom of its
    // nth line; the lines after it overflow (and the box usually hides them). No ellipsis is drawn yet.
    if (own && s->legacyBox && s->lineClamp > 0 && s->flexDir >= 2 && defH < 0) contentH = std::min(contentH, nthLineBottom(c, itemsFrom, s->lineClamp, iy));
    if (bfcRoot) {  // the context's floats are inside it: its height takes them in (CSS 2 10.6.7)
        for (const auto& f : ownFloats) contentH = std::max(contentH, f.y1 - iy);
        c.floats = outerFloats;
    }
    b.naturalH = contentH;
    contentH = bounded(defH >= 0 ? defH : contentH);
    b.h = contentH + vpb;
    if (b.paintIdx != SIZE_MAX) {
        DItem& d = c.out.items[b.paintIdx];
        d.x = b.x;
        d.y = b.y;
        d.w = b.w;
        d.h = b.h;
        syncBackground(c, b);
    }
    if (backdropIdx != SIZE_MAX) {
        DItem& d = c.out.items[backdropIdx];
        d.x = b.x;
        d.y = b.y;
        d.w = b.w;
        d.h = b.h;
    }
    if (own && b.node && !b.replaced) {
        setBox(c, b.node, b.x, b.y, b.w, b.h);
        std::copy(b.p, b.p + 4, b.node->pad);
    }

    if (b.kind == BK::Block && own && s->display == Display::ListItem && !s->hidden && b.node && b.node->outsideMarker &&
        !b.node->outsideMarker->kids.empty()) {
        // the outside ::marker (CSS Lists 3, 3.1): its text in its style, ending a little before the first line; or the
        // picture list-style-image names (3.2), on the line's baseline, when it has loaded (else the text)
        const Style& mst = *b.node->outsideMarker->style;
        std::wstring m = widen(b.node->outsideMarker->kids[0]->text);
        float a, d, la, ld;
        c.in.ts->metrics(mst, a, d);
        c.in.ts->metrics(*s, la, ld);
        float mw = c.in.ts->width(mst, m);
        float base = b.firstBaseline >= 0 ? b.firstBaseline : iy + la;
        if (int pic = listImageOf(c, *s); pic >= 0) {
            const ImageRes& im = (*c.in.images)[pic];
            float gap = mst.fontSize * 0.45f;
            DItem picture;
            picture.k = DItem::K::Image;
            picture.img = pic;
            picture.w = (float)im.w, picture.h = (float)im.h;
            picture.x = s->rtl ? b.x + b.w - b.b[1] - b.p[1] + gap : ix - picture.w - gap;
            picture.y = base - picture.h;
            push(c, std::move(picture));
            m.clear();
        }
        Style ms = mst;
        ms.underline = ms.strike = false;
        float gap = mst.fontSize * 0.45f;  // (on the side the lines start on: the right when they read right to left)
        float mx = s->rtl ? b.x + b.w - b.b[1] - b.p[1] + gap : ix - mw - gap;
        if (!m.empty()) emitText(c, mx, base - a, mw, a + d, ms, m, 0, 0, nullptr, s->rtl);
    }

    for (size_t i = 0; i < b.abs.size(); ++i) layoutAbs(c, b, *b.abs[i]);

    if (clips) {
        b.scroll1 = mark(c);
        DItem thumb;  // empty until placeScrolled() finds that the box scrolls
        thumb.k = DItem::K::Rect;
        b.thumbIdx = push(c, std::move(thumb));
        c.scrollers.push_back(&b);
        DItem& d = c.out.items[b.clipIdx];
        d.x = b.x + b.b[3];
        d.y = b.y + b.b[0];
        d.w = std::max(0.f, b.w - b.b[1] - b.b[3]);
        d.h = std::max(0.f, b.h - b.b[0] - b.b[2]);
        DItem e;
        e.k = DItem::K::PopClip;
        e.x = d.x;
        e.y = d.y;
        push(c, std::move(e));
    }
    if (own && !s->hidden && s->outlineStyle != LS_None && s->outlineWidth > 0 && &b != c.root) {  // CSS UI 4, 4
        bool focusRing = s->outlineStyle == LS_Auto;
        float w = focusRing ? std::max(2.f, s->outlineWidth) : s->outlineWidth, out = s->outlineOffset + w;
        DItem d;
        d.k = DItem::K::Box;
        d.x = b.x - out;
        d.y = b.y - out;
        d.w = std::max(0.f, b.w + 2 * out);
        d.h = std::max(0.f, b.h + 2 * out);
        d.radii = s->radii;
        d.radiiOut = out;
        Color oc = s->outlineColor.a < 0 ? (focusRing ? Color{0.1f, 0.45f, 0.9f, 1} : s->color) : s->outlineColor;
        for (int i = 0; i < 4; ++i) {
            d.bw[i] = w;
            d.bc[i] = faded(oc, *s);
            d.bs[i] = focusRing ? LS_Solid : s->outlineStyle;  // (drawn as a border of that style)
        }
        b.outlineIdx = push(c, std::move(d));
    }
    if (maskIdx != SIZE_MAX) {
        DItem& d = c.out.items[maskIdx];
        d.x = b.x;
        d.y = b.y;
        d.w = b.w;
        d.h = b.h;
        DItem e;
        e.k = DItem::K::PopMask;
        push(c, std::move(e));
    }
    if (shapeIdx != SIZE_MAX) {
        DItem& d = c.out.items[shapeIdx];
        // the reference box, from the border box out to the margins or in; a box of SVG's is its CSS counterpart: fill-box
        // the content box, stroke-box and view-box the border box (CSS Masking 1, 3.1)
        uint8_t box = s->clipPath->box == 4 ? 2 : s->clipPath->box > 4 ? 0 : s->clipPath->box;
        float out[4] = {};
        for (int i = 0; i < 4; ++i) out[i] = box == 3 ? b.m[i] : box == 0 ? 0 : -(b.b[i] + (box == 2 ? b.p[i] : 0));
        d.x = b.x - out[3];
        d.y = b.y - out[0];
        d.w = std::max(0.f, b.w + out[1] + out[3]);
        d.h = std::max(0.f, b.h + out[0] + out[2]);
        DItem e;
        e.k = DItem::K::PopClip;
        e.x = d.x;
        e.y = d.y;
        push(c, std::move(e));
    }
    if (own && s->position == 4 && &b != c.root) c.stickies.push_back({&b, m0, mark(c)});
    if (own && s->position == 1) {
        float dx = s->inset[3].definite() ? s->inset[3].resolve(cw) : s->inset[1].definite() ? -s->inset[1].resolve(cw) : 0;
        float dy = s->inset[0].u == Len::Px ? s->inset[0].v : s->inset[2].u == Len::Px ? -s->inset[2].v : 0;
        shift(c, m0, mark(c), dx, dy);
    }
    if (own && s->perspective >= 0 && b.node) applyPerspective(c, b, m0);
    if (transformIdx != SIZE_MAX) applyTransform(c, b, transformIdx, m0);
    if (animIdx != SIZE_MAX) {
        DItem& d = c.out.items[animIdx];
        d.x = b.node->hasBox ? b.node->bx : b.x;
        d.y = b.node->hasBox ? b.node->by : b.y;
        d.w = b.w;
        d.h = b.h;
        DItem pop;
        pop.k = DItem::K::PopAnim;
        push(c, std::move(pop));
    }
    if (filtered) {
        DItem& d = c.out.items[filterIdx];
        d.x = b.x, d.y = b.y, d.w = b.w, d.h = b.h;
        DItem pop;
        pop.k = DItem::K::PopFilter;
        push(c, std::move(pop));
    }
    c.layer = savedLayer;
}

// Content in vertical or sideways writing inside horizontal content (an orthogonal flow, CSS Writing Modes 4, 7): laid
// out as if horizontal with its styles turned (turnedStyle), as long as its height if it has one, else as long as it
// wants within the viewport's height (fit-content, 7.3); then everything it laid out goes where it shows, its lines
// columns: right to left (vertical-rl, sideways-rl) or left to right, top to bottom (sideways-lr: bottom to top). Its
// text is drawn a quarter turn round (DItem::turn); pictures and controls stay upright.
void layoutTurned(Ctx& c, Box& b, float cx, float top, float cw) {
    const uint8_t mode = b.st->writingMode;
    edges(b, cw);  // (its margins, which place it among its siblings, as they are)
    float outer[4] = {b.m[0], b.m[1], b.m[2], b.m[3]};
    Mark m0 = mark(c);
    c.turned = mode;
    turnTree(c, b);
    float avail = c.in.vh;
    b.forcedW = -1;
    if (!b.st->width.definite() && !b.replaced) {
        intrinsic(c, b);
        edges(b, avail);
        float fit = std::min(std::max(b.minW, avail), b.maxW) - b.m[1] - b.m[3];
        b.forcedW = std::max(0.f, fit);
    }
    layoutBox(c, b, 0, 0, avail);
    Mark m1 = mark(c);
    float bx = b.x, by = b.y, w = b.w, h = b.h;  // (its border box as laid out)
    float X0 = cx + outer[3], Y0 = top + outer[0];
    auto place = [&](float& x, float& y, float& rw, float& rh) {  // a box laid out at x y, rw by rh, where it shows
        float lx = x - bx, ly = y - by, nx, ny;
        if (mode == 2) nx = X0 + ly, ny = Y0 + lx;
        else if (mode == 4) nx = X0 + ly, ny = Y0 + w - lx - rw;
        else nx = X0 + h - ly - rh, ny = Y0 + lx;
        x = nx, y = ny;
        std::swap(rw, rh);
    };
    // which laid-out side each physical side was (top right bottom left)
    static const int to[5][4] = {{0, 1, 2, 3}, {3, 0, 1, 2}, {3, 2, 1, 0}, {3, 0, 1, 2}, {1, 2, 3, 0}};
    auto sides = [&](auto* a) {
        auto was = std::array<std::remove_reference_t<decltype(a[0])>, 4>{a[0], a[1], a[2], a[3]};
        for (int k = 0; k < 4; ++k) a[k] = was[to[mode][k]];
    };
    for (size_t i = m0.d; i < m1.d; ++i) {
        DItem& d = c.out.items[i];
        switch (d.k) {
            case DItem::K::PopClip:
            case DItem::K::PopTransform:
            case DItem::K::PopAnim:
            case DItem::K::PopFilter:
            case DItem::K::PopMask: break;
            case DItem::K::PushTransform: {  // (its origin; the transform itself is left as it is)
                float zw = 0, zh = 0;
                place(d.x, d.y, zw, zh);
                break;
            }
            case DItem::K::Text:
                place(d.x, d.y, d.w, d.h);
                if (d.turn == 2) {  // (an upright character: drawn as it is, in the middle of its place in the column)
                    float across = d.w, along = d.h;  // (its line's height, and its advance)
                    d.x += (across - along) / 2;
                    d.y += (along - across) / 2;
                    d.w = along, d.h = across;
                    d.turn = 0;
                } else {
                    d.turn = mode == 4 ? 3 : 1;
                }
                break;
            case DItem::K::Box:
                place(d.x, d.y, d.w, d.h);
                sides(d.bw);
                sides(d.bc);
                break;
            case DItem::K::Background:
                place(d.x, d.y, d.w, d.h);
                if (d.bg) {
                    auto bg = std::make_shared<BgPaint>(*d.bg);
                    sides(bg->b);
                    sides(bg->p);
                    d.bg = std::move(bg);
                }
                break;
            default: place(d.x, d.y, d.w, d.h);
        }
    }
    for (size_t i = m0.l; i < m1.l && i < c.out.links.size(); ++i) place(c.out.links[i].x, c.out.links[i].y, c.out.links[i].w, c.out.links[i].h);
    for (size_t i = m0.w; i < m1.w && i < c.out.widgets.size(); ++i) place(c.out.widgets[i].x, c.out.widgets[i].y, c.out.widgets[i].w, c.out.widgets[i].h);
    for (size_t i = m0.b; i < m1.b && i < c.boxed.size(); ++i) {
        place(c.boxed[i]->bx, c.boxed[i]->by, c.boxed[i]->bw, c.boxed[i]->bh);
        sides(c.boxed[i]->pad);
    }
    b.x = X0, b.y = Y0, b.w = h, b.h = w;
    for (int k = 0; k < 4; ++k) b.m[k] = outer[k];
    b.firstBaseline = b.lastBaseline = -1;
    c.turned = 0;
}

// Reorders the display list by paint layer. Clip groups (PushClip..PopClip) move as a unit.
void sortRange(std::vector<DItem>& src, size_t a, size_t e, std::vector<DItem>& dst) {
    struct U {
        size_t a, e;
        int layer;
    };
    std::vector<U> units;
    bool mixed = false;
    for (size_t i = a; i < e;) {
        size_t j = i + 1;
        auto opens = [&](size_t at) {
            return src[at].k == DItem::K::PushClip || src[at].k == DItem::K::PushTransform || src[at].k == DItem::K::PushAnim || src[at].k == DItem::K::PushFilter;
        };
        auto closes = [&](size_t at) {
            return src[at].k == DItem::K::PopClip || src[at].k == DItem::K::PopTransform || src[at].k == DItem::K::PopAnim || src[at].k == DItem::K::PopFilter;
        };
        if (opens(i)) {  // a clip or a transform and what it holds stay together, sorted inside
            int depth = 0;
            for (j = i; j < e; ++j) {
                if (opens(j)) ++depth;
                else if (closes(j) && --depth == 0) break;
            }
            j = j < e ? j + 1 : e;
        }
        if (!units.empty() && units.back().layer != src[i].layer) mixed = true;
        units.push_back({i, j, src[i].layer});
        i = j;
    }
    if (mixed) std::stable_sort(units.begin(), units.end(), [](const U& x, const U& y) { return x.layer < y.layer; });
    for (auto& u : units) {
        bool group = src[u.a].k == DItem::K::PushClip || src[u.a].k == DItem::K::PushTransform || src[u.a].k == DItem::K::PushAnim ||
                     src[u.a].k == DItem::K::PushFilter;
        if (u.e - u.a < 2 || !group) {
            for (size_t i = u.a; i < u.e; ++i) dst.push_back(std::move(src[i]));
        } else {
            bool closed = src[u.e - 1].k == DItem::K::PopClip || src[u.e - 1].k == DItem::K::PopTransform || src[u.e - 1].k == DItem::K::PopAnim ||
                          src[u.e - 1].k == DItem::K::PopFilter;
            dst.push_back(std::move(src[u.a]));
            sortRange(src, u.a + 1, closed ? u.e - 1 : u.e, dst);
            if (closed) dst.push_back(std::move(src[u.e - 1]));
        }
    }
}

// Scroll containers (CSS Overflow 3). Once every box has its final size, this records how far each clipping box
// can scroll, holds its scroll offset within that and moves its content up by the offset. An `overflow: auto` box
// that can scroll gets a thumb at its right edge that shows where it is.
// A sticky box (CSS Position 3, 3.4) keeps its place in the flow until scrolling would take it past its top (or
// bottom) inset in the viewport; then it stays at the inset, as far as its containing block's content box lets it.
// Scrolling moves it, so the page is laid out again when it scrolls.
void placeStickies(Ctx& c) {
    for (auto& st : c.stickies) {
        Box& b = *st.b;
        const Style* s = b.st;
        const Node* cb = b.node ? b.node->parent : nullptr;
        while (cb && !(cb->type == Node::T::Element && cb->hasBox)) cb = cb->parent;
        if (!cb || !cb->style) continue;
        const Style& cs = *cb->style;
        float cbTop = cb->by + cs.border[0] + cs.padding[0].resolve(cb->bw), cbBottom = cb->by + cb->bh - cs.border[2] - cs.padding[2].resolve(cb->bw);
        float dy = 0;
        if (s->inset[0].definite()) {
            float want = c.in.scrollY + s->inset[0].resolve(c.in.vh);
            if (b.y < want) dy = std::min(want - b.y, std::max(0.f, cbBottom - (b.y + b.h + b.m[2])));
        } else if (s->inset[2].definite()) {
            float want = c.in.scrollY + c.in.vh - s->inset[2].resolve(c.in.vh);
            if (b.y + b.h > want) dy = std::max(want - (b.y + b.h), std::min(0.f, cbTop - (b.y - b.m[0])));
        }
        if (dy != 0) {
            shift(c, st.m0, st.m1, 0, dy);
            b.y += dy;
        }
        c.out.fixed = true;
    }
}

void placeScrolled(Ctx& c) {
    std::sort(c.scrollers.begin(), c.scrollers.end());  // a box that was laid out twice is listed twice
    c.scrollers.erase(std::unique(c.scrollers.begin(), c.scrollers.end()), c.scrollers.end());
    for (Box* b : c.scrollers) {
        Node* n = b->node;
        n->scrollRange = std::max(0.f, b->naturalH - (b->h - vpbOf(*b)));
        n->scrollTop = std::clamp(n->scrollTop, 0.f, n->scrollRange);
        // across (CSS Overflow 3, 2.2): how far what it holds reaches past its padding box's end edge (the right; in
        // right-to-left content the left, and scrollLeft runs from 0 there to minus the range, CSSOM View 7), its end
        // padding after it; what it paints is the measure
        bool rtl = b->st->rtl;
        float portRight = b->x + b->w - b->b[1], portLeft = b->x + b->b[3];
        float reach = rtl ? portLeft + b->p[3] : portRight - b->p[1];
        auto add = [&](float x0, float x1) { reach = rtl ? std::min(reach, x0) : std::max(reach, x1); };
        for (size_t i = b->scroll0.d; i < b->scroll1.d && i < c.out.items.size(); ++i) {
            const DItem& d = c.out.items[i];
            if (d.k == DItem::K::Text || d.k == DItem::K::Image || d.k == DItem::K::Box || d.k == DItem::K::Rect || d.k == DItem::K::Widget ||
                d.k == DItem::K::Svg || d.k == DItem::K::Frame)
                add(d.x, d.x + d.w);
        }
        for (size_t i = b->scroll0.b; i < b->scroll1.b && i < c.boxed.size(); ++i)  // and the boxes of what it holds
            if (c.boxed[i] != n) add(c.boxed[i]->bx, c.boxed[i]->bx + c.boxed[i]->bw);
        n->scrollRangeX = std::max(0.f, rtl ? portLeft - (reach - b->p[3]) : reach + b->p[1] - portRight);
        n->scrollLeft = rtl ? std::clamp(n->scrollLeft, -n->scrollRangeX, 0.f) : std::clamp(n->scrollLeft, 0.f, n->scrollRangeX);
        shift(c, b->scroll0, b->scroll1, -n->scrollLeft, -n->scrollTop, SIZE_MAX, n);
        if (n->scrollRange <= 0 || b->st->overflow != 2) continue;
        const DItem& port = c.out.items[b->clipIdx];
        DItem& thumb = c.out.items[b->thumbIdx];
        thumb.w = 5;
        thumb.h = std::max(20.f, port.h * port.h / (port.h + n->scrollRange));
        thumb.x = b->st->rtl ? port.x + 2 : port.x + port.w - thumb.w - 2;  // (on the left in right-to-left content)
        thumb.y = port.y + (port.h - thumb.h) * n->scrollTop / n->scrollRange;
        thumb.c = {0, 0, 0, 0.35f};
    }
}

}  // namespace

LayoutOut layout_document(const LayoutInput& in) {
    LayoutOut out;
    if (!in.doc || !in.doc->html || !in.doc->html->style) return out;
    std::vector<Node*> stack{in.doc->root.get()};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        n->hasBox = false;
        n->scrollRange = n->scrollRangeX = 0;
        for (auto& k : n->kids) stack.push_back(k.get());
        if (n->shadow) stack.push_back(n->shadow.get());
    }
    Ctx c{in, out};
    Node* html = in.doc->html;
    g_topLayer = &in.doc->topLayer;
    g_layoutRoot = html;
    // Fullscreen 4: a fullscreen element is the top layer over its black ::backdrop, covering the viewport, so it is
    // laid out as the page's root and nothing else shows
    Node* top = nullptr;
    for (Node* n = in.doc->fullscreen; n && !top; n = n->parent)
        if (n == in.doc->root.get() && in.doc->fullscreen->style) top = in.doc->fullscreen;
    if (top == html) top = nullptr;  // the root element itself (as YouTube asks for) is laid out over its canvas as always
    if (top) html = top;
    const Style* hs = html->style.get();
    bool propagated = true;
    if (top)
        out.canvas = {0, 0, 0, 1};
    else if (!hs->bg.transparent())
        out.canvas = hs->bg;
    else if (in.doc->body && in.doc->body->style && !in.doc->body->style->bg.transparent())
        out.canvas = in.doc->body->style->bg;
    else
        propagated = false;
    // The root's filter works on the background it gives the canvas too, as other engines paint it: the colour
    // functions one after another (blur() and drop-shadow() leave a plain field as it is)
    if (!top && propagated && hs->filter)
        if (auto applied = appliedFilter(c, *hs->filter, *hs))
            for (const FilterOp& op : *applied)
                if (op.kind == FilterOp::Kind::Color) out.canvas = color_filtered(op.m, out.canvas);
    if (out.canvas.a < 1) {
        float a = out.canvas.a;
        out.canvas = {out.canvas.r * a + (1 - a), out.canvas.g * a + (1 - a), out.canvas.b * a + (1 - a), 1};
    }
    if (hs->display == Display::None) return out;
    auto root = buildBox(c, html, nullptr);
    edges(*root, in.vw);
    c.lineBlockH = in.vh;  // the initial containing block's height, for the root's percentages
    layoutBox(c, *root, 0, root->m[0], in.vw);
    // The page's scrollable overflow (CSS Overflow 3, 2.2): the root's box and every box that spills out of its
    // ancestors, unless one of them clips it (the root's and the body's overflow belong to the viewport) or it is
    // fixed to the viewport
    float bottom = std::max(root->y + root->h + root->m[2], c.maxBottom);
    for (Node* n : c.boxed) {
        if (!n->hasBox || n->by + n->bh <= bottom) continue;
        bool counts = true;
        for (const Node* a = n; a && counts; a = a->parent) {
            if (a->type != Node::T::Element || !a->style) continue;
            if (a->style->position == 3) counts = false;
            else if (a != n && a->style->overflow != 0 && a != html && a != in.doc->body) counts = false;
        }
        if (counts) bottom = n->by + n->bh;
    }
    out.height = bottom;
    placeStickies(c);
    placeScrolled(c);

    bool layered = false;
    for (auto& it : out.items)
        if (it.layer != 0) {
            layered = true;
            break;
        }
    if (layered) {
        std::vector<DItem> sorted;
        sorted.reserve(out.items.size());
        sortRange(out.items, 0, out.items.size(), sorted);
        out.items.swap(sorted);
        std::stable_sort(out.links.begin(), out.links.end(), [](const LinkArea& x, const LinkArea& y) { return x.layer < y.layer; });
    }
    return out;
}

}  // namespace tb
