#pragma once
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <unordered_map>

#include "css.h"
#include "dom.h"
#include "svg.h"

namespace tb {

class TextSystem;
struct Style;

struct ImageRes {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // premultiplied BGRA
    std::string url;
    std::string responseUrl;  // where it came from after any redirects: its origin decides whether scripts may read it
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    uint64_t gen = 0;  // render-target generation the bitmap belongs to
    // An SVG file, as it came: the UI thread styles it and draws it into px (the shell's finishSvgPicture), after
    // which w and h are set
    std::string svgSource;
    // An animated picture (GIF): every frame whole, as px is (which holds the first), how long each shows in ms, how
    // many times it plays (0: without end), when it was first painted (now_ms, -1 not yet) and the frame in bmp
    std::vector<std::vector<uint8_t>> frames;
    std::vector<int> delays;
    int loops = 0;
    double shownSince = -1;
    int shown = 0;
};
// The frame an animated picture shows at `now`, and in how many ms that changes (-1: it does not any more)
int image_frame_at(const ImageRes& im, double now, double* changesIn = nullptr);

// One entry of the display list produced by layout and consumed by the GPU painter.
struct DItem {
    // PushTransform holds a transform for everything up to its PopTransform: a b c d in bw[0..3], e f in w h, and
    // the transform origin in x y (document coordinates), so x' = origin + M (x - origin) + (e, f).
    // Svg draws LayoutOut::svgs[img] into the item's box.
    // Background paints one layer of a background image (bg) in the clip box x y w h.
    // PushAnim..PopAnim: an element whose opacity or transform animations and transitions run (anim), worked out
    // when painting; x y w h is its border box.
    // PushFilter..PopFilter: everything between goes through the functions of a filter (filter), one after another.
    // Backdrop: what was painted behind the border box x y w h (rounded by radii) goes through filter and is drawn
    // there again (backdrop-filter).
    // PushMask..PopMask: everything between shows through the alpha of the mask layers (mask), drawn in the border box
    // x y w h.
    // Frame: the document of an iframe (node), drawn into the content box x y w h by the shell
    enum class K : uint8_t { Box, Text, Image, Rect, Widget, PushClip, PopClip, PushTransform, PopTransform, Svg, Background, PushAnim, PopAnim,
                             PushFilter, PopFilter, PushMask, PopMask, Frame, Backdrop };
    K k = K::Rect;
    int16_t layer = 0;  // paint layer: 0 = normal flow, >0 positioned (z-index + 1), <0 behind
    float x = 0, y = 0, w = 0, h = 0;
    float lineTop = 0, lineHeight = 0;  // Text: the line box it is on, lineTop from y (it moves with the item)
    // Box, Backdrop, PushClip of overflow: the element's border-radius, the corners worked out for its border box
    // when painted. An outline's box is outside the border box by radiiOut: its corners follow the border box's, that
    // much further out. An overflow clip's box is the padding box, inside the border box by bw.
    std::shared_ptr<const Radii> radii;
    float radiiOut = 0;
    Color c;
    float bw[4] = {};
    Color bc[4];
    uint8_t bs[4] = {LS_Solid, LS_Solid, LS_Solid, LS_Solid};  // Box: each side's style (LineStyle); an outline's, its own
    Microsoft::WRL::ComPtr<IDWriteTextLayout> tl;
    std::shared_ptr<const struct BgPaint> bg;
    std::shared_ptr<const ClipShape> shape;  // PushClip of clip-path: the shape, in the reference box x y w h
    // Box: the box-shadow (outer shadows with the first Box item of an element, inset ones with its last, inside
    // its borders bw); Text: the text-shadow. Their colours are resolved.
    std::shared_ptr<const Shadows> shadows;
    std::shared_ptr<const struct AnimPaint> anim;
    std::shared_ptr<const FilterOps> filter;  // PushFilter: the functions, drop-shadow colours resolved (null: none apply)
    std::shared_ptr<const struct MaskPaint> mask;
    uint8_t shadowParts = 0;  // Box: 1 the outer shadows, 2 the inset ones
    uint8_t objectFit = 0;    // Image: Style::objectFit, with objectPos where the picture goes in the box
    Len objectPos[2];
    const Node* node = nullptr;  // Frame: the iframe element; PushTransform of an element, PushAnim: the element
    // PushTransform of an element: its whole transform (CSS Transforms 2), about the origin x y, which painting
    // projects onto the page; null for a plain affine one in bw w h. backfaceHidden: nothing up to the PopTransform
    // shows while the matrix turns the element's back to the viewer (backface-visibility: hidden)
    std::shared_ptr<const Matrix4> matrix;
    bool backfaceHidden = false;
    // Text: when selected, drawn in selFg on selBg (alpha < 0: the system's Highlight colours)
    Color selFg{0, 0, 0, -1}, selBg{0, 0, 0, -1};
    // Text: where its characters come from, LayoutOut::textPieces[pieceFirst, + pieceCount), the last one's `at` its end
    uint32_t pieceFirst = 0, pieceCount = 0;
    // Text in vertical or sideways writing: drawn a quarter turn clockwise (1) or anticlockwise (3), in its box x y w h
    // (its text laid out w long and h high before the turn)
    uint8_t turn = 0;
    int img = -1;  // image index, or widget index for K::Widget; for K::Image -1 is a picture that did not come (a grey
                   // box is shown) and -2 an img that represents nothing (HTML 15.4.2), which shows nothing
};

// One background layer as layout placed it (CSS Backgrounds 3, 3.3-3.9): the image, the first tile and its size, and
// whether tiles repeat across and down. Painted in the item's box, which is the background painting area.
// The item's box is the border box; where the tiles go is worked out when it is painted (render.cpp), because the box
// may still move or change height after layout has emitted the item.
struct BgPaint {
    std::shared_ptr<const Background> bg;
    size_t layer = 0;
    bool colour = false;     // the background colour (the item's colour), clipped as the bottom layer `layer` is (3.10)
    int img = -1;            // the picture of a url() image: an index into the page's images, -1 while it has not come
    float b[4] = {}, p[4] = {};  // the box's border and padding widths, for the origin and clip boxes
    std::shared_ptr<const Radii> radii;  // the box's border-radius: the clip box's curve clips the background (5.3)
    // a conic gradient's tile, drawn on the CPU (Direct2D has no conic gradients) and kept while its size stays
    mutable Microsoft::WRL::ComPtr<ID2D1Bitmap> conic;
    mutable float conicW = 0, conicH = 0;
    mutable uint64_t conicGen = 0;
};

// The mask layers of an element (CSS Masking 1, 7), painted as background layers are into the mask
struct MaskPaint {
    std::shared_ptr<const Background> layers;
    std::vector<int> img;        // for each layer, the picture of a url() image: an index into the page's images, or -1
    float b[4] = {}, p[4] = {};  // the box's border and padding widths, for the origin and clip boxes
};

struct LinkArea {
    float x, y, w, h;
    Node* a;
    int16_t layer = 0;
};

// A form control placed by layout. The shell paints its dynamic content (value, caret, checked state).
struct WidgetArea {
    Node* node;
    float x, y, w, h;
    const Style* st;
    int16_t layer = 0;
};

// Media: a video or audio element with the controls attribute, whose control bar the browser draws (HTML 4.8.11.13)
enum class WidgetKind : uint8_t { None, Text, Password, Button, Check, Radio, Select, TextArea, Media };
WidgetKind widget_kind(const Node* n);
std::wstring widget_label(const Node* n);         // caption of button-like controls

// Where the characters of a text item come from (for selection): from character `at` of the item on, the text node
// `node` from its UTF-16 offset `off`, one for one
struct TextPiece {
    uint32_t at;
    const Node* node;
    uint32_t off;
};
struct LayoutOut {
    std::vector<DItem> items;
    std::vector<TextPiece> textPieces;
    std::vector<LinkArea> links;
    std::vector<WidgetArea> widgets;
    float height = 0;
    Color canvas{1, 1, 1, 1};
    bool fixed = false;  // the page has fixed boxes: they have to be laid out again when the page scrolls
    bool animations = false;  // it has PushAnim items: painting says whether they still run
    std::vector<SvgImage> svgs;      // the svg elements of the page
    std::vector<SvgShape> svgShapes;  // and their shapes
};

struct LayoutInput {
    Document* doc = nullptr;
    TextSystem* ts = nullptr;
    float vw = 800, vh = 600;
    float scrollY = 0;  // how far the page is scrolled: where the viewport is, and with it every fixed box
    const std::vector<ImageRes>* images = nullptr;
    const std::unordered_map<const Node*, int>* imgNode = nullptr;
    const std::unordered_map<std::string, int>* imgByUrl = nullptr;  // every picture by its URL, -1 while on its way
};

LayoutOut layout_document(const LayoutInput& in);

// A file input's button (HTML 15.5.9, CSS Pseudo 4 4.4): the ::file-selector-button style it is drawn with (null: none,
// its display is none), its border box's size, its label's width, and the space after it (its margin-inline-end)
struct FileButtonBox {
    const Style* st = nullptr;
    float w = 0, h = 0, textW = 0, gap = 0;
};
FileButtonBox file_button_box(const Node* fileInput, TextSystem& ts);
// What a file input shows after its button: "No file chosen", the file's name, or how many files
std::wstring file_status(const Node* fileInput);

struct WidgetPainter {
    virtual void paintWidget(ID2D1RenderTarget* rt, const DItem& it) = 0;
    virtual void paintFrame(ID2D1RenderTarget*, const DItem&) {}  // the nested document of an iframe
    // The characters [a, b) of a text item that are in the document's selection; false when none are
    virtual bool selectedText(const DItem&, uint32_t& a, uint32_t& b) { return false; }
    // Whether the caret is in a text item, and before which of its characters (`at`, its text's length at the end)
    virtual bool caretIn(const DItem&, uint32_t& at) { return false; }
    // The parts [a, b) of a text item that custom highlights cover, with their ::highlight() colour and background
    // (alpha < 0: none), in the order they are painted (CSS Custom Highlight API 1, 4)
    struct TextHighlight {
        uint32_t a = 0, b = 0;
        Color color{0, 0, 0, -1}, bg{0, 0, 0, -1};
    };
    virtual void highlightsIn(const DItem&, std::vector<TextHighlight>& out) {}
};

// A rectangle with its corners rounded by c, each a quarter of an ellipse (CSS Backgrounds 3, 5.1) (render.cpp)
Microsoft::WRL::ComPtr<ID2D1Geometry> rounded_rect_geometry(ID2D1Factory* f, D2D1_RECT_F r, const CornerRadii& c);
// A border's area: between the box's curve and its padding box's, the sides bw wide (top, right, bottom, left)
Microsoft::WRL::ComPtr<ID2D1Geometry> border_ring_geometry(ID2D1Factory* f, D2D1_RECT_F r, const CornerRadii& c, const float* bw);
void fill_rounded(ID2D1RenderTarget* rt, ID2D1Brush* br, D2D1_RECT_F r, const CornerRadii& c);
// A picture's bitmap on this render target, holding the frame it shows now (render.cpp)
ID2D1Bitmap* image_bitmap(ID2D1RenderTarget* rt, ImageRes& im, uint64_t gen);
// True when animations or transitions are still running: the page wants painting again soon
bool paint_items(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs,
                 float y0, float y1, uint64_t gen, WidgetPainter* wp);

}  // namespace tb
