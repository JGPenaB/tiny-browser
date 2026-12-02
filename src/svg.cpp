// Inline SVG: see svg.h for what is covered.
#include "svg.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "css.h"
#include "text.h"

namespace tb {

namespace {

using Matrix = std::array<float, 6>;  // a b c d e f

Matrix multiply(const Matrix& p, const Matrix& q) {  // p * q: q is applied first
    return {p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1], p[0] * q[2] + p[2] * q[3],
            p[1] * q[2] + p[3] * q[3], p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]};
}
const Matrix kIdentity{1, 0, 0, 1, 0, 0};

const std::string* attrOf(const Node* n, const char* lowerName, const char* svgName = nullptr) {
    // The HTML parser lowers attribute names, while scripts may set them with the SVG spelling (viewBox).
    const std::string* v = n->attr(lowerName);
    return v || !svgName ? v : n->attr(svgName);
}

// A run of numbers as SVG writes them (SVG 2, path data and number lists): separated by whitespace and/or one
// comma, or by nothing where a sign or a second decimal point starts the next one.
struct Numbers {  // reads from a string that must outlive it
    const char* p;
    const char* end;
    explicit Numbers(const std::string& s) : p(s.data()), end(s.data() + s.size()) {}
    explicit Numbers(std::string&&) = delete;
    void skip() {
        while (p < end && (std::isspace((unsigned char)*p) || *p == ',')) ++p;
    }
    bool number(float& v) {
        skip();
        if (p >= end) return false;
        const char* q = p;
        if (*q == '+' || *q == '-') ++q;
        bool digits = false;
        while (q < end && std::isdigit((unsigned char)*q)) ++q, digits = true;
        if (q < end && *q == '.') {
            ++q;
            while (q < end && std::isdigit((unsigned char)*q)) ++q, digits = true;
        }
        if (!digits) return false;
        if (q < end && (*q == 'e' || *q == 'E')) {
            const char* r = q + 1;
            if (r < end && (*r == '+' || *r == '-')) ++r;
            if (r < end && std::isdigit((unsigned char)*r)) {
                q = r;
                while (q < end && std::isdigit((unsigned char)*q)) ++q;
            }
        }
        v = (float)std::strtod(std::string(p, q).c_str(), nullptr);
        p = q;
        return std::isfinite(v);
    }
    bool flag(float& v) {  // an arc flag is one digit, and may touch what follows
        skip();
        if (p >= end || (*p != '0' && *p != '1')) return false;
        v = (float)(*p++ - '0');
        return true;
    }
    bool atNumber() {
        skip();
        return p < end && (std::isdigit((unsigned char)*p) || *p == '.' || *p == '-' || *p == '+');
    }
};

// Path data (SVG 2, section 9.3) made absolute. On an error the path keeps what came before it.
void parsePath(const std::string& d, SvgShape& s) {
    Numbers in(d);
    char cmd = 0;
    float cx = 0, cy = 0, startX = 0, startY = 0, lastCtrlX = 0, lastCtrlY = 0;
    char lastCmd = 0;
    bool open = false;
    auto put = [&](SvgShape::Op op, std::initializer_list<float> a) {
        s.ops.push_back(op);
        s.args.insert(s.args.end(), a);
    };
    for (;;) {
        in.skip();
        if (in.p >= in.end) break;
        if (std::isalpha((unsigned char)*in.p)) {
            cmd = *in.p++;
        } else if (!cmd || cmd == 'Z' || cmd == 'z') {
            break;
        } else if (cmd == 'M') {
            cmd = 'L';  // more pairs after a moveto are linetos
        } else if (cmd == 'm') {
            cmd = 'l';
        }
        bool rel = std::islower((unsigned char)cmd);
        char up = (char)std::toupper((unsigned char)cmd);
        float v[7];
        auto read = [&](int count) {
            for (int i = 0; i < count; ++i)
                if (!in.number(v[i])) return false;
            return true;
        };
        if (up == 'Z') {
            if (open) put(SvgShape::Close, {});
            open = false;
            cx = startX, cy = startY;
            lastCmd = 'Z';
            continue;
        }
        if (!open && up != 'M') {  // drawing after a closepath starts again where the subpath began
            put(SvgShape::Move, {cx, cy});
            open = true;
        }
        switch (up) {
            case 'M':
                if (!read(2)) return;
                cx = rel ? cx + v[0] : v[0], cy = rel ? cy + v[1] : v[1];
                startX = cx, startY = cy;
                put(SvgShape::Move, {cx, cy});
                open = true;
                break;
            case 'L':
                if (!read(2)) return;
                cx = rel ? cx + v[0] : v[0], cy = rel ? cy + v[1] : v[1];
                put(SvgShape::Line, {cx, cy});
                break;
            case 'H':
                if (!read(1)) return;
                cx = rel ? cx + v[0] : v[0];
                put(SvgShape::Line, {cx, cy});
                break;
            case 'V':
                if (!read(1)) return;
                cy = rel ? cy + v[0] : v[0];
                put(SvgShape::Line, {cx, cy});
                break;
            case 'C':
            case 'S': {
                float x1, y1;
                if (up == 'C') {
                    if (!read(6)) return;
                    x1 = rel ? cx + v[0] : v[0], y1 = rel ? cy + v[1] : v[1];
                    std::memmove(v, v + 2, 4 * sizeof(float));
                } else {
                    if (!read(4)) return;
                    bool smooth = lastCmd == 'C' || lastCmd == 'S';
                    x1 = smooth ? 2 * cx - lastCtrlX : cx, y1 = smooth ? 2 * cy - lastCtrlY : cy;
                }
                float x2 = rel ? cx + v[0] : v[0], y2 = rel ? cy + v[1] : v[1], x = rel ? cx + v[2] : v[2], y = rel ? cy + v[3] : v[3];
                put(SvgShape::Cubic, {x1, y1, x2, y2, x, y});
                lastCtrlX = x2, lastCtrlY = y2, cx = x, cy = y;
                break;
            }
            case 'Q':
            case 'T': {
                float x1, y1;
                if (up == 'Q') {
                    if (!read(4)) return;
                    x1 = rel ? cx + v[0] : v[0], y1 = rel ? cy + v[1] : v[1];
                    v[0] = v[2], v[1] = v[3];
                } else {
                    if (!read(2)) return;
                    bool smooth = lastCmd == 'Q' || lastCmd == 'T';
                    x1 = smooth ? 2 * cx - lastCtrlX : cx, y1 = smooth ? 2 * cy - lastCtrlY : cy;
                }
                float x = rel ? cx + v[0] : v[0], y = rel ? cy + v[1] : v[1];
                put(SvgShape::Quad, {x1, y1, x, y});
                lastCtrlX = x1, lastCtrlY = y1, cx = x, cy = y;
                break;
            }
            case 'A': {
                if (!in.number(v[0]) || !in.number(v[1]) || !in.number(v[2]) || !in.flag(v[3]) || !in.flag(v[4]) || !in.number(v[5]) ||
                    !in.number(v[6]))
                    return;
                float x = rel ? cx + v[5] : v[5], y = rel ? cy + v[6] : v[6];
                if (x == cx && y == cy) break;  // an arc to where it starts draws nothing (SVG 2, B.2.5)
                if (v[0] == 0 || v[1] == 0) put(SvgShape::Line, {x, y});
                else put(SvgShape::Arc, {std::fabs(v[0]), std::fabs(v[1]), v[2], v[3], v[4], x, y});
                cx = x, cy = y;
                break;
            }
            default: return;
        }
        lastCmd = up;
    }
}

float lengthAttr(const Node* n, const char* name, float percentOf, float fallback = 0) {
    const std::string* a = n->attr(name);
    if (!a) return fallback;
    const char* start = a->c_str();
    while (std::isspace((unsigned char)*start)) ++start;
    char* end = nullptr;
    double v = std::strtod(start, &end);
    if (end == start || !std::isfinite(v)) return fallback;
    if (*end == '%') return (float)v * percentOf / 100;
    return (float)v;  // a number or px; other units are not converted
}

// The transform attribute (CSS Transforms 1, section 12, the SVG syntax): unitless numbers, rotate about a point.
Matrix transformAttr(const Node* n) {
    const std::string* a = n->attr("transform");
    Matrix m = kIdentity;
    if (!a) return m;
    std::string s = lower(*a);
    size_t i = 0;
    const float pi = 3.14159265358979f;
    while (i < s.size()) {
        size_t open = s.find('(', i), close = s.find(')', i);
        if (open == std::string::npos || close == std::string::npos || close < open) break;
        std::string name(trim(std::string_view(s).substr(i, open - i)));
        while (!name.empty() && (name[0] == ',' || std::isspace((unsigned char)name[0]))) name.erase(0, 1);
        std::string argText = s.substr(open + 1, close - open - 1);  // Numbers points into it
        Numbers in(argText);
        std::vector<float> v;
        float x;
        while (in.number(x)) v.push_back(x);
        i = close + 1;
        Matrix f = kIdentity;
        if (name == "matrix" && v.size() == 6) f = {v[0], v[1], v[2], v[3], v[4], v[5]};
        else if (name == "translate" && !v.empty()) f = {1, 0, 0, 1, v[0], v.size() > 1 ? v[1] : 0};
        else if (name == "scale" && !v.empty()) f = {v[0], 0, 0, v.size() > 1 ? v[1] : v[0], 0, 0};
        else if (name == "rotate" && !v.empty()) {
            float r = v[0] * pi / 180, c = std::cos(r), sn = std::sin(r);
            f = {c, sn, -sn, c, 0, 0};
            if (v.size() == 3) f = multiply(multiply(Matrix{1, 0, 0, 1, v[1], v[2]}, f), Matrix{1, 0, 0, 1, -v[1], -v[2]});
        } else if (name == "skewx" && v.size() == 1) f = {1, 0, std::tan(v[0] * pi / 180), 1, 0, 0};
        else if (name == "skewy" && v.size() == 1) f = {1, std::tan(v[0] * pi / 180), 0, 1, 0, 0};
        else break;  // an error ends the list (and SVG 2 says the attribute is then ignored as a whole)
        m = multiply(m, f);
    }
    return m;
}

struct Viewport {
    float w = 300, h = 150;  // what percentages of shape attributes refer to
};

void parseViewBox(const Node* n, SvgImage& img) {
    const std::string* a = attrOf(n, "viewbox", "viewBox");
    if (!a) return;
    Numbers in(*a);
    float v[4];
    for (float& x : v)
        if (!in.number(x)) return;
    if (v[2] <= 0 || v[3] <= 0) return;  // a negative or zero size turns the viewBox off
    img.hasViewBox = true;
    std::copy(v, v + 4, img.vb);
    if (const std::string* p = attrOf(n, "preserveaspectratio", "preserveAspectRatio")) {
        std::string s = lower(*p);
        if (s.find("none") != std::string::npos) img.stretch = true;
        if (s.find("xmin") != std::string::npos) img.alignX = 0;
        if (s.find("xmax") != std::string::npos) img.alignX = 2;
        if (s.find("ymin") != std::string::npos) img.alignY = 0;
        if (s.find("ymax") != std::string::npos) img.alignY = 2;
        img.slice = s.find("slice") != std::string::npos;
    }
}

// How a viewBox is fitted into a box of the given size (SVG 2, section 8.2).
Matrix viewBoxMatrix(const SvgImage& img, float w, float h) {
    if (!img.hasViewBox) return kIdentity;
    float sx = w / img.vb[2], sy = h / img.vb[3];
    if (!img.stretch) sx = sy = img.slice ? std::max(sx, sy) : std::min(sx, sy);
    float tx = -img.vb[0] * sx, ty = -img.vb[1] * sy;
    float freeX = w - img.vb[2] * sx, freeY = h - img.vb[3] * sy;
    if (!img.stretch) {
        tx += img.alignX == 1 ? freeX / 2 : img.alignX == 2 ? freeX : 0;
        ty += img.alignY == 1 ? freeY / 2 : img.alignY == 2 ? freeY : 0;
    }
    return {sx, 0, 0, sy, tx, ty};
}

const Node* byId(const Node* n, const std::string& id, int depth = 0) {
    if (n->type == Node::T::Element && n->id == id) return n;
    if (depth > 200) return nullptr;
    for (auto& k : n->kids)
        if (const Node* f = byId(k.get(), id, depth + 1)) return f;
    return nullptr;
}

bool samePaint(const Paint& a, const Paint& b) {
    return a.k == b.k && (a.k != Paint::Rgb || (a.c.r == b.c.r && a.c.g == b.c.g && a.c.b == b.c.b && a.c.a == b.c.a));
}

struct Builder {
    const Document* doc;
    std::vector<SvgShape>& shapes;
    const std::unordered_map<const Node*, int>* imgNode = nullptr;
    int uses = 0;
    // While drawing what a use element refers to: the use element's style, and the style the referenced element's
    // content inherited from where it really is. The content of a use inherits from the use (SVG 2, 5.6.3); this
    // engine styles the referenced elements in place, so a paint equal to the one inherited there is taken as
    // inherited and replaced by the use element's.
    const Style* useStyle = nullptr;
    const Style* placeStyle = nullptr;
    const Node* useNode = nullptr;  // the outermost use element being drawn through
    std::vector<std::pair<const Node*, std::array<float, 6>>> frames;
    std::vector<SvgFiltered> filtered;
    int inFilter = 0;  // (inside an element drawn through its filter)

    void paintOf(const Node* n, SvgShape& s) {
        const Style* st = n->style.get();
        if (!st) return;
        Paint fill = st->fill, stroke = st->stroke;
        if (useStyle && placeStyle) {
            if (samePaint(fill, placeStyle->fill)) fill = useStyle->fill;
            if (samePaint(stroke, placeStyle->stroke)) stroke = useStyle->stroke;
        }
        const Style& colorFrom = useStyle && fill.k == Paint::Current && st->color.r == placeStyle->color.r ? *useStyle : *st;
        auto resolve = [&](const Paint& p, Color& out, float opacity) {
            if (p.k == Paint::None) return false;
            out = p.k == Paint::Current ? colorFrom.color : p.c;
            out.a *= opacity * st->alpha;
            return out.a > 0;
        };
        s.fill = resolve(fill, s.fillColor, st->fillOpacity);
        s.stroke = resolve(stroke, s.strokeColor, st->strokeOpacity);
        s.strokeWidth = st->strokeWidth.resolve(100);
        if (s.strokeWidth <= 0) s.stroke = false;
        s.evenOdd = st->fillEvenOdd;
    }

    void shape(const Node* n, const Matrix& m, const Viewport& vp) {
        SvgShape s;
        const std::string& name = n->name;
        auto px = [&](const char* a, bool horizontal) { return lengthAttr(n, a, horizontal ? vp.w : vp.h); };
        auto arcTo = [&](float rx, float ry, float x, float y) {
            s.ops.push_back(SvgShape::Arc);
            s.args.insert(s.args.end(), {rx, ry, 0, 0, 1, x, y});
        };
        auto moveTo = [&](float x, float y, SvgShape::Op op = SvgShape::Move) {
            s.ops.push_back(op);
            s.args.insert(s.args.end(), {x, y});
        };
        if (name == "path") {
            if (const std::string* d = n->attr("d")) parsePath(*d, s);
        } else if (name == "rect") {
            float x = px("x", true), y = px("y", false), w = px("width", true), h = px("height", false);
            if (w <= 0 || h <= 0) return;
            bool hasRx = n->attr("rx"), hasRy = n->attr("ry");
            float rx = px("rx", true), ry = px("ry", false);
            if (!hasRx) rx = ry;
            if (!hasRy) ry = rx;
            rx = std::clamp(rx, 0.f, w / 2), ry = std::clamp(ry, 0.f, h / 2);
            if (rx > 0 && ry > 0) {
                moveTo(x + rx, y);
                moveTo(x + w - rx, y, SvgShape::Line);
                arcTo(rx, ry, x + w, y + ry);
                moveTo(x + w, y + h - ry, SvgShape::Line);
                arcTo(rx, ry, x + w - rx, y + h);
                moveTo(x + rx, y + h, SvgShape::Line);
                arcTo(rx, ry, x, y + h - ry);
                moveTo(x, y + ry, SvgShape::Line);
                arcTo(rx, ry, x + rx, y);
            } else {
                moveTo(x, y);
                moveTo(x + w, y, SvgShape::Line);
                moveTo(x + w, y + h, SvgShape::Line);
                moveTo(x, y + h, SvgShape::Line);
            }
            s.ops.push_back(SvgShape::Close);
        } else if (name == "circle" || name == "ellipse") {
            float cx = px("cx", true), cy = px("cy", false), rx, ry;
            if (name == "circle") rx = ry = lengthAttr(n, "r", std::sqrt((vp.w * vp.w + vp.h * vp.h) / 2));
            else rx = px("rx", true), ry = px("ry", false);
            if (rx <= 0 || ry <= 0) return;
            moveTo(cx + rx, cy);
            arcTo(rx, ry, cx - rx, cy);
            arcTo(rx, ry, cx + rx, cy);
            s.ops.push_back(SvgShape::Close);
        } else if (name == "line") {
            moveTo(px("x1", true), px("y1", false));
            moveTo(px("x2", true), px("y2", false), SvgShape::Line);
        } else if (name == "polyline" || name == "polygon") {
            const std::string* pts = n->attr("points");
            if (!pts) return;
            Numbers in(*pts);
            float x, y;
            bool first = true;
            while (in.number(x) && in.number(y)) {
                moveTo(x, y, first ? SvgShape::Move : SvgShape::Line);
                first = false;
            }
            if (first) return;
            if (name == "polygon") s.ops.push_back(SvgShape::Close);
        }
        if (s.ops.empty()) return;
        paintOf(n, s);
        if (!s.fill && !s.stroke) return;
        std::copy(m.begin(), m.end(), s.m);
        s.node = useNode ? useNode : n;
        shapes.push_back(std::move(s));
    }

    void children(const Node* n, const Matrix& m, const Viewport& vp, int depth) {
        for (auto& k : n->kids) element(k.get(), m, vp, depth + 1);
    }

    void element(const Node* n, const Matrix& outer, const Viewport& vp, int depth) {
        if (n->type != Node::T::Element || depth > 64 || shapes.size() > 20000) return;
        const Style* st = n->style.get();
        if (st && st->display == Display::None) return;
        Matrix m = multiply(outer, transformAttr(n));
        if (!useNode) frames.push_back({n, m});
        // an element with a filter is drawn through it, with all it holds (Filter Effects 1, 5)
        bool filter = st && st->filter && !inFilter;
        size_t start = shapes.size();
        inFilter += filter;
        content(n, outer, m, vp, depth);
        inFilter -= filter;
        if (filter && shapes.size() > start) filtered.push_back({n, start, shapes.size() - start, m, nullptr});
    }

    // What an element draws, `m` its matrix (`outer` with its transform)
    void content(const Node* n, const Matrix& outer, const Matrix& m, const Viewport& vp, int depth) {
        const std::string& name = n->name;
        if (name == "g" || name == "a" || name == "switch") {
            children(n, m, vp, depth);
        } else if (name == "svg") {  // a nested viewport, placed at x y and sized by width and height
            SvgImage inner;
            parseViewBox(n, inner);
            Viewport v{lengthAttr(n, "width", vp.w, vp.w), lengthAttr(n, "height", vp.h, vp.h)};
            Matrix place{1, 0, 0, 1, lengthAttr(n, "x", vp.w), lengthAttr(n, "y", vp.h)};
            Viewport content = inner.hasViewBox ? Viewport{inner.vb[2], inner.vb[3]} : v;
            children(n, multiply(multiply(outer, place), viewBoxMatrix(inner, v.w, v.h)), content, depth);
        } else if (name == "use") {
            const std::string* href = attrOf(n, "href", "xlink:href");
            if (!href || href->empty() || (*href)[0] != '#' || ++uses > 2000 || !doc || !doc->root) return;
            const Node* target = byId(doc->root.get(), href->substr(1));
            if (!target || target == n) return;
            Matrix at = multiply(m, Matrix{1, 0, 0, 1, lengthAttr(n, "x", vp.w), lengthAttr(n, "y", vp.h)});
            const Style* outerUse = useStyle;
            const Style* outerPlace = placeStyle;
            useStyle = n->style.get();
            placeStyle = target->parent && target->parent->style ? target->parent->style.get() : nullptr;
            const Node* outerNode = useNode;
            if (!useNode) useNode = n;
            if (target->name == "symbol") {
                SvgImage inner;
                parseViewBox(target, inner);
                Viewport v{lengthAttr(n, "width", vp.w, vp.w), lengthAttr(n, "height", vp.h, vp.h)};
                Viewport content = inner.hasViewBox ? Viewport{inner.vb[2], inner.vb[3]} : v;
                children(target, multiply(at, viewBoxMatrix(inner, v.w, v.h)), content, depth);
            } else {
                element(target, at, vp, depth);
            }
            useStyle = outerUse;
            placeStyle = outerPlace;
            useNode = outerNode;
        } else if (name == "text") {
            text(n, m, vp);
        } else if (name == "image") {
            image(n, m, vp);
        } else {
            shape(n, m, vp);
        }
    }

    // A text element (SVG 2, 11): its characters, white space collapsed as `white-space: normal` has it, in runs of
    // one element each (the text's, or a tspan's), each in its element's font and fill, laid out one after another from
    // the current text position, which x and y (their first values) set and dx and dy move. A run that x or y places
    // starts a chunk, which text-anchor moves by its length; dominant-baseline puts the baseline about y.
    void text(const Node* t, const Matrix& m, const Viewport& vp) {
        TextSystem* ts = TextSystem::inst;
        if (!ts) return;
        float cx = 0, cy = 0;
        bool space = true;   // (the last character kept was a space, or there was none: a space is dropped)
        size_t chunk = shapes.size();
        auto first = [&](const Node* n, const char* a, float of, float& out) {  // (a list's first value)
            if (!n->attr(a)) return false;
            out = lengthAttr(n, a, of);
            return true;
        };
        auto anchorChunk = [&]() {  // the runs since `chunk`, moved by text-anchor
            if (chunk >= shapes.size()) return;
            float x0 = shapes[chunk].box[0], x1 = shapes.back().box[2];
            const Style* st = shapes[chunk].node ? shapes[chunk].node->style.get() : nullptr;
            const std::string& a = st ? *style_keyword(*st, "text-anchor") : std::string();
            float by = a == "middle" ? (x1 - x0) / 2 : a == "end" ? x1 - x0 : 0;
            for (size_t i = chunk; i < shapes.size(); ++i) shapes[i].tx -= by, shapes[i].box[0] -= by, shapes[i].box[2] -= by;
            chunk = shapes.size();
        };
        std::function<void(const Node*)> run = [&](const Node* e) {
            float v;
            bool placed = false;
            if (first(e, "x", vp.w, v)) cx = v, placed = true;
            if (first(e, "y", vp.h, v)) cy = v, placed = true;
            if (placed && e != t) anchorChunk();
            if (first(e, "dx", vp.w, v)) cx += v;
            if (first(e, "dy", vp.h, v)) cy += v;
            if (e != t) frames.push_back({e, m});
            for (auto& k : e->kids) {
                if (k->type == Node::T::Element) {
                    if (k->name == "tspan" && !(k->style && k->style->display == Display::None)) run(k.get());
                    continue;
                }
                if (k->type != Node::T::Text) continue;
                std::wstring s;
                for (wchar_t ch : widen(k->text)) {
                    bool sp = ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r';
                    if (sp && space) continue;
                    s += sp ? L' ' : ch;
                    space = sp;
                }
                const Style* st = e->style.get();
                if (s.empty() || !st) continue;
                SvgShape sh;
                sh.text = ts->layout(*st, s, st->underline, st->strike);
                if (!sh.text) continue;
                paintOf(e, sh);
                if (!sh.fill) sh.fillColor.a = 0;
                DWRITE_TEXT_METRICS tm{};
                DWRITE_LINE_METRICS lm{};
                UINT32 lines = 0;
                sh.text->GetMetrics(&tm);
                sh.text->GetLineMetrics(&lm, 1, &lines);
                float asc, desc;
                ts->metrics(*st, asc, desc);
                sh.baseline = lm.baseline;
                const std::string& db = *style_keyword(*st, "dominant-baseline");
                float shift = db == "middle" ? ts->xHeight(*st) / 2 : db == "central" ? (asc - desc) / 2 : db == "hanging" ? asc * 0.8f
                            : db == "text-top" ? asc : db == "mathematical" ? asc * 0.5f : db == "text-bottom" || db == "ideographic" ? -desc : 0;
                sh.tx = cx, sh.ty = cy + shift;
                float w = tm.widthIncludingTrailingWhitespace;
                sh.box[0] = cx, sh.box[1] = sh.ty - asc, sh.box[2] = cx + w, sh.box[3] = sh.ty + desc;
                std::copy(m.begin(), m.end(), sh.m);
                sh.node = useNode ? useNode : e;
                sh.stroke = false;
                sh.chars = (uint32_t)s.size();
                cx += w;
                shapes.push_back(std::move(sh));
            }
        };
        run(t);
        if (shapes.size() > chunk && space) {  // (a space at the end of the text is dropped)
            SvgShape& last = shapes.back();
            DWRITE_TEXT_METRICS tm{};
            last.text->GetMetrics(&tm);
            if (tm.widthIncludingTrailingWhitespace > tm.width) last.box[2] -= tm.widthIncludingTrailingWhitespace - tm.width;
            if (last.chars) --last.chars;
        }
        anchorChunk();
    }

    // An image element (SVG 2, 12.3): its picture fitted into x y width height as its preserveAspectRatio says (a
    // missing width or height, auto: from the picture's own size, which layout fills in)
    void image(const Node* n, const Matrix& m, const Viewport& vp) {
        if (!imgNode) return;
        auto it = imgNode->find(n);
        if (it == imgNode->end()) return;
        SvgShape sh;
        sh.img = it->second;
        float x = lengthAttr(n, "x", vp.w), y = lengthAttr(n, "y", vp.h), w = lengthAttr(n, "width", vp.w, -1), h = lengthAttr(n, "height", vp.h, -1);
        if (w == 0 || h == 0) return;  // (a zero size draws nothing)
        sh.box[0] = x, sh.box[1] = y, sh.box[2] = x + std::max(0.f, w), sh.box[3] = y + std::max(0.f, h);
        if (const std::string* p = attrOf(n, "preserveaspectratio", "preserveAspectRatio")) {
            std::string s = lower(*p);
            sh.stretch = s.find("none") != std::string::npos;
            sh.alignX = s.find("xmin") != std::string::npos ? 0 : s.find("xmax") != std::string::npos ? 2 : 1;
            sh.alignY = s.find("ymin") != std::string::npos ? 0 : s.find("ymax") != std::string::npos ? 2 : 1;
            sh.slice = s.find("slice") != std::string::npos;
        }
        std::copy(m.begin(), m.end(), sh.m);
        sh.node = useNode ? useNode : n;
        sh.fill = sh.stroke = false;
        shapes.push_back(std::move(sh));
    }
};

}  // namespace

void svg_path_data(const std::string& d, SvgShape& out) { parsePath(d, out); }

float svg_aspect(const Node* svg) {
    SvgImage img;
    parseViewBox(svg, img);
    return img.hasViewBox ? img.vb[2] / img.vb[3] : 0;
}

SvgImage svg_build(const Node* svg, const Document* doc, std::vector<SvgShape>& shapes, const std::unordered_map<const Node*, int>* imgNode) {
    SvgImage img;
    parseViewBox(svg, img);
    img.first = shapes.size();
    Builder b{doc, shapes, imgNode};
    Viewport vp;
    if (img.hasViewBox) vp = {img.vb[2], img.vb[3]};
    b.children(svg, kIdentity, vp, 0);
    img.count = shapes.size() - img.first;
    img.frames = std::move(b.frames);
    img.filtered = std::move(b.filtered);
    img.frames.insert(img.frames.begin(), {svg, kIdentity});
    return img;
}

SvgImage svg_build_element(const Node* e, const Document* doc, std::vector<SvgShape>& shapes, const std::unordered_map<const Node*, int>* imgNode) {
    SvgImage img;
    img.first = shapes.size();
    Builder b{doc, shapes, imgNode};
    b.element(e, kIdentity, Viewport{}, 0);
    img.count = shapes.size() - img.first;
    img.filtered = std::move(b.filtered);
    return img;
}

namespace {
// The bounding box of a shape's outline in its own coordinates: x0 y0 x1 y1. Curves are bounded by their control
// points; an elliptical arc without rotation by the extremes its sweep passes, a rotated one by its whole ellipse.
bool outlineBox(const SvgShape& s, float out[4]) {
    if (s.text || s.img >= 0) {  // (text and images: the box they cover)
        std::copy(s.box, s.box + 4, out);
        return out[2] >= out[0] && out[3] >= out[1];
    }
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, cx = 0, cy = 0;
    auto add = [&](float x, float y) {
        x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    };
    size_t a = 0;
    for (SvgShape::Op op : s.ops) {
        const float* v = s.args.data() + a;
        switch (op) {
            case SvgShape::Move:
            case SvgShape::Line: add(v[0], v[1]), cx = v[0], cy = v[1], a += 2; break;
            case SvgShape::Cubic: add(v[0], v[1]), add(v[2], v[3]), add(v[4], v[5]), cx = v[4], cy = v[5], a += 6; break;
            case SvgShape::Quad: add(v[0], v[1]), add(v[2], v[3]), cx = v[2], cy = v[3], a += 4; break;
            case SvgShape::Arc: {
                float rx = std::fabs(v[0]), ry = std::fabs(v[1]), phi = v[2] * 3.14159265f / 180, x = v[5], y = v[6];
                add(x, y);
                if (rx > 0 && ry > 0) {
                    // the centre (SVG 2, B.2.4), radii scaled up when too small for the endpoints
                    float c = std::cos(phi), sn = std::sin(phi), dx = (cx - x) / 2, dy = (cy - y) / 2;
                    float x1p = c * dx + sn * dy, y1p = -sn * dx + c * dy;
                    float lambda = x1p * x1p / (rx * rx) + y1p * y1p / (ry * ry);
                    if (lambda > 1) rx *= std::sqrt(lambda), ry *= std::sqrt(lambda);
                    float num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p, den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
                    float k = den > 0 ? std::sqrt(std::max(0.f, num / den)) : 0;
                    if ((v[3] != 0) == (v[4] != 0)) k = -k;
                    float cxp = k * rx * y1p / ry, cyp = -k * ry * x1p / rx;
                    float ccx = c * cxp - sn * cyp + (cx + x) / 2, ccy = sn * cxp + c * cyp + (cy + y) / 2;
                    if (std::fabs(phi) > 1e-4f) {
                        float hw = std::sqrt(rx * rx * c * c + ry * ry * sn * sn), hh = std::sqrt(rx * rx * sn * sn + ry * ry * c * c);
                        add(ccx - hw, ccy - hh), add(ccx + hw, ccy + hh);
                    } else {
                        float t0 = std::atan2((cy - ccy) / ry, (cx - ccx) / rx), t1 = std::atan2((y - ccy) / ry, (x - ccx) / rx);
                        bool sweep = v[4] != 0;
                        for (int q = 0; q < 4; ++q) {  // the extremes at 0, 90, 180 and 270 degrees, where the sweep passes them
                            float t = q * 3.14159265f / 2, from = sweep ? t0 : t1, to = sweep ? t1 : t0;
                            float span = std::fmod(to - from + 4 * 3.14159265f, 2 * 3.14159265f), at = std::fmod(t - from + 4 * 3.14159265f, 2 * 3.14159265f);
                            if (at <= span) add(ccx + rx * std::cos(t), ccy + ry * std::sin(t));
                        }
                    }
                }
                cx = x, cy = y, a += 7;
                break;
            }
            case SvgShape::Close: break;
        }
    }
    if (x1 < x0 || y1 < y0) return false;
    out[0] = x0, out[1] = y0, out[2] = x1, out[3] = y1;
    return true;
}
// A box through a matrix: the box around its four corners
void mapBox(const float* m, const float in[4], float out[4]) {
    float xs[4] = {in[0], in[2], in[0], in[2]}, ys[4] = {in[1], in[1], in[3], in[3]};
    out[0] = out[1] = 1e30f, out[2] = out[3] = -1e30f;
    for (int i = 0; i < 4; ++i) {
        float x = m[0] * xs[i] + m[2] * ys[i] + m[4], y = m[1] * xs[i] + m[3] * ys[i] + m[5];
        out[0] = std::min(out[0], x), out[1] = std::min(out[1], y), out[2] = std::max(out[2], x), out[3] = std::max(out[3], y);
    }
}
}  // namespace

void svg_element_boxes(const SvgImage& img, const std::vector<SvgShape>& shapes, float x, float y, float w, float h,
                       const std::function<void(const Node*, float, float, float, float)>& each) {
    if (w <= 0 || h <= 0) return;
    Matrix fit = viewBoxMatrix(img, w, h);
    fit[4] += x, fit[5] += y;
    for (size_t i = img.first; i < img.first + img.count && i < shapes.size(); ++i) {
        const SvgShape& s = shapes[i];
        float local[4], page[4];
        if (!s.node || !outlineBox(s, local)) continue;
        Matrix m;
        std::copy(s.m, s.m + 6, m.begin());
        mapBox(multiply(fit, m).data(), local, page);
        each(s.node, page[0], page[1], page[2] - page[0], page[3] - page[1]);
    }
}

bool svg_bbox(const SvgImage& img, const std::vector<SvgShape>& shapes, const Node* e, float out[4]) {
    const Matrix* frame = nullptr;
    for (auto& [node, m] : img.frames)
        if (node == e) frame = &m;
    if (!frame) return false;
    const Matrix& f = *frame;
    float det = f[0] * f[3] - f[1] * f[2];
    if (std::fabs(det) < 1e-12f) return false;
    Matrix inv{f[3] / det, -f[1] / det, -f[2] / det, f[0] / det, (f[2] * f[5] - f[3] * f[4]) / det, (f[1] * f[4] - f[0] * f[5]) / det};
    float box[4] = {1e30f, 1e30f, -1e30f, -1e30f};
    for (size_t i = img.first; i < img.first + img.count && i < shapes.size(); ++i) {
        const SvgShape& s = shapes[i];
        bool inside = false;
        for (const Node* n = s.node; n && !inside; n = n->parent) inside = n == e;
        float local[4], mine[4];
        if (!inside || !outlineBox(s, local)) continue;
        Matrix m;
        std::copy(s.m, s.m + 6, m.begin());
        mapBox(multiply(inv, m).data(), local, mine);
        box[0] = std::min(box[0], mine[0]), box[1] = std::min(box[1], mine[1]), box[2] = std::max(box[2], mine[2]), box[3] = std::max(box[3], mine[3]);
    }
    if (box[2] < box[0]) {
        out[0] = out[1] = out[2] = out[3] = 0;  // an element that draws nothing has an empty box at its origin
        return true;
    }
    out[0] = box[0], out[1] = box[1], out[2] = box[2] - box[0], out[3] = box[3] - box[1];
    return true;
}

Microsoft::WRL::ComPtr<ID2D1PathGeometry> svg_outline_geometry(ID2D1Factory* factory, const std::vector<SvgShape::Op>& ops, const std::vector<float>& args,
                                                               bool evenOdd) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return nullptr;
    sink->SetFillMode(evenOdd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
    bool open = false;
    size_t a = 0;
    for (SvgShape::Op op : ops) {
        const float* v = args.data() + a;
        switch (op) {
            case SvgShape::Move:
                if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->BeginFigure(D2D1::Point2F(v[0], v[1]), D2D1_FIGURE_BEGIN_FILLED);
                open = true;
                a += 2;
                break;
            case SvgShape::Line:
                if (open) sink->AddLine(D2D1::Point2F(v[0], v[1]));
                a += 2;
                break;
            case SvgShape::Cubic:
                if (open) sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(v[0], v[1]), D2D1::Point2F(v[2], v[3]), D2D1::Point2F(v[4], v[5])));
                a += 6;
                break;
            case SvgShape::Quad:
                if (open) sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(v[0], v[1]), D2D1::Point2F(v[2], v[3])));
                a += 4;
                break;
            case SvgShape::Arc:
                if (open)
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(v[5], v[6]), D2D1::SizeF(v[0], v[1]), v[2],
                                                  v[4] != 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                                  v[3] != 0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                a += 7;
                break;
            case SvgShape::Close:
                if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                open = false;
                break;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    return SUCCEEDED(sink->Close()) ? g : nullptr;
}

bool svg_text_extent(const SvgImage& img, const std::vector<SvgShape>& shapes, const Node* e, uint32_t from, uint32_t count, float& advance,
                     uint32_t& chars) {
    bool any = false;
    advance = 0, chars = 0;
    uint64_t end = count == UINT32_MAX ? UINT64_MAX : (uint64_t)from + count;
    for (size_t i = img.first; i < img.first + img.count && i < shapes.size(); ++i) {
        const SvgShape& s = shapes[i];
        bool inside = false;
        for (const Node* n = s.node; n && !inside; n = n->parent) inside = n == e;
        if (!inside || !s.text) continue;
        any = true;
        uint64_t a = std::max<uint64_t>(from, chars), b = std::min<uint64_t>(end, (uint64_t)chars + s.chars);
        if (a < b) {  // (the part of this run asked for: from where its first character starts to where its last ends)
            auto at = [&](uint64_t k) {
                if (k - chars >= s.chars) return s.box[2] - s.box[0];
                float x = 0, y = 0;
                DWRITE_HIT_TEST_METRICS m{};
                s.text->HitTestTextPosition((UINT32)(k - chars), FALSE, &x, &y, &m);
                return x;
            };
            advance += at(b) - at(a);
        }
        chars += s.chars;
    }
    return any;
}

namespace {
// The outlines of the glyphs a text layout draws, as path ops (Move, Line, Cubic, Close) from its top left corner:
// DirectWrite hands each glyph run to the renderer, whose font face draws its outline into the sink
struct GlyphOutlines : IDWriteTextRenderer, ID2D1SimplifiedGeometrySink {
    std::vector<SvgShape::Op>& ops;
    std::vector<float>& args;
    float ox = 0, oy = 0;  // (the glyph run's baseline origin)
    GlyphOutlines(std::vector<SvgShape::Op>& o, std::vector<float>& a) : ops(o), args(a) {}
    // IUnknown: held on the stack, never released
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IDWriteTextRenderer) || id == __uuidof(IDWritePixelSnapping)) *out = static_cast<IDWriteTextRenderer*>(this);
        else if (id == __uuidof(ID2D1SimplifiedGeometrySink)) *out = static_cast<ID2D1SimplifiedGeometrySink*>(this);
        else return *out = nullptr, E_NOINTERFACE;
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    // IDWritePixelSnapping
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* no) override { return *no = TRUE, S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override { return *m = DWRITE_MATRIX{1, 0, 0, 1, 0, 0}, S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* p) override { return *p = 1, S_OK; }
    // IDWriteTextRenderer: glyph runs become outlines; underlines and the rest are not part of a clip
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*,
                                           IUnknown*) override {
        ox = x, oy = y;
        return run->fontFace->GetGlyphRunOutline(run->fontEmSize, run->glyphIndices, run->glyphAdvances, run->glyphOffsets, run->glyphCount, run->isSideways,
                                                 run->bidiLevel % 2, this);
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return S_OK; }
    // ID2D1SimplifiedGeometrySink
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override {
        ops.push_back(SvgShape::Move);
        args.insert(args.end(), {ox + p.x, oy + p.y});
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p, UINT32 n) override {
        for (UINT32 k = 0; k < n; ++k) {
            ops.push_back(SvgShape::Line);
            args.insert(args.end(), {ox + p[k].x, oy + p[k].y});
        }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b, UINT32 n) override {
        for (UINT32 k = 0; k < n; ++k) {
            ops.push_back(SvgShape::Cubic);
            args.insert(args.end(), {ox + b[k].point1.x, oy + b[k].point1.y, ox + b[k].point2.x, oy + b[k].point2.y, ox + b[k].point3.x, oy + b[k].point3.y});
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override { ops.push_back(SvgShape::Close); }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
};
}  // namespace

void svg_clip_outlines(const Node* clipPath, const Document* doc, ClipShape& out) {
    std::vector<SvgShape> shapes;
    Builder b{doc, shapes};
    const std::string* units = attrOf(clipPath, "clippathunits", "clipPathUnits");
    out.boxUnits = units && *units == "objectBoundingBox";
    Viewport vp{100, 100};  // (percentages: of a box 100 units square, which in the box's units is the box)
    b.children(clipPath, transformAttr(clipPath), vp, 0);
    for (SvgShape& s : shapes) {
        if (s.text) {  // text: its glyphs' outlines, from where it is drawn (nonzero, as glyphs are filled)
            std::vector<SvgShape::Op> ops;
            std::vector<float> args;
            GlyphOutlines g(ops, args);
            s.text->Draw(nullptr, &g, s.tx, s.ty - s.baseline);
            if (ops.empty()) continue;
            ClipShape::Outline o;
            o.ops.assign(ops.begin(), ops.end());
            o.args = std::move(args);
            std::copy(s.m, s.m + 6, o.m);
            out.outlines.push_back(std::move(o));
            continue;
        }
        if (s.img >= 0 || s.ops.empty()) continue;
        ClipShape::Outline o;
        o.ops.assign(s.ops.begin(), s.ops.end());
        o.args = s.args;
        std::copy(s.m, s.m + 6, o.m);
        const std::string* rule = s.node ? attrOf(s.node, "clip-rule") : nullptr;
        o.evenOdd = rule && *rule == "evenodd";
        out.outlines.push_back(std::move(o));
    }
}

void svg_paint(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const SvgImage& img, std::vector<SvgShape>& shapes, float x, float y,
               float w, float h, const std::function<ID2D1Bitmap*(int)>& picture, const SvgFilterHook& filtered) {
    if (!img.count || w <= 0 || h <= 0) return;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    D2D1_MATRIX_3X2_F around;
    rt->GetTransform(&around);
    Matrix fit = viewBoxMatrix(img, w, h);
    fit[4] += x, fit[5] += y;
    rt->PushAxisAlignedClip(D2D1::RectF(x, y, x + w, y + h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);  // svg:not(:root) clips
    // one shape, `base` the target's transform (as on the page)
    auto drawShape = [&](ID2D1RenderTarget* t, size_t i, const D2D1_MATRIX_3X2_F& base) {
        SvgShape& s = shapes[i];
        if (s.text || s.img >= 0) {
            Matrix m = multiply(fit, Matrix{s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5]});
            t->SetTransform(D2D1::Matrix3x2F(m[0], m[1], m[2], m[3], m[4], m[5]) * *D2D1::Matrix3x2F::ReinterpretBaseType(&base));
            if (s.text) {
                br->SetColor(D2D1::ColorF(s.fillColor.r, s.fillColor.g, s.fillColor.b, s.fillColor.a));
                if (s.fillColor.a > 0) t->DrawTextLayout(D2D1::Point2F(s.tx, s.ty - s.baseline), s.text.Get(), br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            } else if (ID2D1Bitmap* bmp = picture ? picture(s.img) : nullptr) {
                D2D1_SIZE_F size = bmp->GetSize();
                float bx = s.box[0], by = s.box[1], bw = s.box[2] - s.box[0], bh = s.box[3] - s.box[1];
                if (bw <= 0) bw = bh * size.width / std::max(1.f, size.height);  // (a missing width or height: the picture's ratio)
                if (bh <= 0) bh = bw * size.height / std::max(1.f, size.width);
                float sx = bw / size.width, sy = bh / size.height;
                if (!s.stretch) sx = sy = s.slice ? std::max(sx, sy) : std::min(sx, sy);
                float dw = size.width * sx, dh = size.height * sy;
                float dx = bx + (s.alignX == 1 ? (bw - dw) / 2 : s.alignX == 2 ? bw - dw : 0), dy = by + (s.alignY == 1 ? (bh - dh) / 2 : s.alignY == 2 ? bh - dh : 0);
                t->PushAxisAlignedClip(D2D1::RectF(bx, by, bx + bw, by + bh), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                t->DrawBitmap(bmp, D2D1::RectF(dx, dy, dx + dw, dy + dh), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                t->PopAxisAlignedClip();
            }
            return;
        }
        if (!s.geometry) s.geometry = svg_outline_geometry(factory.Get(), s.ops, s.args, s.evenOdd);
        if (!s.geometry) return;
        Matrix m = multiply(fit, Matrix{s.m[0], s.m[1], s.m[2], s.m[3], s.m[4], s.m[5]});
        D2D1::Matrix3x2F local(m[0], m[1], m[2], m[3], m[4], m[5]);
        t->SetTransform(local * *D2D1::Matrix3x2F::ReinterpretBaseType(&base));
        if (s.fill) {
            br->SetColor(D2D1::ColorF(s.fillColor.r, s.fillColor.g, s.fillColor.b, s.fillColor.a));
            t->FillGeometry(s.geometry.Get(), br);
        }
        if (s.stroke) {
            br->SetColor(D2D1::ColorF(s.strokeColor.r, s.strokeColor.g, s.strokeColor.b, s.strokeColor.a));
            t->DrawGeometry(s.geometry.Get(), br, s.strokeWidth);
        }
    };
    size_t end = std::min(img.first + img.count, shapes.size()), next = 0;  // (next: the filtered element to come)
    for (size_t i = img.first; i < end;) {
        while (next < img.filtered.size() && img.filtered[next].first < i) ++next;
        if (filtered && next < img.filtered.size() && img.filtered[next].first == i && img.filtered[next].ops) {
            // an element through its filter: the page boxes of its geometry and of what it paints, and its user space
            const SvgFiltered& f = img.filtered[next];
            size_t to = std::min(end, f.first + f.count);
            float box[4] = {1e30f, 1e30f, -1e30f, -1e30f}, stroke = 0;
            for (size_t k = f.first; k < to; ++k) {
                float b[4];
                if (!outlineBox(shapes[k], b)) continue;
                Matrix m = multiply(fit, Matrix{shapes[k].m[0], shapes[k].m[1], shapes[k].m[2], shapes[k].m[3], shapes[k].m[4], shapes[k].m[5]});
                for (int corner = 0; corner < 4; ++corner) {
                    float cx = b[corner & 1 ? 2 : 0], cy = b[corner & 2 ? 3 : 1];
                    float px = m[0] * cx + m[2] * cy + m[4], py = m[1] * cx + m[3] * cy + m[5];
                    box[0] = std::min(box[0], px), box[1] = std::min(box[1], py), box[2] = std::max(box[2], px), box[3] = std::max(box[3], py);
                }
                if (shapes[k].stroke) stroke = std::max(stroke, shapes[k].strokeWidth * std::sqrt(std::fabs(m[0] * m[3] - m[1] * m[2])));
            }
            Matrix u = multiply(fit, Matrix{f.m[0], f.m[1], f.m[2], f.m[3], f.m[4], f.m[5]});
            if (box[0] <= box[2]) {
                D2D1_RECT_F geometry = D2D1::RectF(box[0], box[1], box[2], box[3]);
                D2D1_RECT_F covers = D2D1::RectF(box[0] - stroke, box[1] - stroke, box[2] + stroke, box[3] + stroke);
                filtered({*f.ops, geometry, covers, u[4], u[5], std::sqrt(std::fabs(u[0] * u[3] - u[1] * u[2])), [&, from = f.first](ID2D1RenderTarget* t) {
                              D2D1_MATRIX_3X2_F base;
                              t->GetTransform(&base);
                              for (size_t k = from; k < to; ++k) drawShape(t, k, base);
                              t->SetTransform(base);
                          }});
            }
            i = to;
            continue;
        }
        drawShape(rt, i++, around);
    }
    rt->SetTransform(around);
    rt->PopAxisAlignedClip();
}

}  // namespace tb
