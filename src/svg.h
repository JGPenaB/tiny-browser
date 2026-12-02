// Inline SVG (SVG 2): the shapes of an <svg> element in an HTML page, turned into paths when the page is laid out and
// drawn by the GPU painter with Direct2D geometry.
//
// What is drawn: path, rect, circle, ellipse, line, polyline and polygon, inside g, a, nested svg and use (of any
// element or a symbol), each with its transform attribute; fill (a colour, currentColor or none), fill-rule,
// fill-opacity, stroke, stroke-width, stroke-opacity and opacity, from presentation attributes or CSS; viewBox with
// preserveAspectRatio; text with tspan (filled), and image. Each element gets a client rect around what it draws,
// and getBBox() its box in its own user space. Not yet: textPath, per-character positions and stroked text,
// gradients and patterns (such a fill draws nothing unless it names a fallback colour), clip paths, masks, markers,
// stroke line caps, joins and dashes.
#pragma once
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <unordered_map>

#include <array>
#include <functional>
#include <vector>

#include "common.h"
#include "css.h"
#include "dom.h"

namespace tb {

// One shape: its outline in the coordinates of the svg's viewBox, and how it is painted.
struct SvgShape {
    enum Op : uint8_t { Move, Line, Cubic, Quad, Arc, Close };
    std::vector<Op> ops;
    std::vector<float> args;  // Move/Line: x y; Cubic: x1 y1 x2 y2 x y; Quad: x1 y1 x y; Arc: rx ry angle large sweep x y
    bool evenOdd = false;
    bool fill = true, stroke = false;
    Color fillColor{0, 0, 0, 1}, strokeColor{0, 0, 0, 1};
    float strokeWidth = 1;
    float m[6] = {1, 0, 0, 1, 0, 0};  // to viewBox coordinates: x' = a x + c y + e, y' = b x + d y + f
    const Node* node = nullptr;       // the element it stands for: the shape, or the use element it was drawn through
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;  // made by the painter the first time it is drawn
    // Text (no outline): drawn with this layout, the start of its baseline at tx ty
    Microsoft::WRL::ComPtr<IDWriteTextLayout> text;
    float tx = 0, ty = 0, baseline = 0;  // (baseline: how far below the layout's top its baseline is)
    // An image (no outline): picture `img` of the page's pictures, fitted into the box (preserveAspectRatio)
    int img = -1;
    uint8_t alignX = 1, alignY = 1;
    bool slice = false, stretch = false;
    float box[4] = {0, 0, 0, 0};  // text and images: x0 y0 x1 y1 of what they cover, in their coordinates
};

// An outermost <svg> element: its viewBox, how that is fitted into the element's box, and its shapes.
struct SvgImage {
    bool hasViewBox = false;
    float vb[4] = {0, 0, 0, 0};  // min-x min-y width height
    uint8_t alignX = 1, alignY = 1;  // 0 min, 1 mid, 2 max
    bool slice = false, stretch = false;  // preserveAspectRatio: slice, or none
    size_t first = 0, count = 0;  // its shapes in the list they share
    // Each element inside, with the matrix from its user space (its own transform applied) to viewBox coordinates
    std::vector<std::pair<const Node*, std::array<float, 6>>> frames;
};

// The outline of an SVG path's d attribute (SVG 2, 9.3), with every point absolute
void svg_path_data(const std::string& d, SvgShape& out);
// The viewBox of an svg element, as width / height; 0 when it has none.
float svg_aspect(const Node* svg);
// Collects the shapes an svg element draws, appending them to `shapes`. imgNode: the picture each image element shows
// (none: images are not drawn)
SvgImage svg_build(const Node* svg, const Document* doc, std::vector<SvgShape>& shapes,
                   const std::unordered_map<const Node*, int>* imgNode = nullptr);
// The shapes one element draws (an SVG element anywhere in the document), as a use element referring to it would draw
// them (SVG 2, 5.6): its own transform applied, in the user space it is placed in
SvgImage svg_build_element(const Node* e, const Document* doc, std::vector<SvgShape>& shapes,
                           const std::unordered_map<const Node*, int>* imgNode = nullptr);
// The box on the page of every element of an svg drawn into the box x y w h, an element's covering what it draws
// (fill geometry, no stroke): `each` gets the element and its box, once for each shape it draws.
void svg_element_boxes(const SvgImage& img, const std::vector<SvgShape>& shapes, float x, float y, float w, float h,
                       const std::function<void(const Node*, float x, float y, float w, float h)>& each);
// getBBox() (SVG 2, 8.10): the bounding box of what element e draws, in its own user space; false when e is not in
// this svg or draws nothing
bool svg_bbox(const SvgImage& img, const std::vector<SvgShape>& shapes, const Node* e, float out[4]);
// The outlines of the shapes in a clipPath element (CSS Masking 1, 6.1), each with its matrix (the clipPath's
// transform with its own), into a ClipShape; its clipPathUnits too
void svg_clip_outlines(const Node* clipPath, const Document* doc, ClipShape& out);
// The Direct2D geometry of an outline (ops and args as SvgShape has them)
Microsoft::WRL::ComPtr<ID2D1PathGeometry> svg_outline_geometry(ID2D1Factory* f, const std::vector<SvgShape::Op>& ops, const std::vector<float>& args,
                                                               bool evenOdd);
// Draws an svg into the box x y w h, clipped to that box. picture: the bitmap of picture n of the page, or null
void svg_paint(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const SvgImage& img, std::vector<SvgShape>& shapes, float x, float y,
               float w, float h, const std::function<ID2D1Bitmap*(int)>& picture = {});

}  // namespace tb
