#pragma once
#include <array>
#include <functional>
#include <tuple>
#include <map>
#include <unordered_map>

#include "common.h"
#include "dom.h"

namespace tb {

// Contents (CSS Display 3, 2.5): the element makes no box; its children's boxes take its place
enum class Display : uint8_t { Inline, Block, ListItem, InlineBlock, None, Table, RowGroup, Row, Cell, Flex, InlineFlex, Grid, InlineGrid, Contents };
// A row group, row or cell: what CSS Display 3 (2.4) calls layout-internal, and blockifies to block
inline bool internal_table(Display d) { return d == Display::RowGroup || d == Display::Row || d == Display::Cell; }

struct MathExpr;
double eval_math(const MathExpr& e, float base);  // a math function's value with percentages of `base`
struct Len {
    enum U : uint8_t { Auto, Px, Pct, None };
    U u = Auto;
    float v = 0;
    float off = 0;  // px offset for calc(% +/- px)
    std::shared_ptr<const MathExpr> expr;  // (Pct) a math function that is more than a percentage and an offset
    float resolve(float base) const {
        if (expr) return (float)eval_math(*expr, base);
        return u == Px ? v : u == Pct ? v * base / 100.f + off : 0.f;
    }
    bool definite() const { return u == Px || u == Pct; }
};

// An element's custom properties (CSS Variables 1): those it sets itself, over those of the nearest ancestor that
// set any, which it shares rather than copies. A long chain is folded into one map.
struct VarMap {
    std::unordered_map<std::string, std::string> own;
    std::shared_ptr<const VarMap> parent;
    int depth = 0;
    const std::string* find(const std::string& name) const {
        for (const VarMap* m = this; m; m = m->parent.get()) {
            auto it = m->own.find(name);
            if (it != m->own.end()) return &it->second;
        }
        return nullptr;
    }
    size_t size() const {  // how many names have a value
        std::unordered_map<std::string, bool> seen;
        for (const VarMap* m = this; m; m = m->parent.get())
            for (auto& kv : m->own) seen.emplace(kv.first, true);
        return seen.size();
    }
    // A map over `under` with these declarations
    static std::shared_ptr<const VarMap> over(std::shared_ptr<const VarMap> under, std::unordered_map<std::string, std::string> set) {
        auto m = std::make_shared<VarMap>();
        m->own = std::move(set);
        if (under && under->depth >= 24) {  // fold the chain, the nearest values winning
            for (const VarMap* u = under.get(); u; u = u->parent.get())
                for (auto& [k, v] : u->own) m->own.emplace(k, v);
        } else if (under) {
            m->parent = std::move(under);
            m->depth = m->parent->depth + 1;
        }
        return m;
    }
};

// Background images (CSS Backgrounds 3, section 2), one entry per layer in each list; a shorter list repeats.
// The colour spaces colours are mixed in (CSS Color 4, 13.3), and the ways a hue can go round (13.6)
enum class MixSpace : uint8_t { Srgb, SrgbLinear, DisplayP3, DisplayP3Linear, A98, ProPhoto, Rec2020, Lab, Oklab, XyzD65, XyzD50, Lch, Oklch, Hsl, Hwb };
enum class HueMethod : uint8_t { Shorter, Longer, Increasing, Decreasing };
// The colour t of the way from a to b, mixed in that space with premultiplied alpha (CSS Color 4, 13)
Color interpolate_color(MixSpace sp, HueMethod hue, const Color& a, const Color& b, double t);
const char* mix_space_name(MixSpace sp);
struct GradientStop {
    Color c;
    Len pos;  // Len::Auto: between the stops around it (CSS Images 3, 3.5.3)
    bool hint = false;  // a transition hint between two stops (CSS Images 4, 3.5.2): only its position counts
};
struct BgImage {  // none, a picture, or a gradient (CSS Images 3, section 3)
    enum K : uint8_t { None, Url, Linear, Radial, Conic } k = None;
    bool repeating = false;
    std::string url;
    float angle = 180;     // linear: degrees clockwise from "to top"; conic: where it starts, clockwise from the top
    uint8_t toCorner = 0;  // linear "to" a side or corner: 1 top, 2 right, 4 bottom, 8 left (0: an angle); a side sets angle too
    bool circle = false;   // radial
    uint8_t extent = 0;    // radial: 0 farthest-corner, 1 closest-side, 2 closest-corner, 3 farthest-side, 4 rx and ry
    Len rx, ry, cx{Len::Pct, 50}, cy{Len::Pct, 50};  // radial and conic: the centre
    std::vector<GradientStop> stops;  // conic: positions as percentages of a turn
    MixSpace space = MixSpace::Srgb;  // where the stops are mixed: as written, else Oklab unless all are legacy sRGB colours
    HueMethod hue = HueMethod::Shorter;
    bool spaceWritten = false;
};
struct BgPos {
    Len x{Len::Pct, 0}, y{Len::Pct, 0};  // a percentage aligns that point of the image with that point of the area
};
struct BgSize {
    uint8_t mode = 0;  // 0 the lengths (Len::Auto: auto), 1 cover, 2 contain
    Len w, h;
};
struct Background {
    std::vector<BgImage> images;  // the first is painted on top
    std::vector<BgPos> pos;
    std::vector<BgSize> size;
    std::vector<uint16_t> repeat;        // low byte x, high byte y: 0 repeat, 1 no-repeat, 2 space, 3 round
    std::vector<uint8_t> origin, clip;   // 0 border-box, 1 padding-box, 2 content-box, 3 text (clip only)
};

// Grid containers (CSS Grid 1, section 7). A track's minimum and maximum sizing functions; fit-content(limit) is
// auto / max-content held to the limit.
struct GridBreadth {
    enum K : uint8_t { Auto, Length, Fr, MinContent, MaxContent } k = Auto;
    Len len;     // Length: a length or a percentage of the grid container's content box
    float fr = 0;
};
struct GridTrack {
    GridBreadth min, max;
    Len fitContent{Len::None, 0};
};
// grid-template-columns or -rows. names holds the names of each line: one more than there are tracks, and one more
// again when a repeat(auto-fill | auto-fit, ...) group stands between line autoAt and line autoAt + 1.
// `subgrid` (CSS Grid 2, 7.2): no tracks, and names the sets of its line-name list, one per line, with the
// repeat(auto-fill, ...) sets (autoNames) to go before names[autoAt].
struct GridTrackList {
    std::vector<GridTrack> tracks;
    std::vector<std::vector<std::string>> names{1};
    int autoAt = -1;
    bool autoFit = false;
    bool subgrid = false;
    std::vector<GridTrack> autoTracks;
    std::vector<std::vector<std::string>> autoNames;
};
// The name sets of a subgrid's `lines` lines from its line-name list (CSS Grid 2, 7.2): repeat(auto-fill) written out
// as often as fits, then cut to as many as there are lines (none past the list)
std::vector<std::vector<std::string>> subgrid_names(const GridTrackList& L, size_t lines);
struct GridArea {
    std::string name;
    int row0, col0, row1, col1;  // lines, from 0; the ends are after the area
};
struct GridTemplate {
    GridTrackList cols, rows;
    std::vector<GridTrack> autoCols{GridTrack{}}, autoRows{GridTrack{}};  // grid-auto-columns and -rows
    std::vector<GridArea> areas;
    int areaRows = 0, areaCols = 0;
    bool flowColumn = false, dense = false;  // grid-auto-flow
};
// One end of a grid item's place (CSS Grid 1, 8.3): auto, a line number, a span, a name, or a name with a number
struct GridLine {
    int line = 0;  // not 0: the nth line, from the end when negative (with `name`: the nth line of that name)
    int span = 0;  // not 0: span that many tracks (or lines of that name)
    std::string name;
    bool isAuto() const { return line == 0 && span == 0 && name.empty(); }
};

// One shadow of box-shadow (CSS Backgrounds 3, 7.1) or text-shadow (CSS Text Decoration 3, 4)
struct Shadow {
    float dx = 0, dy = 0, blur = 0, spread = 0;
    Color c;
    bool currentColor = true;  // no colour given: the element's color
    bool inset = false;
};
using Shadows = std::vector<Shadow>;  // the first is painted on top

// border-radius (CSS Backgrounds 3, 5.1): each corner's horizontal (x) and vertical (y) radius, the corners
// top-left, top-right, bottom-right, bottom-left. A percentage is of the box's width (x) or height (y).
struct Radii {
    Len x[4] = {{Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}}, y[4] = {{Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}};
};
// The radii a box's corners are drawn with, in px (5.5): each resolved against the box, then all of them scaled down
// together until no two on a side overlap
struct CornerRadii {
    float x[4] = {}, y[4] = {};
    bool any() const {
        for (int i = 0; i < 4; ++i)
            if (x[i] > 0 && y[i] > 0) return true;
        return false;
    }
};
CornerRadii used_radii(const Radii& r, float w, float h);
// inset() round (CSS Shapes 1, 3.1.1): the radii resolved against the reference box, fitted to the inset rectangle
CornerRadii used_radii(const Radii& r, float refW, float refH, float w, float h);
// The radii of a curve inside or outside the box's edge (5.3), its sides moved in by t r b l (out where negative): a
// corner's radii shrink or grow by the two sides that meet there, and never below 0. A square corner stays square.
CornerRadii moved_radii(const CornerRadii& r, float t, float rt, float b, float l);

// clip-path: a basic shape (CSS Shapes 1, 3.1) in a reference box (CSS Masking 1, 3.1)
inline constexpr const char* kGeometryBoxes[7] = {"border-box", "padding-box", "content-box", "margin-box", "fill-box", "stroke-box", "view-box"};
struct ClipShape {
    enum K : uint8_t { Inset, Circle, Ellipse, Polygon, Url } k = Inset;
    Len len[4];               // inset: top right bottom left; circle: the radius in len[0]; ellipse: rx, ry
    uint8_t radiusKw[2] = {}; // circle and ellipse: 0 a length, 1 closest-side, 2 farthest-side
    Len cx{Len::Pct, 50}, cy{Len::Pct, 50};
    std::shared_ptr<const Radii> round;  // inset: its corners' radii (null: square)
    std::vector<std::pair<Len, Len>> points;  // polygon
    bool evenOdd = false;
    bool at = false;          // circle and ellipse: their centre was given (it is serialized only then)
    // the reference box: 0 border-box, 1 padding-box, 2 content-box, 3 margin-box, 4 fill-box, 5 stroke-box, 6 view-box;
    // boxOnly: given with no shape, when the box itself clips
    uint8_t box = 0;
    bool boxOnly = false;
    // Url: the reference to a clipPath element, and once layout has found it, the outlines of the shapes in it (CSS
    // Masking 1, 6), each with its matrix to the clip's user space: the border box's, in its units when boxUnits
    // (clipPathUnits objectBoundingBox). Ops and args are as SvgShape has them.
    std::string ref;
    struct Outline {
        std::vector<uint8_t> ops;
        std::vector<float> args;
        float m[6] = {1, 0, 0, 1, 0, 0};
        bool evenOdd = false;
    };
    std::vector<Outline> outlines;
    bool boxUnits = false;
};

// An SVG paint (SVG 2, section 13.2): none, a colour, or currentcolor, the element's own `color`.
struct Paint {
    enum K : uint8_t { None, Rgb, Current } k = None;
    Color c{0, 0, 0, 1};
};

// A 4x4 matrix with its entries listed as matrix3d() lists them, column by column (CSS Transforms 2, 12): a point
// (x, y, z) goes to (m0 x + m4 y + m8 z + m12, m1 x + m5 y + m9 z + m13, m2 x + m6 y + m10 z + m14), divided by
// m3 x + m7 y + m11 z + m15. matrix(a, b, c, d, e, f) is m0 m1 m4 m5 m12 m13.
struct Matrix4 {
    double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Matrix4 operator*(const Matrix4& b) const;  // b applied first, then this: (A * B) p = A (B p)
    static Matrix4 translation(double x, double y, double z = 0);
    // a matrix that matrix() can say (CSS Transforms 2, 12): nothing in or out of z, no perspective
    bool is2d() const;
    // the plane z = 0 through the matrix as an affine map a b c d e f, when it is one: nothing of x or y goes into the
    // perspective divisor, which is above 0 (its points in front of the viewer)
    bool affine(double out[6]) const;
};

// One function of a transform list (CSS Transforms 1, 7.1; CSS Transforms 2, 13), or one of the translate, rotate and
// scale properties (CSS Transforms 2, 5). Translations keep their lengths, because a percentage is of the element's own
// border box and that is known only after layout; the others keep the arguments they were given, which animations
// interpolate.
struct TransformFn {
    enum K : uint8_t { Matrix, Translate, Scale, Rotate, Skew, Perspective } k = Matrix;
    Matrix4 m;                              // Matrix: matrix() or matrix3d()
    Len tx{Len::Px, 0}, ty{Len::Px, 0};     // Translate, with tz in px
    float tz = 0;
    // Scale: x y z; Rotate: the axis x y z and the angle; Skew: the angles x y; Perspective: the depth x in px, below 0
    // for none. Angles in degrees.
    float x = 1, y = 1, z = 1, angle = 0;
    // the identity of a kind, which animations put in for a function one side does not have
    static TransformFn identity(K k);
    Matrix4 matrix(float width, float height) const;  // a percentage of the box's width and height
};
using TransformList = std::vector<TransformFn>;
// The functions of a list one after another, for a box of the given size
Matrix4 transform_matrix(const TransformList& list, float width, float height);

struct Keyframes;
// animation-* and transition-* as lists (CSS Animations 1, 3; CSS Transitions 1, 2), each property's list on its own:
// styling makes them into one animation or transition per name, repeating the shorter lists
struct AnimLists {
    std::vector<std::string> names, durations, delays, iterations, directions, fills, states, timings;
};
struct TransitionLists {
    std::vector<std::string> properties, durations, delays, timings;
};
struct AnimationDecl;
struct TransitionDecl;
// The inherited properties that ::first-line can set (CSS Pseudo 4, 2.1.3), as bits of Style::ownLine
enum LineProp : uint16_t {
    LP_Color = 1, LP_Family = 2, LP_Size = 4, LP_Weight = 8, LP_Italic = 16, LP_LineHeight = 32, LP_LetterSpacing = 64,
    LP_WordSpacing = 128, LP_Transform = 256, LP_Shadow = 512,
};
// One function of a filter (Filter Effects 1, 5 and 12), with its arguments as computed
// An SVG filter (Filter Effects 1, 9-15), as its <filter> element gives it: its region (filterUnits userSpaceOnUse:
// regionUser), the units of its primitives' lengths (primitiveUnits objectBoundingBox: primitivesBox), the colour
// space they work in (color-interpolation-filters: linear unless sRGB), and its primitives in order, each its
// element's name with its attributes (presentation attributes and its style attribute's declarations of them too)
// and its children (feMergeNode, feFuncR ...)
struct SvgFilterPrimitive {
    std::string type;
    std::unordered_map<std::string, std::string> attrs;
    std::vector<SvgFilterPrimitive> kids;
    int img = -1;  // feImage: the picture its href names, by its place in the page's pictures (-1: none, or not here yet)
    int svg = -1;  // feImage: the element its href refers to, drawn, by its place in the layout's svgs (-1: none)
    std::string attr(const char* name, const char* def = "") const {
        auto it = attrs.find(name);
        return it == attrs.end() ? def : it->second;
    }
};
struct SvgFilter {
    bool regionUser = false, primitivesBox = false, linear = true;
    std::string x = "-10%", y = "-10%", w = "120%", h = "120%";
    std::vector<SvgFilterPrimitive> prims;
};
struct FilterOp {
    enum class Kind : uint8_t { Color, Blur, Drop, Url };
    Kind kind = Kind::Color;
    std::string name;         // Color: the function (grayscale, hue-rotate, ...); Url: the reference (a style sheet's absolute)
    float amount = 1;         // Color: its amount, a number (hue-rotate: degrees)
    // Color: the function as a 4 by 5 matrix, row by row (R' = m0 R + m1 G + m2 B + m3 A + m4 and so on), for
    // non-premultiplied sRGB
    std::array<float, 20> m{};
    float dx = 0, dy = 0;     // Drop: the offset
    float blur = 0;           // Blur: the standard deviation; Drop: the blur radius (twice the deviation)
    Color c{0, 0, 0, -1};     // Drop: the colour (alpha < 0: currentcolor)
    std::shared_ptr<const SvgFilter> svg;  // Url, once layout has found the <filter> element it refers to
};
using FilterOps = std::vector<FilterOp>;
struct Style;
// The style of an element's pseudo-element (Compound::pseudoElement's kinds) that no rule styles: what it inherits,
// and its kind's display (inline; a ::placeholder block, a ::marker inline-block, as other browsers compute them)
std::unique_ptr<Style> pseudo_style_without_rules(const Style& parent, uint8_t kind);
// The line styles of border-style and outline-style (CSS Backgrounds 3, 3.2; CSS UI 4, 4.3), as Style keeps them;
// auto is outline-style's only. kLineStyles has their keywords, by value.
enum LineStyle : uint8_t { LS_None, LS_Solid, LS_Dashed, LS_Dotted, LS_Double, LS_Groove, LS_Ridge, LS_Inset, LS_Outset, LS_Hidden, LS_Auto };
inline constexpr const char* kLineStyles[LS_Auto + 1] = {"none", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset", "hidden", "auto"};
struct Style {
    Display display = Display::Inline;
    // which of the LineProp properties the element's own rules set (not to inherit or unset): what it keeps on a
    // first line, where it takes the others from the line (not inherited)
    uint16_t ownLine = 0;
    // ::selection (CSS Pseudo 4, 3): its color and background-color (alpha < 0: not given), and whether its rules
    // gave either, here or on an ancestor (highlight inheritance, 3.5): then what is not given is the text's own
    // colour and no background; else the selection is drawn in the system's Highlight colours
    Color selColor{0, 0, 0, -1}, selBg{0, 0, 0, -1};
    // ::highlight(name) (CSS Pseudo 4, 3.1; CSS Custom Highlight API 1): by name, the colour and background its rules
    // gave (alpha < 0: not given), here or on an ancestor (highlight inheritance, 3.5)
    struct HighlightStyle {
        std::string name;
        Color color{0, 0, 0, -1}, bg{0, 0, 0, -1};
    };
    std::shared_ptr<const std::vector<HighlightStyle>> highlights;
    bool selStyled = false;
    Color color{0, 0, 0, 1};
    Color bg{};
    std::shared_ptr<const Background> bgImages;  // the background layers (null: the initial ones, one with no image)
    float fontSize = 16;
    // A font size derived from an absolute-size keyword, as a factor of medium (0: from a length). What medium is
    // depends on the generic family (CSS Fonts 4, 2.5): 16px, or 13px for monospace alone, as in other browsers.
    float fontKw = 1;
    uint16_t weight = 400;
    bool italic = false;
    std::wstring family = L"Times New Roman";
    float lhPx = -1, lhFactor = 1.2f;
    uint8_t textAlign = 0;      // 0 start, 1 right, 2 center, 3 left, 4 justify (laid out as start), 5 end
    // direction: rtl (CSS Writing Modes 4, 2.1; inherited): the inline direction is right to left. unicode-bidi (2.2,
    // not inherited): 0 normal, 1 embed, 2 isolate, 3 bidi-override, 4 isolate-override, 5 plaintext
    bool rtl = false;
    uint8_t unicodeBidi = 0;
    // writing-mode (CSS Writing Modes 4, 3.1; inherited): 0 horizontal-tb, 1 vertical-rl, 2 vertical-lr, 3 sideways-rl,
    // 4 sideways-lr
    uint8_t writingMode = 0;
    bool underline = false, strike = false;
    uint8_t whiteSpace = 0;     // 0 normal, 1 pre, 2 nowrap, 3 pre-wrap, 4 pre-line
    // 0 disc 1 circle 2 square 3 decimal 4 none 5 lower-alpha 6 upper-alpha 7 lower-roman 8 upper-roman
    // 9 decimal-leading-zero 10 lower-greek 11 disclosure-open 12 disclosure-closed
    // 9 decimal-leading-zero 10 lower-greek
    uint8_t listStyle = 0;
    // list-style-image (CSS Lists 3, 3.2; inherited): the marker's picture, its URL as written (empty: none)
    std::string listImage;
    uint8_t textTransform = 0;  // 1 upper, 2 lower, 3 capitalize
    // CSS Text 3 (inherited): letter-spacing and word-spacing in px (normal is 0), text-indent, overflow-wrap
    // (1 break-word or anywhere: a word too long for its line may break anywhere), word-break (1 break-all)
    float letterSpacing = 0, wordSpacing = 0;
    float borderSpacing[2] = {0, 0};  // a table's border-spacing (CSS 2 17.6.1), across and down; inherited
    Len textIndent{Len::Px, 0};
    uint8_t overflowWrap = 0;   // 0 normal, 1 break-word, 2 anywhere
    uint8_t wordBreak = 0;      // 0 normal, 1 break-all, 2 keep-all, 3 break-word
    uint8_t textOverflow = 0;  // CSS Overflow 4: 1 ellipsis, on a block that clips
    float aspectRatio = 0;     // CSS Sizing 4: width / height, 0 for auto
    // CSS Images 3, 5.5-5.6: how a picture fills its box: 0 fill, 1 contain, 2 cover, 3 none, 4 scale-down
    uint8_t objectFit = 0;
    Len objectPos[2] = {{Len::Pct, 50}, {Len::Pct, 50}};
    uint8_t vAlign = 0;         // 0 baseline 1 top 2 middle 3 bottom 4 sub 5 super 6 text-top 7 text-bottom 8 vAlignLen
    Len vAlignLen;              // a length, or a percentage of line-height, to raise the baseline by
    bool borderBox = false, hidden = false;  // hidden: not painted (visibility, opacity 0, the clip idiom)
    bool invisible = false;  // visibility: hidden or collapse, as such: no hit target either (inherited)
    bool noPointer = false;  // pointer-events: none: no hit target (CSS UI 4, inherited)
    bool centerBlocks = false;  // text-align: -webkit-center (<center>, align=center) also centers blocks
    Len margin[4] = {{Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}};
    Len padding[4] = {{Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}, {Len::Px, 0}};
    Len width, height, minWidth, minHeight;
    // width and height given as min-content (1), max-content (2) or fit-content (3) (CSS Sizing 3, 3.2), which the
    // Lens above hold as auto
    uint8_t widthKw = 0, heightKw = 0;
    Len maxWidth{Len::None, 0}, maxHeight{Len::None, 0};
    float border[4] = {3, 3, 3, 3};
    uint8_t borderStyle[4] = {LS_None, LS_None, LS_None, LS_None};
    Color borderColor[4] = {{0, 0, 0, -1}, {0, 0, 0, -1}, {0, 0, 0, -1}, {0, 0, 0, -1}};
    std::shared_ptr<const VarMap> vars;
    std::shared_ptr<const TransformList> transform;              // null for `none`
    // SVG painting (SVG 2, section 13), all inherited
    Paint fill{Paint::Rgb, {0, 0, 0, 1}}, stroke;
    Len strokeWidth{Len::Px, 1};
    bool fillEvenOdd = false;
    float fillOpacity = 1, strokeOpacity = 1;
    Len transformOrigin[2] = {{Len::Pct, 50}, {Len::Pct, 50}};  // from the border box's top left corner
    float transformOriginZ = 0;
    // translate, rotate and scale (CSS Transforms 2, 5), each null for none; they come before transform (6)
    std::shared_ptr<const TransformFn> translate, rotate, scale;
    // perspective (CSS Transforms 2, 8): the depth its children's 3D transforms are seen from, in px (below 0: none),
    // from perspective-origin (9) in the border box
    float perspective = -1;
    Len perspectiveOrigin[2] = {{Len::Pct, 50}, {Len::Pct, 50}};
    // transform-style: preserve-3d (7) and backface-visibility: hidden (10)
    bool preserve3d = false, backfaceHidden = false;
    // a transform other than none in transform, translate, rotate or scale
    bool transformed() const { return transform || translate || rotate || scale; }
    // a transform, a perspective or transform-style: preserve-3d: a containing block for all its positioned
    // descendants, fixed ones too, and a stacking context (CSS Transforms 1, 2; CSS Transforms 2, 4, 7 and 8)
    bool transformContainer() const { return transformed() || perspective >= 0 || preserve3d; }

    // Positioning
    uint8_t position = 0;  // 0 static, 1 relative, 2 absolute, 3 fixed, 4 sticky
    Len inset[4];          // top right bottom left (Auto = unset)
    int zIndex = 0;
    bool zAuto = true;
    // overflow-x and overflow-y as one (CSS Overflow 3): 0 visible, 1 hidden, 2 auto or scroll, 3 clip, the axis that
    // shows the least content deciding; scripts read each axis from the kept keywords (computed_overflow)
    uint8_t overflow = 0;
    // A scroll container (CSS Overflow 3, 3): it makes a formatting context and may scroll; clip does neither
    bool scrollContainer() const { return overflow == 1 || overflow == 2; }
    uint8_t floatSide = 0; // 1 left, 2 right (CSS 2 9.5)
    uint8_t clear = 0;     // 1 left, 2 right, 3 both (CSS 2 9.5.2)
    bool flowRoot = false; // display: flow-root: the box makes a block formatting context of its own
    std::shared_ptr<const Radii> radii;  // border-radius (null: every corner square)
    bool opacity0 = false, animated = false;
    // a floated or absolutely positioned box that was inline-level before it was blockified (CSS 2 9.7): its static
    // position is where it would have stood in its line (CSS 2 10.3.7)
    bool inlineOrigin = false;
    std::shared_ptr<const AnimLists> animLists;
    std::shared_ptr<const TransitionLists> transitionLists;
    // what styling made of them: the animations with their @keyframes, and whether animations or transitions run the
    // element's opacity or transform (which painting then works out, see anim.h)
    std::shared_ptr<const std::vector<AnimationDecl>> animations;
    std::shared_ptr<const std::vector<TransitionDecl>> transitions;
    bool animOpacity = false, animTransform = false;
    // opacity < 1 on an element that is a box (not inline, not the root, HTML's or an outermost svg): it is painted as
    // a group, all its content into one layer that is then made see-through (CSS Color 4, 14.1), rather than each
    // thing it paints faded on its own
    bool opacityGroup = false;
    // opacity: the element's own value, and `alpha`, that value times the ancestors'. There is no compositor yet,
    // so an element is not blended as a group: each thing it paints is made that much see-through instead.
    float opacity = 1, alpha = 1;
    // mask-image and the rest of mask (CSS Masking 1, 7): layers sized, placed and repeated as background ones, in the
    // border box by default, whose alpha is what of the element shows; null for none
    std::shared_ptr<const Background> mask;
    // Flex container
    bool legacyBox = false;  // display: -webkit-box or -webkit-inline-box (a flex container, per the Compatibility Standard)
    uint16_t lineClamp = 0;  // -webkit-line-clamp: the lines a vertical -webkit-box shows (CSS Overflow 4), 0 none
    uint8_t flexDir = 0;   // 0 row, 1 row-reverse, 2 column, 3 column-reverse
    int order = 0;         // order (Flexbox 5.4): where a flex or grid item goes among its siblings
    bool flexWrap = false;
    uint8_t justify = 0;   // 0 start, 1 center, 2 end, 3 space-between, 4 space-around, 5 space-evenly
    uint8_t alignItems = 0;  // 0 stretch, 1 start, 2 center, 3 end
    uint8_t alignSelf = 255; // 255 = auto
    bool justifyNormal = true;     // justify-content: normal or stretch, which a grid's auto tracks stretch to
    uint8_t alignContent = 0;      // as `justify`, for the rows of a grid
    bool alignContentNormal = true;
    uint8_t justifyItems = 0;      // as alignItems, along the inline axis of grid areas
    uint8_t justifySelf = 255;     // 255 = auto
    // Grid container and grid item
    std::shared_ptr<const GridTemplate> grid;  // null: no templates, auto tracks, rows filled first
    std::shared_ptr<const ClipShape> clipPath;  // null: none
    std::shared_ptr<const FilterOps> filter;  // filter (Filter Effects 1, 5): its functions in order; null for none
    std::shared_ptr<const FilterOps> backdropFilter;  // backdrop-filter (Filter Effects 2, 3), the same; null for none
    std::shared_ptr<const Shadows> boxShadow, textShadow;  // null: none; text-shadow is inherited
    // outline (CSS UI 4, 4): its style a LineStyle (LS_None, a line style but hidden, or LS_Auto)
    uint8_t outlineStyle = LS_None;
    float outlineWidth = 3, outlineOffset = 0;
    Color outlineColor{0, 0, 0, -1};  // alpha < 0: currentcolor
    GridLine gridRow[2], gridCol[2];           // grid-row-start / -end, grid-column-start / -end
    float gapRow = 0, gapCol = 0;
    // Multi-column layout (CSS Multicol 1): column-count (0 auto) and column-width (< 0 auto), either of which makes
    // a block container a multi-column container; whether column-gap is normal (1em there, 0 in flex and grid);
    // column-rule (style 0 none, 1 drawn; colour alpha < 0 currentcolor); column-fill: auto (else balance)
    uint16_t columnCount = 0;
    float columnWidth = -1;
    bool columnGapNormal = true;
    bool rowGapNormal = true;  // (a subgrid's gap is then its parent grid's)
    float columnRuleWidth = 3;
    uint8_t columnRuleStyle = 0;
    Color columnRuleColor{0, 0, 0, -1};
    bool columnFillAuto = false;
    bool columnSpanAll = false;  // column-span: all (CSS Multicol 6): a box of a multi-column container's across its columns
    bool multicol() const { return columnCount > 0 || columnWidth >= 0; }
    // Flex item
    float flexGrow = 0, flexShrink = 1;
    Len flexBasis;

    // `content` as written (CSS Generated Content 3); it applies to ::before and ::after, which layout makes boxes for
    // Properties the engine does not act on or has no field for, kept for the scripts that read them
    // (getComputedStyle): keywords as written, in lower case, and other values computed. The inherited ones pass to the
    // children with inherit(); the others start empty.
    using Keywords = std::map<std::string, std::string, std::less<>>;
    std::shared_ptr<const Keywords> inheritedKw, ownKw;

    std::string content;
    // counter-reset, counter-increment and counter-set as written (CSS Lists 3, 4), which styling applies in tree order
    std::string counterReset, counterIncrement, counterSet;
    int listItem = 0;  // a list item's value of the list-item counter, which its marker shows

    float lh() const { return lhPx >= 0 ? lhPx : lhFactor * fontSize; }
};

struct AttrSel {
    std::string name, val;
    char op = 0;  // 0 exists, '=', '~', '|', '^', '$', '*'
    char caseFlag = 0;  // 'i' ignores ASCII case, 's' forces sensitivity
};
struct Compound;
struct Selector;
struct Pseudo {
    enum K : uint8_t {
        FirstChild, LastChild, OnlyChild, Root, Link, Empty, NthChild, NthLastChild, FirstOfType, LastOfType, Not, Defined, Host, Slotted,
        // Selectors 4: of-type counting (14.4), selector lists (4), user actions (10), input states (13), the target (9.2)
        NthOfType, NthLastOfType, OnlyOfType, Is, Has, Hover, Active, Focus, FocusWithin, FocusVisible, Checked, Disabled, Enabled,
        Required, Optional, ReadOnly, ReadWrite, PlaceholderShown, Target, Fullscreen, Lang, Never, HasAnchor, Modal, PopoverOpen,
        Open, Valid, Invalid, InRange, OutOfRange, Indeterminate, Dir, Scope, UserValid, UserInvalid,
        Playing, Paused, Seeking, Buffering, Stalled, Muted, State
    };
    K k = FirstChild;
    int a = 0, b = 0;
    std::shared_ptr<Compound> inner;
    // :is(), :where(), :not() and :has(). A relative selector of :has() starts with a HasAnchor compound, which only
    // the element :has() is tried on matches.
    std::shared_ptr<std::vector<Selector>> list;
    std::string arg;                              // :lang()
};
struct Compound {
    std::string tag, id;
    std::vector<std::string> classes;
    std::vector<AttrSel> attrs;
    std::vector<Pseudo> pseudos;
    bool never = false;
    // ::before 1, ::after 2, ::backdrop 3, ::placeholder 4, ::marker 5, ::first-letter 6, ::first-line 7, ::selection 8,
    // ::highlight() 9, ::file-selector-button 10 (CSS Pseudo-Elements 4): only on the last compound of a selector
    uint8_t pseudoElement = 0;
    std::string highlight;  // ::highlight(name): the name
};
struct Selector {
    std::vector<Compound> parts;
    std::vector<char> combs;  // combs[i] joins parts[i] and parts[i+1]
    uint32_t spec = 0;
};
struct Decl {
    std::string prop, val;
    bool important = false;
};
struct MediaQuery {
    std::string text;  // a <media-query-list> as written, evaluated against the viewport each time styles are computed
};
// What media queries are evaluated against: the viewport in CSS pixels and the device pixel ratio
struct MediaEnv {
    float w = 0, h = 0, dpr = 1;
};
// Whether a <media-query-list> matches (Media Queries 4); an empty list matches
bool media_matches(std::string_view list, const MediaEnv& env);
// A <media-query-list> serialized (CSSOM 4.1), as MediaQueryList.media and MediaList.mediaText give it
std::string media_serialize(std::string_view list);
// @container (CSS Conditional 5, 3): the container's name (empty for the nearest container that can answer) and
// its condition, inside the conditions of the @container rules around it
struct ContainerQuery {
    std::string name, condition;
    std::shared_ptr<const ContainerQuery> outer;
};
// @scope (CSS Cascading 6, 2.5): where its rules apply: in the subtree of an element its start selectors match (with
// none, the parent of the style sheet's owner node), down to and not into the elements its end selectors match
struct ScopeRule {
    std::vector<Selector> start, end;
    std::shared_ptr<const ScopeRule> outer;  // the @scope it is inside, if any
};
struct Rule {
    Selector sel;
    std::shared_ptr<std::vector<Decl>> decls;
    int media = -1;
    int layer = -1;  // the cascade layer (CSS Cascade 5, 6.4): an index into Sheet::layers, -1 when unlayered
    std::shared_ptr<const ContainerQuery> container;  // the @container conditions it is under, if any
    std::shared_ptr<const ScopeRule> scope;            // the @scope it is in, if any
};
// Whether an element's containers meet a container query, by their content boxes from the last layout. The sizes
// used are noted in `used`, so that a layout that changes them can be followed by another styling.
bool container_matches(const ContainerQuery& q, const Node* e, std::unordered_map<const Node*, std::pair<float, float>>* used);
// @import (CSS Cascade 5, 2): another sheet whose rules come before this one's
struct SheetImport {
    std::string url;    // resolved against the sheet's own URL where it has one
    int layer = -1;     // layer or layer(name): the layer the imported rules go in, an index into Sheet::layers
    int media = -1;     // the media the import is for, an index into Sheet::media
};
// @font-face (CSS Fonts 4, 4): a family name and where its faces come from
struct FontFace {
    std::string family;
    std::vector<std::pair<std::string, std::string>> src;  // url (resolved against the sheet's own) and format, or "local:" + name
    std::string unicodeRange;                             // as written; empty for all of Unicode
};
uint64_t next_sheet_serial();
struct Sheet {
    // tells sheets apart, also a new one made where a freed one was: the style engine keeps its rule index while the
    // sheets it was built from are the same
    uint64_t serial = next_sheet_serial();
    std::vector<Rule> rules;
    std::vector<std::pair<std::string, std::shared_ptr<const Keyframes>>> keyframes;  // @keyframes, in sheet order
    std::vector<FontFace> fontFaces;
    std::vector<PropertyRegistration> properties;  // its valid @property rules, in order
    std::vector<MediaQuery> media;
    std::vector<std::string> layers;  // the layer names, dotted from the outermost, in the order they first appear
    std::vector<SheetImport> imports;
};
// What the selectors of user actions, of the target and of form control states see (Selectors 4, 9.2, 10 and 13).
// The shell keeps it for the page being styled. The nodes are only compared, never followed: one a script has
// removed since may still be named here until the next update.
struct UserState {
    std::vector<const Node*> hover;   // the element under the pointer, then its ancestors
    std::vector<const Node*> active;  // the element being pressed, then its ancestors
    std::vector<const Node*> focus;   // the focused element, then its ancestors
    bool focusVisible = false;        // the focus came from the keyboard, or is in a text control
    const Node* target = nullptr;     // the element the URL's fragment names
    const Node* fullscreen = nullptr; // the document's fullscreen element (Fullscreen 4: :fullscreen)
};
extern UserState g_userState;
// Selectors of a shadow tree's style sheet are matched with that tree as their scope: nothing above its root is
// seen, except the host through :host. Set while such a rule is matched; null for the document's own rules.
extern const Node* g_selectorScope;
// What :scope matches (Selectors 4, 14.3): the element a script's querySelector, matches or closest was called on,
// while it runs; otherwise the root element
extern const Node* g_queryScope;

// base: the URL of the sheet, which the url()s in it are relative to (empty for a sheet in the page itself)
Sheet parse_sheet(std::string_view css, const std::string& base = {});
std::vector<Decl> parse_decls(std::string_view body);
bool parse_color(std::string_view v, Color& out);
// A colour through a colour function's matrix (FilterOp::m), clamped
Color color_filtered(const std::array<float, 20>& m, const Color& c);
// The CSS `font` shorthand (CSS Fonts 4, 3.7) applied to a copy of `parent`, whose font size relative sizes are of.
// False when the value is not a valid shorthand (it needs a size and a family), as for a canvas's font.
bool parse_font(std::string_view value, const Style& parent, Style& out);
// Whether a <supports-condition> holds, as @supports and CSS.supports() ask (CSS Conditional Rules 3, 2.1)
bool css_supports(std::string_view condition);
// CSS.registerProperty() (CSS Properties and Values API 1, 3.1): 0 when registered, 1 for a SyntaxError (a bad name,
// syntax or initial value), 2 for an InvalidModificationError (registered already)
int register_property(Document& d, const std::string& name, const std::string& syntax, bool inherits, const std::string* initial);
// An @property rule's descriptors (CSS Properties and Values API 1, 2), the last valid value of each; false when the
// rule is invalid: a name that is not a custom property's, a missing syntax or inherits, or an initial value that the
// syntax does not allow or needs. `registration` gets what the rule registers.
struct PropertyRuleDescriptors {
    std::string name, syntax;
    bool inherits = false, hasInitial = false;
    std::string initial;  // as written
};
bool property_rule(std::string_view prelude, std::string_view body, PropertyRuleDescriptors& out, PropertyRegistration* registration = nullptr);
// A custom property's value on an element: its own or inherited one, else a registered property's initial value
const std::string* custom_property(const Document& d, const Style& s, const std::string& name);
// Whether a value fits a property's grammar, as far as this engine checks it (true for a property it does not check)
bool css_value_valid(std::string_view prop, std::string_view value);
// A declaration's value as CSSOM serializes a specified one (what style.getPropertyValue() and cssText give)
std::string css_specified_value(std::string_view prop, std::string_view value);
// A declaration block as CSSOM keeps one (6.7): longhands for the shorthands it knows (margin, padding, inset, border
// and its parts, border-radius, flex, overflow, gap, place-*), each value serialized, in order, invalid ones dropped
std::vector<Decl> css_block(const std::vector<Decl>& written);
bool css_property_known(std::string_view name);  // a CSS property a declaration may name (custom ones too)
const std::vector<std::string_view>& css_computed_longhands();  // the longhands a computed style lists, in order
bool css_block_set(std::vector<Decl>& block, const std::string& prop, const std::string& value, bool important);  // false: invalid
void css_block_remove(std::vector<Decl>& block, const std::string& prop);
std::string css_block_value(const std::vector<Decl>& block, const std::string& prop, bool* important = nullptr);  // "" when not there
std::string css_block_text(const std::vector<Decl>& block);  // its cssText (6.7.2)
const char* display_name(Display d);
// The value of a property kept for scripts (Style::inheritedKw, ownKw), or its initial value; null for a property
// that is not one of them
const std::string* style_keyword(const Style& s, std::string_view prop);
// The side (0 top, 1 right, 2 bottom, 3 left) of a box's inline or block start or end, and the physical property a
// flow-relative longhand maps to ("" for one that is not), by the box's writing mode and direction
int physical_side(const Style& s, bool inlineAxis, bool end);
std::string css_physical_property(const Style& s, std::string_view prop);
// Gives `s` the inherited properties of `parent` (what an element, or an anonymous box, takes from its parent)
void inherit_style(Style& s, const Style& parent);
// The element's transformation matrix (CSS Transforms 2, 6) for a border box of the given size, about its transform
// origin, which is (0, 0) here: translate, rotate and scale, then `transform` (the element's own list, or what its
// animations make of it; null for none)
Matrix4 element_matrix(const Style& s, const TransformList* transform, float width, float height);
// The perspective matrix of an element with perspective `depth` (CSS Transforms 2, 4.1.1), for a child: about the
// perspective origin, which is (ox, oy) from the child's transform origin
Matrix4 perspective_matrix(float depth, float ox, float oy);
// The computed value of transform as getComputedStyle gives it (CSS Transforms 2, 16): matrix() or matrix3d()
std::string transform_text(const Matrix4& m);
// The computed value of translate, rotate or scale (CSS Transforms 2, 5): none (null), or its shortest form
std::string individual_transform_text(const TransformFn* f);
// The computed overflow-x (axis 0) or overflow-y (CSS Overflow 3, 3.1): visible and clip become auto and hidden when
// the other axis scrolls
std::string computed_overflow(const Style& s, int axis);
// True for an element that layout sizes as one box whatever its `display` says: replaced elements and form controls
// other than <button>, whose content is laid out like any other (HTML 15.5.3, button layout).
bool replaced_like(const Node* n);
std::string color_str(const Color& c);
// A counter value in a counter style (CSS Counter Styles 3, 6): `style` is a Style::listStyle code. Values a style
// cannot show fall back to decimal.
std::string counter_text(int value, uint8_t style);
// Whether a list style is a numbering, which an outside marker follows with a full stop
bool list_style_numeric(uint8_t style);
// :empty (Selectors 4, 14.2): no element children, and no text but empty text (comments do not count)
bool is_empty_element(const Node* e);
bool selector_parse(std::string_view text, Selector& out);
bool selector_matches(const Selector& s, const Node* e);

class StyleEngine {
public:
    using FontResolver = std::wstring (*)(std::string_view familyList);
    static FontResolver fontResolver;

    // scope: the shadow root whose <style> the sheet is, or null for a sheet of the document
    // layer: the cascade layer an imported sheet goes in ("" for none); media: what an import's media must match
    // owner: the element whose sheet it is (a <style> or a <link>), for @scope with no start
    void add(const Sheet* s, bool ua, const Node* scope = nullptr, std::string layer = {}, const MediaQuery* media = nullptr,
             const Node* owner = nullptr) {
        sheets_.push_back({s, ua, scope, std::move(layer), media, owner});
    }
    void compute(Document& d, float vw, float vh);
    void clearSheets() { sheets_.clear(); }  // for the next compute, which keeps the rule index if they come back the same
    // Styles the subtrees of `roots` again, each under its parent's style as it is, with the rule index of the last
    // compute, then numbers the document's list items again. False, with nothing done, where that cannot give what
    // compute would: generated content that shows counters.
    bool computeSubtrees(Document& d, const std::vector<Node*>& roots);
    // The rule index brought up to date with the sheets added since clearSheets(), for computeSubtrees, at the viewport
    // of the last compute. False where the sheets that came or went change more than the subtrees styled again show:
    // the registered custom properties or the keyframes.
    bool reindex(Document& d);
    // :has() looks down and across: the elements whose :has() matches have changed since styling tried them, among
    // those that a change at one of the `changed` elements can reach (it and its ancestors, the earlier siblings of
    // those and its children when a rule looks across siblings). Their subtrees and later siblings must be styled again.
    std::vector<Node*> hasAnchorsChanged(const std::vector<Node*>& changed);
    // A :has() match styling tried on an element: the rule's tree as matching saw it (g_selectorScope, g_scopeRole)
    struct HasTried {
        const Pseudo* has;
        const Node* scope;
        int role;
        bool matched;
    };
    bool hasMedia() const { return hasMedia_; }
    // Whether a rule styles a ::first-letter or ::first-line, which a change of children anywhere in a block may move
    bool lineOrLetterRules() const { return lineOrLetterRules_; }
    size_t ruleCount() const { return all_.size(); }
    // Which kinds of UserState the rules in force look at, so that the shell restyles only when one of them changes
    enum : uint8_t { UsesHover = 1, UsesActive = 2, UsesFocus = 4, UsesFormState = 8, UsesTarget = 16 };
    uint8_t userActions() const { return userActions_; }
    // The containers whose sizes container queries read in the last styling, and the sizes they had then: a layout
    // that gives one another size calls for styling again
    const std::unordered_map<const Node*, std::pair<float, float>>& containersUsed() const { return containersUsed_; }

private:
    std::unordered_map<const Node*, std::pair<float, float>> containersUsed_;
    struct IR {
        const Rule* r;
        uint32_t order;  // its place in its sheet (ScopeSheet::base gives the sheet's place in a tree)
        bool ua;
        uint8_t layerRank;  // where the rule's layer comes in the layer order; unlayered rules last
        const Node* owner;  // its sheet's owner element (Added::owner)
    };
    struct Added {
        const Sheet* sheet;
        bool ua;
        const Node* scope;
        std::string layer;
        const MediaQuery* media;
        const Node* owner;
    };
    void build(float vw, float vh);
    void index(Document& d, float vw, float vh);  // built again if the sheets or the viewport changed; registered properties
    static const Node* uaScope() {  // the bucket of user-agent rules: an address no node has, never followed
        static const char tag = 0;
        return reinterpret_cast<const Node*>(&tag);
    }
    void computeTree(Node* e, const Style& parent);
    void computeElem(Node* e, const Style& parent);
    using Cascade = std::vector<std::pair<uint64_t, const Decl*>>;
    // (in: for a ::first-letter in a descendant's text, that descendant, which holds it and whose style it inherits)
    void computePseudo(Node* e, uint8_t kind, Cascade& L, Node* in = nullptr);
    // A pseudo-element's style from its rules, over what it inherits from `parent`
    std::unique_ptr<Style> pseudoStyleOf(uint8_t kind, Cascade& L, const Style& parent);
    // A ::first-letter of `origin` in `text`, a child of `holder`: the punctuation before the first letter, the
    // letter and what closes it (CSS Pseudo 4, 2.2.1)
    void letterInto(Node* origin, Node* holder, const Node* text, Cascade& L);
    std::unordered_map<Node*, Cascade> letterRules_;  // (the ::first-letter rules of elements whose first text is a descendant's)
    uint32_t pass_ = 0;
    void firstLineStyles(Node* e, Cascade& L);
    void makeMarker(Node* e, Cascade& L);
    void resolveAnimations(Node* e, Style& s, const Style& parent);
    void computeRegistered(Style& s, const Style& parent, const std::unordered_map<std::string, std::string>& declared);
    std::unordered_map<std::string, std::shared_ptr<const Keyframes>> keyframes_;
    // CSS Lists 3, 4.5: the counters in scope where styling has got to in tree order, innermost last. A counter lives
    // while styling is inside the parent of the element that made it; `depth` is that element's depth.
    struct Counter {
        std::string name;
        int value;
        int depth;
    };
    void applyCounters(Style& s, bool listItem, int depth);
    void renumber(Node* e);  // the counters of e's subtree applied again in tree order, the texts showing them updated
    bool markerText(Node* e, const Style& li, const Style& marker, bool inside, std::string& text);
    std::unordered_map<const Node*, std::vector<HasTried>> hasTried_;  // by the element tried
    // whether a :has() in the rules looks at later siblings
    bool hasLooksAcross_ = false;
    bool lineOrLetterRules_ = false;
    bool generatedText(Node* e, const Style& s, std::string& out);
    std::vector<Counter> counters_;
    int depth_ = 0;
    int noneDepth_ = 0;  // inside a display: none element: computed values, but no counters or generated content

    std::vector<Added> sheets_;
    // what the rule index was last built from (build): each sheet's serial, origin, scope, layer and media gate, and
    // the viewport the media queries were evaluated for. The same again needs no new index.
    std::vector<std::tuple<uint64_t, bool, const Node*, std::string, std::string, const Node*>> builtFrom_;
    float builtW_ = -1, builtH_ = -1;
    std::vector<IR> all_;
    // The rules of each sheet by what their last compound needs (an id, its first class, a tag, an attribute). A sheet
    // is indexed once however many trees it styles (a page of web components adopts the same few sheets in each of
    // hundreds of shadow roots), and each tree lists the sheets that style it, the user agent's on their own: an
    // element looks only in the sheets of the trees whose rules can reach it.
    struct Buckets {
        std::unordered_map<std::string, std::vector<uint32_t>> byId, byClass, byTag, byAttr;
        std::vector<uint32_t> uni, root;  // the rules every element is tried against; those only the root is
        // the rules for ::before and ::after, indexed the same way
        std::unordered_map<std::string, std::vector<uint32_t>> pseudoById, pseudoByClass, pseudoByTag;
        std::vector<uint32_t> pseudoUni;
        bool anyPseudo = false;
    };
    std::vector<Buckets> sheetBuckets_;
    struct ScopeSheet {
        uint32_t sheet;  // in sheetBuckets_
        uint32_t base;   // the order of appearance its first rule has in the tree
    };
    // by tree, the sheets that style it in order: null for the document, uaScope() for the user agent's
    std::unordered_map<const Node*, std::vector<ScopeSheet>> scopes_;
    struct Candidate {
        uint32_t rule;  // in all_
        uint32_t base;  // its sheet's ScopeSheet::base
        uint8_t reach;  // the tree it reaches the element from (computeElem: user agent, own, as host, as slotted)
    };
    std::vector<Candidate> cand_;
    std::vector<uint32_t> seen_;  // the candidate stamp each rule last had, so that one in several buckets is tried once
    uint32_t stamp_ = 0;
    void nextStamp();
    bool hasMedia_ = false;
    uint8_t userActions_ = 0;
};

}  // namespace tb
