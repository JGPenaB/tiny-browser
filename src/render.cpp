// GPU painter: walks the display list and issues Direct2D draw calls.
#include <cmath>
#include <functional>

#include <d2d1_1.h>
#include <d2d1effects.h>

#include "layout.h"
#include "anim.h"

namespace tb {

// The filters of colour functions alone (and blur(0), which changes nothing) in force while painting, outermost
// first. Every colour drawn goes through them, the innermost filter first and each function in turn, clamped after
// each (Filter Effects 1, 12).
static std::vector<const FilterOps*> g_colorFilters;
static bool colours_only(const FilterOps& ops) {
    return std::all_of(ops.begin(), ops.end(), [](const FilterOp& op) { return op.kind == FilterOp::Kind::Color || (op.kind == FilterOp::Kind::Blur && op.blur <= 0); });
}
static Color filtered(const Color& c) {
    Color o = c;
    for (auto f = g_colorFilters.rbegin(); f != g_colorFilters.rend(); ++f)
        for (const FilterOp& op : **f)
            if (op.kind == FilterOp::Kind::Color) o = color_filtered(op.m, o);
    return o;
}

// The backdrop roots in force (Filter Effects 2, 3.1), innermost last: where the items that can show behind a
// backdrop-filter start, and the transform those items are painted under there
struct BackdropRoot {
    size_t from;
    D2D1_MATRIX_3X2_F base;
    bool document = false;  // the document's root, whose canvas is under everything (LayoutOut::canvas)
};
static std::vector<BackdropRoot> g_backdropRoots;

using ImagePtr = Microsoft::WRL::ComPtr<ID2D1Image>;
// Puts an effect after a picture: the picture becomes the effect's output
static void then(ID2D1Effect* fx, ImagePtr& picture) {
    fx->SetInput(0, picture.Get());
    picture.Reset();
    fx->GetOutput(&picture);
}
// A colour function on a picture: Direct2D's colour matrix, which takes a row vector (the matrix transposed) on
// non-premultiplied colour, clamped as the function's result is
static void then_colour(ID2D1DeviceContext* dc, const std::array<float, 20>& m, ImagePtr& picture) {
    Microsoft::WRL::ComPtr<ID2D1Effect> fx;
    if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &fx))) return;
    D2D1_MATRIX_5X4_F cm;
    float* out = &cm._11;
    for (int row = 0; row < 5; ++row)
        for (int col = 0; col < 4; ++col) out[row * 4 + col] = m[col * 5 + row];
    fx->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, cm);
    fx->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
    then(fx.Get(), picture);
}
// The colour filters in force (g_colorFilters) on a picture
static void then_colour_filters(ID2D1DeviceContext* dc, ImagePtr& picture) {
    for (auto f = g_colorFilters.rbegin(); f != g_colorFilters.rend(); ++f)
        for (const FilterOp& op : **f)
            if (op.kind == FilterOp::Kind::Color) then_colour(dc, op.m, picture);
}
static inline D2D1_COLOR_F cf(const Color& c) {
    Color f = filtered(c);
    return D2D1::ColorF(f.r, f.g, f.b, f.a);
}

// ---------------------------------------------------------------- background layers (CSS Backgrounds 3, 3.3-3.9)
namespace {

struct RectF4 {
    float x, y, w, h;
};
RectF4 inset(RectF4 r, const float* e) { return {r.x + e[3], r.y + e[0], std::max(0.f, r.w - e[1] - e[3]), std::max(0.f, r.h - e[0] - e[2])}; }
RectF4 boxOf(RectF4 border, const BgPaint& p, int which) {  // 0 border-box, 1 padding-box, 2 content-box
    if (which == 0) return border;
    RectF4 pad = inset(border, p.b);
    return which == 1 ? pad : inset(pad, p.p);
}
template <class T>
const T& cyclic(const std::vector<T>& v, size_t i, const T& fallback) { return v.empty() ? fallback : v[i % v.size()]; }

// The colour stops of a gradient line of the given length, at positions in pixels, after the fixup of CSS Images 4,
// 3.5.3. Where the colours between two stops are not the ones mixing them in sRGB gives (a transition hint, or another
// colour space), stops are put in close enough together that mixing between them in sRGB comes out the same.
std::vector<std::pair<float, Color>> resolveStops(const BgImage& g, float length) {
    const std::vector<GradientStop>& stops = g.stops;
    size_t n = stops.size();
    std::vector<float> pos(n, NAN);
    for (size_t i = 0; i < n; ++i)
        if (stops[i].pos.u == Len::Px || stops[i].pos.u == Len::Pct) pos[i] = stops[i].pos.resolve(length);
    if (n && std::isnan(pos[0])) pos[0] = 0;  // (the first and the last are colour stops: the parser sees to it)
    if (n > 1 && std::isnan(pos[n - 1])) pos[n - 1] = length;
    float most = n ? pos[0] : 0;
    for (size_t i = 0; i < n; ++i)
        if (!std::isnan(pos[i])) {
            if (pos[i] < most) pos[i] = most;  // a stop or hint before an earlier one moves up to it
            most = pos[i];
        }
    for (size_t i = 0; i < n;) {  // the stops without a position share the space between their neighbours evenly
        if (!std::isnan(pos[i])) { ++i; continue; }
        size_t j = i;
        while (j < n && std::isnan(pos[j])) ++j;
        float a = pos[i - 1], b = pos[j];
        for (size_t k = i; k < j; ++k) pos[k] = a + (b - a) * (float)(k - i + 1) / (float)(j - i + 1);
        i = j;
    }
    std::vector<std::pair<float, Color>> out;
    const int kSteps = 32;
    size_t prev = SIZE_MAX;  // the colour stop before this one
    for (size_t i = 0; i < n; ++i) {
        if (stops[i].hint) continue;
        if (prev != SIZE_MAX && pos[i] > pos[prev]) {
            float p0 = pos[prev], p1 = pos[i];
            const Color &c0 = stops[prev].c, &c1 = stops[i].c;
            bool hinted = i - prev == 2;
            double h = hinted ? std::clamp((pos[i - 1] - p0) / (p1 - p0), 0.f, 1.f) : 0.5;  // the hint, 0 at c0 and 1 at c1
            if (h <= 0) out.push_back({p0, c1});  // (the limits of the curve below: all c1 at once, all c0 to the end)
            else if (h >= 1) out.push_back({p1, c0});
            else if (h != 0.5 || g.space != MixSpace::Srgb)
                for (int k = 1; k < kSteps; ++k) {
                    double p = (double)k / kSteps, w = h == 0.5 ? p : std::pow(p, std::log(0.5) / std::log(h));  // (3.5.2)
                    out.push_back({p0 + (p1 - p0) * (float)p, interpolate_color(g.space, g.hue, c0, c1, w)});
                }
        }
        out.push_back({pos[i], stops[i].c});
        prev = i;
    }
    return out;
}
Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stopCollection(ID2D1RenderTarget* rt, const std::vector<std::pair<float, Color>>& stops,
                                                                 float from, float to, bool repeating, float alpha) {
    std::vector<D2D1_GRADIENT_STOP> s;
    float span = to - from;
    for (auto& [p, c] : stops) s.push_back({span > 0 ? (p - from) / span : 0.f, cf(Color{c.r, c.g, c.b, c.a * alpha})});
    D2D1_EXTEND_MODE extend = repeating ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP;
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> coll;
    // mixed with premultiplied alpha (CSS Images 4, 3.5.2), which only a device context offers: red to transparent
    // fades out red rather than going through a dark red
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection1> coll1;
    if (SUCCEEDED(rt->QueryInterface(IID_PPV_ARGS(&dc))) &&
        SUCCEEDED(dc->CreateGradientStopCollection(s.data(), (UINT32)s.size(), D2D1_COLOR_SPACE_SRGB, D2D1_COLOR_SPACE_SRGB,
                                                   D2D1_BUFFER_PRECISION_8BPC_UNORM, extend, D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED, &coll1)))
        coll = coll1;
    else
        rt->CreateGradientStopCollection(s.data(), (UINT32)s.size(), D2D1_GAMMA_2_2, extend, &coll);
    return coll;
}
// A conic gradient's tile of w by h (CSS Images 4, 3.3) as a bitmap: each pixel takes the colour at its angle around
// the centre, clockwise from the start angle, the stops mixed with premultiplied alpha
Microsoft::WRL::ComPtr<ID2D1Bitmap> conicBitmap(ID2D1RenderTarget* rt, const BgImage& g, float w, float h, int pw, int ph) {
    auto stops = resolveStops(g, 360);
    float first = stops.front().first, last = stops.back().first, period = last - first;
    float cx = g.cx.resolve(w), cy = g.cy.resolve(h);
    std::vector<uint8_t> px((size_t)pw * ph * 4);
    const double kPi = 3.14159265358979323846;
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) {
            double dx = (x + 0.5) * w / pw - cx, dy = (y + 0.5) * h / ph - cy;
            float a = (float)std::fmod(std::atan2(dx, -dy) * 180 / kPi - g.angle + 720.0, 360.0);
            if (g.repeating && period > 1e-3f) a = first + std::fmod(std::fmod(a - first, period) + period, period);
            Color c0 = stops.front().second, c1 = c0;
            float t = 0;
            if (a >= last) c0 = c1 = stops.back().second;
            else if (a > first)
                for (size_t i = 1; i < stops.size(); ++i)
                    if (a <= stops[i].first) {
                        c0 = stops[i - 1].second;
                        c1 = stops[i].second;
                        float span = stops[i].first - stops[i - 1].first;
                        t = span > 0 ? (a - stops[i - 1].first) / span : 1;
                        break;
                    }
            float al = c0.a + (c1.a - c0.a) * t;
            auto channel = [&](float v0, float v1) { return (uint8_t)std::lround(std::clamp(v0 * c0.a + (v1 * c1.a - v0 * c0.a) * t, 0.f, 1.f) * 255); };
            uint8_t* p = &px[((size_t)y * pw + x) * 4];
            p[0] = channel(c0.b, c1.b);
            p[1] = channel(c0.g, c1.g);
            p[2] = channel(c0.r, c1.r);
            p[3] = (uint8_t)std::lround(std::clamp(al, 0.f, 1.f) * 255);
        }
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    rt->CreateBitmap(D2D1::SizeU(pw, ph), px.data(), pw * 4, bp, &bmp);
    return bmp;
}

// A brush that paints the gradient of one tile whose top left corner is at the origin; `base` is the transform the
// brush needs before it is moved to a tile
Microsoft::WRL::ComPtr<ID2D1Brush> gradientBrush(ID2D1RenderTarget* rt, const BgImage& g, float w, float h, float alpha, Color& solid,
                                                 const BgPaint& paint, uint64_t gen, D2D1::Matrix3x2F& base) {
    Microsoft::WRL::ComPtr<ID2D1Brush> brush;
    base = D2D1::Matrix3x2F::Identity();
    if (g.stops.empty()) return brush;
    if (g.stops.size() == 1) {
        solid = g.stops[0].c;
        return brush;
    }
    if (g.k == BgImage::Conic) {
        float dpiX, dpiY;
        rt->GetDpi(&dpiX, &dpiY);
        int pw = std::clamp((int)std::ceil(w * dpiX / 96), 1, 1024), ph = std::clamp((int)std::ceil(h * dpiY / 96), 1, 1024);
        if (!paint.conic || paint.conicGen != gen || paint.conicW != w || paint.conicH != h) {
            paint.conic = conicBitmap(rt, g, w, h, pw, ph);
            paint.conicW = w;
            paint.conicH = h;
            paint.conicGen = gen;
        }
        if (!paint.conic) return brush;
        Microsoft::WRL::ComPtr<ID2D1BitmapBrush> bb;
        rt->CreateBitmapBrush(paint.conic.Get(),
                              D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                              &bb);
        if (!bb) return brush;
        bb->SetOpacity(alpha);
        base = D2D1::Matrix3x2F::Scale(w / pw, h / ph);
        brush = bb;
        return brush;
    }
    const double kPi = 3.14159265358979323846;
    if (g.k == BgImage::Linear) {
        double deg = g.angle, corner = std::atan2(h, w) * 180 / kPi;
        if (g.toCorner == (1 | 2)) deg = corner;
        else if (g.toCorner == (4 | 2)) deg = 180 - corner;
        else if (g.toCorner == (4 | 8)) deg = 180 + corner;
        else if (g.toCorner == (1 | 8)) deg = 360 - corner;
        double t = deg * kPi / 180, sx = std::sin(t), sy = -std::cos(t);
        float length = (float)(std::fabs(w * std::sin(t)) + std::fabs(h * std::cos(t)));
        auto stops = resolveStops(g, length);
        // the line the brush spans: the whole gradient line, or past it to the outer stops; a repeating gradient
        // repeats the span from its first stop to its last
        float from = g.repeating ? stops.front().first : std::min(0.f, stops.front().first);
        float to = g.repeating ? stops.back().first : std::max(length, stops.back().first);
        if (to - from < 1e-3f) {  // a repeating gradient of no length: its average colour, here its last
            solid = stops.back().second;
            return brush;
        }
        float cx = w / 2, cy = h / 2;
        D2D1_POINT_2F start = D2D1::Point2F((float)(cx - sx * length / 2 + sx * from), (float)(cy - sy * length / 2 + sy * from));
        D2D1_POINT_2F end = D2D1::Point2F((float)(cx - sx * length / 2 + sx * to), (float)(cy - sy * length / 2 + sy * to));
        auto coll = stopCollection(rt, stops, from, to, g.repeating, alpha);
        if (!coll) return brush;
        Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lb;
        rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(start, end), coll.Get(), &lb);
        brush = lb;
        return brush;
    }
    // radial (CSS Images 3, 3.2): the ending shape from the extent keyword
    float cx = g.cx.resolve(w), cy = g.cy.resolve(h), rx, ry;
    float dl = std::fabs(cx), dr = std::fabs(w - cx), dt = std::fabs(cy), db = std::fabs(h - cy);
    float sideX = 0, sideY = 0;
    switch (g.extent) {
        case 1: sideX = std::min(dl, dr); sideY = std::min(dt, db); break;  // closest-side
        case 3: sideX = std::max(dl, dr); sideY = std::max(dt, db); break;  // farthest-side
        case 2: sideX = std::min(dl, dr); sideY = std::min(dt, db); break;  // closest-corner
        default: sideX = std::max(dl, dr); sideY = std::max(dt, db); break; // farthest-corner
    }
    if (g.extent == 4) {
        rx = g.rx.resolve(w);
        ry = g.circle ? rx : g.ry.resolve(h);
    } else if (g.circle) {
        if (g.extent == 1) rx = ry = std::min(sideX, sideY);
        else if (g.extent == 3) rx = ry = std::max(sideX, sideY);
        else rx = ry = std::sqrt(sideX * sideX + sideY * sideY);
    } else if (g.extent == 0 || g.extent == 2) {  // an ellipse through the corner, of the side ellipse's proportions
        rx = sideX * 1.41421356f;
        ry = sideY * 1.41421356f;
    } else {
        rx = sideX;
        ry = sideY;
    }
    if (rx <= 0 || ry <= 0) {
        solid = g.stops.back().c;
        return brush;
    }
    auto stops = resolveStops(g, rx);
    float to = g.repeating ? std::max(stops.back().first, 1e-3f) : std::max(rx, stops.back().first);
    for (auto& s : stops) s.first = std::max(0.f, s.first);
    auto coll = stopCollection(rt, stops, 0, to, g.repeating, alpha);
    if (!coll) return brush;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> rb;
    float scale = to / rx;
    rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(0, 0), rx * scale, ry * scale), coll.Get(), &rb);
    brush = rb;
    return brush;
}
// The shape of a clip-path in its reference box x y w h (CSS Shapes 1, 3.1)
Microsoft::WRL::ComPtr<ID2D1Geometry> clipGeometry(ID2D1RenderTarget* rt, const ClipShape& s, float x, float y, float w, float h) {
    Microsoft::WRL::ComPtr<ID2D1Factory> f;
    rt->GetFactory(&f);
    Microsoft::WRL::ComPtr<ID2D1Geometry> out;
    switch (s.k) {
        case ClipShape::Inset: {
            float t = s.len[0].resolve(h), r = s.len[1].resolve(w), b = s.len[2].resolve(h), l = s.len[3].resolve(w);
            D2D1_RECT_F rect = D2D1::RectF(x + l, y + t, std::max(x + l, x + w - r), std::max(y + t, y + h - b));
            CornerRadii c = s.round ? used_radii(*s.round, w, h, rect.right - rect.left, rect.bottom - rect.top) : CornerRadii{};
            out = rounded_rect_geometry(f.Get(), rect, c);
            break;
        }
        case ClipShape::Circle:
        case ClipShape::Ellipse: {
            float cx = s.cx.resolve(w), cy = s.cy.resolve(h);
            float sideX[2] = {std::min(cx, w - cx), std::max(cx, w - cx)}, sideY[2] = {std::min(cy, h - cy), std::max(cy, h - cy)};
            float rx, ry;
            if (s.k == ClipShape::Circle) {
                // a percentage is of the box's diagonal over the square root of two
                if (s.radiusKw[0] == 1) rx = std::min(sideX[0], sideY[0]);
                else if (s.radiusKw[0] == 2) rx = std::max(sideX[1], sideY[1]);
                else rx = s.len[0].resolve(std::sqrt(w * w + h * h) / 1.41421356f);
                ry = rx;
            } else {
                rx = s.radiusKw[0] ? sideX[s.radiusKw[0] - 1] : s.len[0].resolve(w);
                ry = s.radiusKw[1] ? sideY[s.radiusKw[1] - 1] : s.len[1].resolve(h);
            }
            Microsoft::WRL::ComPtr<ID2D1EllipseGeometry> g;
            f->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(x + cx, y + cy), std::max(0.f, rx), std::max(0.f, ry)), &g);
            out = g;
            break;
        }
        case ClipShape::Url: {  // the clipPath's shapes in the user space, the box's corner its origin (and its size the unit)
            D2D1::Matrix3x2F place = s.boxUnits ? D2D1::Matrix3x2F::Scale(w, h) * D2D1::Matrix3x2F::Translation(x, y) : D2D1::Matrix3x2F::Translation(x, y);
            std::vector<Microsoft::WRL::ComPtr<ID2D1Geometry>> parts;
            for (const ClipShape::Outline& o : s.outlines) {
                std::vector<SvgShape::Op> ops(o.ops.size());
                for (size_t i = 0; i < ops.size(); ++i) ops[i] = (SvgShape::Op)o.ops[i];
                auto g = svg_outline_geometry(f.Get(), ops, o.args, o.evenOdd);
                Microsoft::WRL::ComPtr<ID2D1TransformedGeometry> moved;
                if (g && SUCCEEDED(f->CreateTransformedGeometry(g.Get(), D2D1::Matrix3x2F(o.m[0], o.m[1], o.m[2], o.m[3], o.m[4], o.m[5]) * place, &moved)))
                    parts.push_back(moved);
            }
            if (parts.empty()) {  // (a clipPath with nothing in it: nothing shows)
                Microsoft::WRL::ComPtr<ID2D1RectangleGeometry> none;
                f->CreateRectangleGeometry(D2D1::RectF(0, 0, 0, 0), &none);
                out = none;
                break;
            }
            // the union of what each shape covers, each by its own clip-rule (CSS Masking 1, 6.1: a group would fill
            // them all by one rule)
            Microsoft::WRL::ComPtr<ID2D1Geometry> all = parts[0];
            for (size_t k = 1; k < parts.size(); ++k) {
                Microsoft::WRL::ComPtr<ID2D1PathGeometry> joined;
                Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
                if (FAILED(f->CreatePathGeometry(&joined)) || FAILED(joined->Open(&sink))) break;
                all->CombineWithGeometry(parts[k].Get(), D2D1_COMBINE_MODE_UNION, nullptr, sink.Get());
                if (FAILED(sink->Close())) break;
                all = joined;
            }
            out = all;
            break;
        }
        case ClipShape::Polygon: {
            Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(f->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return out;
            sink->SetFillMode(s.evenOdd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
            for (size_t i = 0; i < s.points.size(); ++i) {
                D2D1_POINT_2F p = D2D1::Point2F(x + s.points[i].first.resolve(w), y + s.points[i].second.resolve(h));
                if (i == 0) sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED);
                else sink->AddLine(p);
            }
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            out = g;
            break;
        }
    }
    return out;
}
}  // namespace

int image_frame_at(const ImageRes& im, double now, double* changesIn) {
    if (changesIn) *changesIn = -1;
    if (im.frames.size() < 2 || im.shownSince < 0) return 0;
    double total = 0, t = now - im.shownSince;
    for (int d : im.delays) total += d;
    if (total <= 0) return 0;
    if (im.loops > 0 && t >= total * im.loops) return (int)im.frames.size() - 1;  // played out: it stays on its last frame
    t = std::fmod(t, total);
    for (size_t i = 0; i < im.delays.size() && i < im.frames.size(); ++i) {
        if (t < im.delays[i]) {
            if (changesIn) *changesIn = im.delays[i] - t;
            return (int)i;
        }
        t -= im.delays[i];
    }
    return (int)im.frames.size() - 1;
}

ID2D1Bitmap* image_bitmap(ID2D1RenderTarget* rt, ImageRes& im, uint64_t gen) {
    int k = 0;
    if (!im.frames.empty()) {  // an animation starts when it is first shown, as in other browsers
        double now = now_ms();
        if (im.shownSince < 0) im.shownSince = now;
        k = image_frame_at(im, now);
    }
    const std::vector<uint8_t>& px = im.frames.empty() ? im.px : im.frames[(size_t)k];
    if (!im.bmp || im.gen != gen) {
        im.bmp.Reset();
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        rt->CreateBitmap(D2D1::SizeU(im.w, im.h), px.data(), im.w * 4, bp, &im.bmp);
        im.gen = gen;
        im.shown = k;
    } else if (k != im.shown) {
        im.bmp->CopyFromMemory(nullptr, px.data(), im.w * 4);
        im.shown = k;
    }
    return im.bmp.Get();
}

// The curve of a background layer's clip box (5.3): the border box's, or that curve moved in by the borders
// (padding-box) and the padding too (content-box)
static CornerRadii clipRadii(const DItem& it, const BgPaint& p, int clipWhich) {
    CornerRadii rad = p.radii ? used_radii(*p.radii, it.w, it.h) : CornerRadii{};
    if (rad.any() && (clipWhich == 1 || clipWhich == 2)) {
        float e[4];
        for (int k = 0; k < 4; ++k) e[k] = p.b[k] + (clipWhich == 2 ? p.p[k] : 0);
        rad = moved_radii(rad, e[0], e[1], e[2], e[3]);
    }
    return rad;
}

void paint_background(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const DItem& it, std::vector<ImageRes>& imgs, uint64_t gen) {
    const BgPaint& p = *it.bg;
    const Background& bg = *p.bg;
    RectF4 border{it.x, it.y, it.w, it.h};
    int clipWhich = cyclic(bg.clip, p.layer, (uint8_t)0);
    RectF4 clip = boxOf(border, p, clipWhich == 3 ? 0 : clipWhich);
    if (p.colour) {  // the background colour, in its clip box
        if (clip.w <= 0 || clip.h <= 0) return;
        br->SetColor(cf(it.c));
        fill_rounded(rt, br, D2D1::RectF(clip.x, clip.y, clip.x + clip.w, clip.y + clip.h), clipRadii(it, p, clipWhich));
        return;
    }
    const BgImage& image = bg.images[p.layer];
    RectF4 area = boxOf(border, p, cyclic(bg.origin, p.layer, (uint8_t)1));
    if (clip.w <= 0 || clip.h <= 0 || area.w <= 0 || area.h <= 0) return;
    // the tile size (3.9): an image's own size, a gradient's the positioning area's
    float iw = area.w, ih = area.h;
    ImageRes* picture = nullptr;
    if (image.k == BgImage::Url) {
        if (p.img < 0 || p.img >= (int)imgs.size() || imgs[p.img].w <= 0) return;
        picture = &imgs[p.img];
        iw = (float)picture->w;
        ih = (float)picture->h;
    }
    static const BgSize autoSize;
    const BgSize& size = cyclic(bg.size, p.layer, autoSize);
    float tw = iw, th = ih;
    if (size.mode == 1 || size.mode == 2) {
        float k = size.mode == 1 ? std::max(area.w / iw, area.h / ih) : std::min(area.w / iw, area.h / ih);
        tw = iw * k;
        th = ih * k;
    } else {
        bool wAuto = !size.w.definite(), hAuto = !size.h.definite();
        if (!wAuto) tw = size.w.resolve(area.w);
        if (!hAuto) th = size.h.resolve(area.h);
        if (wAuto && !hAuto) tw = picture ? th * iw / ih : area.w;
        if (hAuto && !wAuto) th = picture ? tw * ih / iw : area.h;
    }
    if (tw <= 0 || th <= 0) return;
    uint16_t rep = cyclic(bg.repeat, p.layer, (uint16_t)0);
    int rx = rep & 0xff, ry = rep >> 8;
    if (rx == 3) tw = area.w / std::max(1.f, std::round(area.w / tw));  // round: a whole number of tiles (3.4)
    if (ry == 3) th = area.h / std::max(1.f, std::round(area.h / th));
    static const BgPos origin0;
    const BgPos& pos = cyclic(bg.pos, p.layer, origin0);
    auto place = [](const Len& l, float room) { return l.u == Len::Pct ? room * l.v / 100.f + l.off : l.resolve(room); };
    float tx = area.x + place(pos.x, area.w - tw), ty = area.y + place(pos.y, area.h - th);
    bool repeatX = rx != 1, repeatY = ry != 1;
    // what the tiles may cover: the clip box, and the one row or column of a direction that does not repeat
    float x0 = clip.x, y0 = clip.y, x1 = clip.x + clip.w, y1 = clip.y + clip.h;
    if (!repeatX) { x0 = std::max(x0, tx); x1 = std::min(x1, tx + tw); }
    if (!repeatY) { y0 = std::max(y0, ty); y1 = std::min(y1, ty + th); }
    if (x1 <= x0 || y1 <= y0) return;
    // rounded corners clip the background to the clip box's curve
    bool layer = false;
    if (CornerRadii rad = clipRadii(it, p, clipWhich); rad.any()) {
        Microsoft::WRL::ComPtr<ID2D1Factory> factory;
        rt->GetFactory(&factory);
        if (auto rounded = rad.any() ? rounded_rect_geometry(factory.Get(), D2D1::RectF(clip.x, clip.y, clip.x + clip.w, clip.y + clip.h), rad) : nullptr) {
            rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), rounded.Get()), nullptr);
            layer = true;
        }
    }
    float alpha = it.c.a;
    if (picture) {
        image_bitmap(rt, *picture, gen);
        if (picture->bmp) {
            Microsoft::WRL::ComPtr<ID2D1BitmapBrush> brush;
            rt->CreateBitmapBrush(picture->bmp.Get(),
                                  D2D1::BitmapBrushProperties(repeatX ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP,
                                                              repeatY ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP,
                                                              D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                                  &brush);
            if (brush) {
                brush->SetTransform(D2D1::Matrix3x2F::Scale(tw / iw, th / ih) * D2D1::Matrix3x2F::Translation(tx, ty));
                brush->SetOpacity(alpha);
                rt->FillRectangle(D2D1::RectF(x0, y0, x1, y1), brush.Get());
            }
        }
    } else {
        Color solid{};
        D2D1::Matrix3x2F base;
        auto brush = gradientBrush(rt, image, tw, th, alpha, solid, p, gen, base);
        if (!brush && solid.a > 0) {
            br->SetColor(cf(Color{solid.r, solid.g, solid.b, solid.a * alpha}));
            rt->FillRectangle(D2D1::RectF(x0, y0, x1, y1), br);
        } else if (brush) {
            // the tiles the covered area meets, each painted with the brush moved to its corner
            float fx = repeatX ? tx - std::ceil((tx - x0) / tw) * tw : tx, fy = repeatY ? ty - std::ceil((ty - y0) / th) * th : ty;
            int count = 0;
            for (float yy = fy; yy < y1 && count < 4000; yy += th) {
                for (float xx = fx; xx < x1 && count < 4000; xx += tw, ++count) {
                    float a0 = std::max(x0, xx), b0 = std::max(y0, yy), a1 = std::min(x1, xx + tw), b1 = std::min(y1, yy + th);
                    if (a1 > a0 && b1 > b0) {
                        brush->SetTransform(base * D2D1::Matrix3x2F::Translation(xx, yy));
                        rt->FillRectangle(D2D1::RectF(a0, b0, a1, b1), brush.Get());
                    }
                    if (!repeatX) break;
                }
                if (!repeatY) break;
            }
        }
    }
    if (layer) rt->PopLayer();
}

namespace {
// The radii an item's box is drawn with: an outline's follow the border box's corners, radiiOut further out
CornerRadii itemRadii(const DItem& it) {
    if (!it.radii) return {};
    float o = it.radiiOut;
    CornerRadii c = used_radii(*it.radii, std::max(0.f, it.w - 2 * o), std::max(0.f, it.h - 2 * o));
    return o != 0 ? moved_radii(c, -o, -o, -o, -o) : c;
}
// The four corners the same ellipse: what Direct2D's rounded rectangle draws
bool uniformRadii(const CornerRadii& c) {
    for (int i = 1; i < 4; ++i)
        if (c.x[i] != c.x[0] || c.y[i] != c.y[0]) return false;
    return true;
}
Microsoft::WRL::ComPtr<ID2D1Geometry> polygonGeometry(ID2D1Factory* f, const std::vector<D2D1_POINT_2F>& pts) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (pts.size() < 3 || FAILED(f->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(pts.data() + 1, (UINT32)pts.size() - 1);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return path;
}
// The part of the border box that side i of the border paints where the sides differ (5.6, which leaves the shape
// of the change open): the points nearer that side than the others, each distance counted in its side's widths. The
// lines between run from each outer corner through the inner one, as other browsers draw them, and divide a rounded
// corner too. i: 0 top, 1 right, 2 bottom, 3 left.
std::vector<D2D1_POINT_2F> sideRegion(D2D1_RECT_F r, const float* w, int i) {
    std::vector<D2D1_POINT_2F> poly = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    auto dist = [&](int side, D2D1_POINT_2F p) {
        return side == 0 ? p.y - r.top : side == 1 ? r.right - p.x : side == 2 ? r.bottom - p.y : p.x - r.left;
    };
    for (int k = 0; k < 4; ++k) {  // keep where dist(i) / w[i] <= dist(k) / w[k]
        if (k == i) continue;
        auto g = [&](D2D1_POINT_2F p) { return dist(i, p) * w[k] - dist(k, p) * w[i]; };
        std::vector<D2D1_POINT_2F> kept;
        for (size_t j = 0; j < poly.size(); ++j) {
            D2D1_POINT_2F a = poly[j], b = poly[(j + 1) % poly.size()];
            float ga = g(a), gb = g(b);
            if (ga <= 0) kept.push_back(a);
            if ((ga <= 0) != (gb <= 0)) {
                float t = ga / (ga - gb);
                kept.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
            }
        }
        poly = std::move(kept);
    }
    return poly;
}
bool sameColour(const Color& a, const Color& b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
}  // namespace

Microsoft::WRL::ComPtr<ID2D1Geometry> rounded_rect_geometry(ID2D1Factory* f, D2D1_RECT_F r, const CornerRadii& c) {
    if (!c.any()) {
        Microsoft::WRL::ComPtr<ID2D1RectangleGeometry> g;
        f->CreateRectangleGeometry(r, &g);
        return g;
    }
    if (uniformRadii(c)) {
        Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> g;
        f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, c.x[0], c.y[0]), &g);
        return g;
    }
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(f->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    // clockwise from the end of the top-left corner; each corner a quarter of its ellipse (none for a square one)
    const D2D1_POINT_2F starts[4] = {{r.right - c.x[1], r.top}, {r.right, r.bottom - c.y[2]}, {r.left + c.x[3], r.bottom}, {r.left, r.top + c.y[0]}};
    const D2D1_POINT_2F ends[4] = {{r.right, r.top + c.y[1]}, {r.right - c.x[2], r.bottom}, {r.left, r.bottom - c.y[3]}, {r.left + c.x[0], r.top}};
    sink->BeginFigure(ends[3], D2D1_FIGURE_BEGIN_FILLED);
    for (int k = 0; k < 4; ++k) {
        int corner = (k + 1) % 4;
        sink->AddLine(starts[k]);
        if (c.x[corner] > 0 && c.y[corner] > 0)
            sink->AddArc(D2D1::ArcSegment(ends[k], D2D1::SizeF(c.x[corner], c.y[corner]), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return path;
}
// The ring of a border between two depths into it, each side's own (from and to, top right bottom left), its corners
// following the border's curves
Microsoft::WRL::ComPtr<ID2D1Geometry> ring_between(ID2D1Factory* f, D2D1_RECT_F r, const CornerRadii& c, const float* from, const float* to) {
    auto at = [&](const float* d) {
        D2D1_RECT_F q = D2D1::RectF(r.left + d[3], r.top + d[0], std::max(r.left + d[3], r.right - d[1]), std::max(r.top + d[0], r.bottom - d[2]));
        return rounded_rect_geometry(f, q, moved_radii(c, d[0], d[1], d[2], d[3]));
    };
    auto outer = at(from), inner = at(to);
    if (!outer || !inner) return nullptr;
    ID2D1Geometry* both[2] = {outer.Get(), inner.Get()};
    Microsoft::WRL::ComPtr<ID2D1GeometryGroup> ring;  // (the inner shape lies inside the outer: alternate filling leaves it out)
    if (FAILED(f->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, both, 2, &ring))) return nullptr;
    return ring;
}
Microsoft::WRL::ComPtr<ID2D1Geometry> border_ring_geometry(ID2D1Factory* f, D2D1_RECT_F r, const CornerRadii& c, const float* bw) {
    const float none[4] = {};
    return ring_between(f, r, c, none, bw);
}
void fill_rounded(ID2D1RenderTarget* rt, ID2D1Brush* br, D2D1_RECT_F r, const CornerRadii& c) {
    if (!c.any()) {
        rt->FillRectangle(r, br);
    } else if (uniformRadii(c)) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(r, c.x[0], c.y[0]), br);
    } else {
        Microsoft::WRL::ComPtr<ID2D1Factory> f;
        rt->GetFactory(&f);
        if (auto g = rounded_rect_geometry(f.Get(), r, c)) rt->FillGeometry(g.Get(), br);
    }
}

// ---- border styles (CSS Backgrounds 3, 4.2, which leaves how they look to the UA): drawn as Chrome draws them

// A side's style as drawn: double narrower than 3px, and groove or ridge 1px wide or less, are drawn solid
static uint8_t drawnStyle(uint8_t style, float w) {
    if (style == LS_Double && w < 3) return LS_Solid;
    if ((style == LS_Groove || style == LS_Ridge) && w <= 1) return LS_Solid;
    return style;
}
// Whether a side of an inset border is the darker one (its top and left; an outset border's bottom and right; a groove
// or ridge is inset in one half and outset in the other)
static bool darkerSide(int side, bool inset) { return (side == 0 || side == 3) == inset; }
// Chrome's lighter and darker shades: each channel scaled so that the largest goes up or down by a third (black lightens
// to a grey of 84 and white darkens to 171), and kept to 8 bits
static float shadeChannel(float v) { return std::floor(std::clamp(v, 0.f, 1.f) * 255.99998f) / 255.f; }
static Color lighter(Color c) {
    float v = std::max({c.r, c.g, c.b});
    if (v <= 0) return Color{84 / 255.f, 84 / 255.f, 84 / 255.f, c.a};
    float k = std::min(1.f, v + 0.33f) / v;
    return Color{shadeChannel(c.r * k), shadeChannel(c.g * k), shadeChannel(c.b * k), c.a};
}
static Color darker(Color c) {
    if (c.r >= 1 && c.g >= 1 && c.b >= 1) return Color{171 / 255.f, 171 / 255.f, 171 / 255.f, c.a};
    float v = std::max({c.r, c.g, c.b}), k = v <= 0 ? 0 : std::max(0.f, (v - 0.33f) / v);
    return Color{shadeChannel(c.r * k), shadeChannel(c.g * k), shadeChannel(c.b * k), c.a};
}
// The colour of an inset or outset side, or of a groove's or ridge's half: the darker side darker, the other lighter;
// a colour about as dark as rgb(32, 32, 32) or darker lightens on both (the darker side less), and one about as light
// as rgb(235, 235, 235) or lighter stays as it is on the lighter side
static Color shadedColour(Color c, bool darkerOne) {
    auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    float luminance = 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b);
    if (luminance <= 0.014443844f) return darkerOne ? lighter(c) : lighter(lighter(c));
    if (darkerOne) return darker(c);
    return luminance > 0.83077f ? c : lighter(c);
}
// Chrome's fitting of marks `mark` long, `gap` apart, to a length: of the two counts round the one the gap asks for,
// the one whose gap, stretched or shrunk so that marks start and end the length (or go round it, closed), is nearer it
static float fittedGap(float length, float mark, float gap, bool closed, int& count) {
    int fewer = std::max(1, (int)std::floor((closed ? length : length + gap) / (mark + gap))), more = fewer + 1;
    auto gapFor = [&](int n) {
        int gaps = closed ? n : n - 1;
        return gaps > 0 ? (length - n * mark) / gaps : 0.f;
    };
    float a = gapFor(fewer), b = gapFor(more);
    count = b <= 0 || std::fabs(a - gap) <= std::fabs(b - gap) ? fewer : more;
    return count == fewer ? a : b;
}
// A dashed or dotted side, in its part of the border (the caller clips to it). Dashes are three times as long as the
// width and two apart below 3px, else twice as long and one apart; dots are as wide as the side, about one apart. Both
// run the side's whole outer length, gaps fitted so that one starts and one ends it (a side too short for two dashes
// is solid, and one too short for two dots has one); a wide dot is round, a dot of 3px or less square. With rounded
// corners they go round the middle of the border instead, as one closed line.
static void paintBrokenSide(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, D2D1_RECT_F r, const CornerRadii& rad, const float* w, int side, bool dotted) {
    float t = w[side];
    Microsoft::WRL::ComPtr<ID2D1Factory> f;
    rt->GetFactory(&f);
    if (rad.any()) {
        float h[4];
        for (int k = 0; k < 4; ++k) h[k] = w[k] / 2;
        D2D1_RECT_F mid = D2D1::RectF(r.left + h[3], r.top + h[0], std::max(r.left + h[3], r.right - h[1]), std::max(r.top + h[0], r.bottom - h[2]));
        auto line = rounded_rect_geometry(f.Get(), mid, moved_radii(rad, h[0], h[1], h[2], h[3]));
        float length = 0;
        if (!line || FAILED(line->ComputeLength(nullptr, &length)) || length <= 0) return;
        int n = 0;
        float mark = dotted ? t : (t < 3 ? 3 * t : 2 * t), gap = fittedGap(length, mark, dotted ? t : (t < 3 ? 2 * t : t), true, n);
        float dashes[2] = {dotted ? 0.f : mark / t, (dotted ? mark + gap : gap) / t};  // (in widths; a dot is a dash of none, round)
        D2D1_CAP_STYLE cap = dotted ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT;
        Microsoft::WRL::ComPtr<ID2D1StrokeStyle> style;
        if (FAILED(f->CreateStrokeStyle(D2D1::StrokeStyleProperties(cap, cap, cap, D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_CUSTOM, 0), dashes, 2,
                                        &style)))
            return;
        rt->DrawGeometry(line.Get(), br, t, style.Get());
        return;
    }
    bool across = side == 0 || side == 2;  // (the side runs across the box: top or bottom)
    float from = across ? r.left : r.top, length = across ? r.right - r.left : r.bottom - r.top;
    float edge = side == 0 ? r.top : side == 1 ? r.right - t : side == 2 ? r.bottom - t : r.left;  // (where it starts across)
    auto piece = [&](float at, float len) {  // a dash, or a square dot, from `at` along the side
        rt->FillRectangle(across ? D2D1::RectF(at, edge, at + len, edge + t) : D2D1::RectF(edge, at, edge + t, at + len), br);
    };
    int n = 0;
    if (dotted) {
        float gap = 0;
        if (length < 2 * t) n = 1, from += (length - t) / 2;
        else gap = fittedGap(length, t, t, false, n);
        for (int k = 0; k < n; ++k) {
            float at = from + k * (t + gap);
            if (t <= 3) {
                piece(at, t);
                continue;
            }
            float c = at + t / 2, m = edge + t / 2;
            rt->FillEllipse(D2D1::Ellipse(across ? D2D1::Point2F(c, m) : D2D1::Point2F(m, c), t / 2, t / 2), br);
        }
        return;
    }
    float dash = t < 3 ? 3 * t : 2 * t, gap = t < 3 ? 2 * t : t;
    if (length <= 2 * dash) {
        piece(from, length);
        return;
    }
    if (length <= 2 * dash + gap) {
        float k = length / (2 * dash + gap);
        dash *= k, gap *= k, n = 2;
    } else {
        gap = fittedGap(length, dash, gap, false, n);
    }
    for (int k = 0; k < n; ++k) piece(from + k * (dash + gap), dash);
}
// The part of a square-cornered border (r outside, in inside) that side i paints: its trapezoid, cut on the diagonal
// from each outer corner to the inner one, or the whole of a corner where `whole` says so (at its start, the corner it
// shares with the side before it, and at its end): where the side painted after it there covers its own half, so that
// no seam of two antialiased edges shows on the diagonal
static std::vector<D2D1_POINT_2F> sidePart(D2D1_RECT_F r, D2D1_RECT_F in, int i, const bool whole[2]) {
    const D2D1_POINT_2F o[4] = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    const D2D1_POINT_2F n[4] = {{in.left, in.top}, {in.right, in.top}, {in.right, in.bottom}, {in.left, in.bottom}};
    // (where the side's inner edge meets the outer edge of the side before it, and of the side after it)
    const D2D1_POINT_2F atStart[4] = {{r.left, in.top}, {in.right, r.top}, {r.right, in.bottom}, {in.left, r.bottom}};
    const D2D1_POINT_2F atEnd[4] = {{r.right, in.top}, {in.right, r.bottom}, {r.left, in.bottom}, {in.left, r.top}};
    int j = (i + 1) % 4;
    std::vector<D2D1_POINT_2F> part = {o[i], o[j]};
    if (whole[1]) part.push_back(atEnd[i]);
    part.push_back(n[j]);
    part.push_back(n[i]);
    if (whole[0]) part.push_back(atStart[i]);
    return part;
}
// A border with a side that is not solid, inset or outset: each side in its own part of the border, drawn by its
// style. A double side is two lines, a third of the width each (rounded) with the rest between; a groove's outer half
// is inset and its inner half outset (a ridge's the other way round), the outer half the larger by a pixel when the
// width is odd. As in Chrome, the dotted, dashed and double sides are painted first, then the grooves, ridges, insets
// and outsets, then the solid ones. With square corners and opaque colours a side paints the whole of a corner where
// the side after it fills its own half (or where the two are alike in style and colour); otherwise, and with rounded
// corners (sideRegion), the sides meet on the diagonals.
static void paintStyledBorder(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const DItem& it, const uint8_t* style, D2D1_RECT_F r, const CornerRadii& rad) {
    const float* w = it.bw;
    Microsoft::WRL::ComPtr<ID2D1Factory> f;
    rt->GetFactory(&f);
    auto rank = [&](int i) {
        uint8_t s = style[i];
        int group = s == LS_Dotted || s == LS_Dashed || s == LS_Double ? 0 : s == LS_Solid ? 2 : 1;
        static const int sideOrder[4] = {0, 2, 1, 3};  // (top, bottom, right, left)
        return group * 4 + sideOrder[i];
    };
    auto fills = [&](int i) { return style[i] != LS_Dotted && style[i] != LS_Dashed && style[i] != LS_Double; };
    auto paints = [&](int i) { return w[i] > 0 && !it.bc[i].transparent(); };
    bool opaque = true;
    for (int i = 0; i < 4; ++i)
        if (paints(i) && it.bc[i].a < 1) opaque = false;
    D2D1_RECT_F in = D2D1::RectF(r.left + w[3], r.top + w[0], std::max(r.left + w[3], r.right - w[1]), std::max(r.top + w[0], r.bottom - w[2]));
    int order[4] = {0, 1, 2, 3};
    std::sort(order, order + 4, [&](int a, int b) { return rank(a) < rank(b); });
    // four sides alike that make one line round the box (double, or dotted or dashed with rounded corners): painted
    // once, as a whole (a side's part would cut it on the diagonals)
    bool once = !fills(0) && (rad.any() || style[0] == LS_Double);
    for (int k = 0; k < 4; ++k) once = once && paints(k) && style[k] == style[0] && w[k] == w[0] && sameColour(it.bc[k], it.bc[0]);
    float none[4] = {}, third[4], twoThirds[4], half[4];
    for (int k = 0; k < 4; ++k) third[k] = std::round(w[k] / 3), twoThirds[k] = std::round(w[k] * 2 / 3), half[k] = std::floor((w[k] + 1) / 2);
    auto band = [&](const float* from, const float* to, Color c) {
        if (c.transparent()) return;
        if (auto g = ring_between(f.Get(), r, rad, from, to)) {
            br->SetColor(cf(c));
            rt->FillGeometry(g.Get(), br);
        }
    };
    for (int i : order) {
        const Color& c = it.bc[i];
        if (!paints(i)) continue;
        if (!once) {
            bool whole[2];
            for (int end = 0; end < 2; ++end) {
                int a = end ? (i + 1) % 4 : (i + 3) % 4;  // (the side it shares that corner with)
                bool alike = !fills(i) && style[a] == style[i] && sameColour(it.bc[a], c);
                whole[end] = opaque && paints(a) && (alike || (rank(a) > rank(i) && fills(a)));
            }
            auto part = polygonGeometry(f.Get(), rad.any() ? sideRegion(r, w, i) : sidePart(r, in, i, whole));
            if (!part) continue;
            rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), part.Get()), nullptr);
        }
        switch (style[i]) {
            case LS_Dashed:
            case LS_Dotted:
                br->SetColor(cf(c));
                paintBrokenSide(rt, br, r, rad, w, i, style[i] == LS_Dotted);
                break;
            case LS_Double:
                band(none, third, c);
                band(twoThirds, w, c);
                break;
            case LS_Groove:
            case LS_Ridge: {
                bool insetOuter = style[i] == LS_Groove;
                band(none, half, shadedColour(c, darkerSide(i, insetOuter)));
                band(half, w, shadedColour(c, darkerSide(i, !insetOuter)));
                break;
            }
            case LS_Inset:
            case LS_Outset:
                band(none, w, shadedColour(c, darkerSide(i, style[i] == LS_Inset)));
                break;
            default:
                band(none, w, c);
        }
        if (once) break;
        rt->PopLayer();
    }
}

// A box's background colour inside its corners, then its border: the sides that are as wide and of one colour as a
// whole, sides of different colours each in its own part (sideRegion), and sides of other styles by paintStyledBorder
void paintBox(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const DItem& it) {
    D2D1_RECT_F r = D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h);
    const float* w = it.bw;
    CornerRadii rad = itemRadii(it);
    if (!it.c.transparent()) {
        br->SetColor(cf(it.c));
        fill_rounded(rt, br, r, rad);
    }
    uint8_t style[4];
    Color bc[4];  // (an inset or outset side in its own shade)
    bool plain = true;
    for (int i = 0; i < 4; ++i) {
        style[i] = drawnStyle(it.bs[i], w[i]);
        bool shaded = style[i] == LS_Inset || style[i] == LS_Outset;
        bc[i] = shaded ? shadedColour(it.bc[i], darkerSide(i, style[i] == LS_Inset)) : it.bc[i];
        if (w[i] > 0 && style[i] != LS_Solid && !shaded) plain = false;
    }
    if (!plain) {
        paintStyledBorder(rt, br, it, style, r, rad);
        return;
    }
    const Color* colour = nullptr;
    bool oneColour = true;
    for (int i = 0; i < 4; ++i)
        if (w[i] > 0) {
            if (!colour) colour = &bc[i];
            else if (!sameColour(*colour, bc[i])) oneColour = false;
        }
    if (!colour || (oneColour && colour->transparent())) return;
    D2D1_RECT_F in = D2D1::RectF(r.left + w[3], r.top + w[0], std::max(r.left + w[3], r.right - w[1]), std::max(r.top + w[0], r.bottom - w[2]));
    Microsoft::WRL::ComPtr<ID2D1Factory> f;
    if (!rad.any() && oneColour) {  // four rectangles that do not overlap, or a translucent colour would be darker there
        br->SetColor(cf(*colour));
        if (w[0] > 0) rt->FillRectangle(D2D1::RectF(r.left, r.top, r.right, in.top), br);
        if (w[2] > 0) rt->FillRectangle(D2D1::RectF(r.left, in.bottom, r.right, r.bottom), br);
        if (w[3] > 0) rt->FillRectangle(D2D1::RectF(r.left, in.top, in.left, in.bottom), br);
        if (w[1] > 0) rt->FillRectangle(D2D1::RectF(in.right, in.top, r.right, in.bottom), br);
        return;
    }
    if (oneColour && uniformRadii(rad) && rad.x[0] == rad.y[0] && rad.x[0] >= w[0] && w[0] == w[1] && w[1] == w[2] && w[2] == w[3]) {
        float h = w[0] / 2;  // (one width and round corners no smaller: a stroke along the middle of the border)
        br->SetColor(cf(*colour));
        rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h), rad.x[0] - h, rad.x[0] - h), br, w[0]);
        return;
    }
    rt->GetFactory(&f);
    if (!rad.any()) {  // square corners: each side its part (sidePart), the one painted first at a corner the whole of it
        bool opaque = true;
        for (int i = 0; i < 4; ++i)
            if (w[i] > 0 && bc[i].a < 1) opaque = false;
        for (int i = 0; i < 4; ++i) {
            if (w[i] <= 0 || bc[i].transparent()) continue;
            int before = (i + 3) % 4, after = (i + 1) % 4;
            bool whole[2] = {opaque && before > i && w[before] > 0, opaque && after > i && w[after] > 0};
            if (auto g = polygonGeometry(f.Get(), sidePart(r, in, i, whole))) {
                br->SetColor(cf(bc[i]));
                rt->FillGeometry(g.Get(), br);
            }
        }
        return;
    }
    auto ring = border_ring_geometry(f.Get(), r, rad, w);
    if (!ring) return;
    if (oneColour) {
        br->SetColor(cf(*colour));
        rt->FillGeometry(ring.Get(), br);
        return;
    }
    for (int i = 0; i < 4; ++i) {
        if (w[i] <= 0 || bc[i].transparent()) continue;
        auto part = polygonGeometry(f.Get(), sideRegion(r, w, i));
        if (!part) continue;
        rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), part.Get()), nullptr);
        br->SetColor(cf(bc[i]));
        rt->FillGeometry(ring.Get(), br);
        rt->PopLayer();
    }
}

// ---- shadows (CSS Backgrounds 3, 7.1; CSS Text Decoration 3, 4)

// A shadow's radius at a corner (7.1.1): the box's, grown by the spread (shrunk when it is negative, not below 0); a
// radius smaller than the spread grows by less, the spread times 1 + (r - 1)^3 for r the radius over the spread, so
// that a corner turns from round to sharp smoothly. A square corner stays square.
float spreadRadius(float r, float spread) {
    if (r <= 0) return 0;
    float a = std::fabs(spread);
    if (a > 0 && r < a) {
        float k = r / a - 1;
        spread *= 1 + k * k * k;
    }
    return std::max(0.f, r + spread);
}
// a outside b: a path geometry of the area of a that b does not cover
Microsoft::WRL::ComPtr<ID2D1Geometry> without(ID2D1Factory* f, ID2D1Geometry* a, ID2D1Geometry* b) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(f->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    a->CombineWithGeometry(b, D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get());
    sink->Close();
    return path;
}
D2D1_RECT_F grow(D2D1_RECT_F r, float e) { return D2D1::RectF(r.left - e, r.top - e, r.right + e, r.bottom + e); }

// A blurred shadow (7.1.1; CSS Text Decoration 3, 4): what `draw` paints over `area`, in the shadow's colour, softened by
// a Gaussian blur whose standard deviation is half the blur radius, as a Direct2D effect on a picture of the area and
// three deviations round it. A picture larger than 2048 on a side is made at a lower resolution, which costs a blur
// next to nothing. False if the target runs no effects (the caller then paints the shadow sharp).
static bool paintBlurred(ID2D1RenderTarget* rt, D2D1_RECT_F area, float blur, const std::function<void(ID2D1RenderTarget*)>& draw) {
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
    if (FAILED(rt->QueryInterface(IID_PPV_ARGS(&dc)))) return false;
    float sigma = blur / 2;
    D2D1_RECT_F r = grow(area, std::ceil(3 * sigma) + 1);
    r = D2D1::RectF(std::floor(r.left), std::floor(r.top), std::ceil(r.right), std::ceil(r.bottom));
    float w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return true;
    float k = std::min(1.f, 2048.f / std::max(w, h));
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> brt;
    if (FAILED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(std::ceil(w * k), std::ceil(h * k)), &brt))) return false;
    brt->BeginDraw();
    brt->Clear(D2D1::ColorF(0, 0, 0, 0));
    brt->SetTransform(D2D1::Matrix3x2F::Translation(-r.left, -r.top) * D2D1::Matrix3x2F::Scale(k, k));
    draw(brt.Get());
    Microsoft::WRL::ComPtr<ID2D1Bitmap> picture;
    Microsoft::WRL::ComPtr<ID2D1Effect> effect;
    if (FAILED(brt->EndDraw()) || FAILED(brt->GetBitmap(&picture)) || FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &effect))) return false;
    effect->SetInput(0, picture.Get());
    effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma * k);
    effect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
    D2D1_MATRIX_3X2_F was;
    dc->GetTransform(&was);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(1 / k, 1 / k) * D2D1::Matrix3x2F::Translation(r.left, r.top) * was);
    dc->DrawImage(effect.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
    dc->SetTransform(was);
    return true;
}

void paintBoxShadows(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const DItem& it, bool inset) {
    Microsoft::WRL::ComPtr<ID2D1Factory> f;
    rt->GetFactory(&f);
    CornerRadii rad = itemRadii(it);
    D2D1_RECT_F box = D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h);
    auto rect = [&](D2D1_RECT_F r) { return rounded_rect_geometry(f.Get(), r, CornerRadii{}); };
    if (!inset) {
        // an outer shadow shows only outside the border box (7.1.1): masked off where the box's own fill does not hide it
        float reach = 0;
        for (auto& s : *it.shadows)
            if (!s.inset) reach = std::max(reach, std::fabs(s.dx) + std::fabs(s.dy) + std::max(0.f, s.spread) + 2 * s.blur + 2);
        Microsoft::WRL::ComPtr<ID2D1Geometry> mask;
        if (it.c.a < 0.999f) {
            auto outer = rect(grow(box, reach));
            auto inner = rounded_rect_geometry(f.Get(), box, rad);
            if (outer && inner) mask = without(f.Get(), outer.Get(), inner.Get());
        }
        if (mask) rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get()), nullptr);
        for (size_t k = it.shadows->size(); k-- > 0;) {  // the first shadow is on top
            const Shadow& s = (*it.shadows)[k];
            if (s.inset || s.c.a <= 0) continue;
            D2D1_RECT_F shape = grow(D2D1::RectF(box.left + s.dx, box.top + s.dy, box.right + s.dx, box.bottom + s.dy), s.spread);
            if (shape.right <= shape.left || shape.bottom <= shape.top) continue;
            CornerRadii spread;
            for (int c = 0; c < 4; ++c) spread.x[c] = spreadRadius(rad.x[c], s.spread), spread.y[c] = spreadRadius(rad.y[c], s.spread);
            br->SetColor(cf(s.c));
            auto fill = [&](ID2D1RenderTarget* t) { fill_rounded(t, br, shape, spread); };
            if (s.blur <= 0 || !paintBlurred(rt, shape, s.blur, fill)) fill(rt);
        }
        if (mask) rt->PopLayer();
        return;
    }
    // inset shadows (7.1.2): inside the padding box, the colour everywhere but a hole the shadow's shape makes
    D2D1_RECT_F pad = D2D1::RectF(box.left + it.bw[3], box.top + it.bw[0], box.right - it.bw[1], box.bottom - it.bw[2]);
    if (pad.right <= pad.left || pad.bottom <= pad.top) return;
    CornerRadii padRad = moved_radii(rad, it.bw[0], it.bw[1], it.bw[2], it.bw[3]);
    auto clip = rounded_rect_geometry(f.Get(), pad, padRad);
    if (!clip) return;
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
    for (size_t k = it.shadows->size(); k-- > 0;) {
        const Shadow& s = (*it.shadows)[k];
        if (!s.inset || s.c.a <= 0) continue;
        D2D1_RECT_F hole = grow(D2D1::RectF(pad.left + s.dx, pad.top + s.dy, pad.right + s.dx, pad.bottom + s.dy), -s.spread);
        float reach = std::fabs(s.dx) + std::fabs(s.dy) + std::fabs(s.spread) + 2 * s.blur + 2;
        auto outer = rect(grow(pad, reach));
        CornerRadii spread;  // (the hole's corners: the padding box's, shrunk by the spread)
        for (int c = 0; c < 4; ++c) spread.x[c] = spreadRadius(padRad.x[c], -s.spread), spread.y[c] = spreadRadius(padRad.y[c], -s.spread);
        br->SetColor(cf(s.c));
        auto fill = [&](ID2D1RenderTarget* t) {  // (the area round the padding box that the blur reads, but the hole)
            if (hole.right <= hole.left || hole.bottom <= hole.top) {
                t->FillRectangle(grow(pad, reach), br);
                return;
            }
            auto holeGeo = rounded_rect_geometry(f.Get(), hole, spread);
            auto area = outer && holeGeo ? without(f.Get(), outer.Get(), holeGeo.Get()) : nullptr;
            if (area) t->FillGeometry(area.Get(), br);
        };
        if (s.blur <= 0 || !paintBlurred(rt, pad, s.blur, fill)) fill(rt);
    }
    rt->PopLayer();
}

void paintTextShadows(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const DItem& it, float ox, float oy) {
    DWRITE_OVERHANG_METRICS over{};  // (where the glyphs reach, round the layout's box)
    it.tl->GetOverhangMetrics(&over);
    for (size_t k = it.shadows->size(); k-- > 0;) {
        const Shadow& s = (*it.shadows)[k];
        if (s.c.a <= 0) continue;
        br->SetColor(cf(s.c));
        D2D1_POINT_2F at = D2D1::Point2F(ox + s.dx, oy + s.dy);
        auto draw = [&](ID2D1RenderTarget* t) { t->DrawTextLayout(at, it.tl.Get(), br, D2D1_DRAW_TEXT_OPTIONS_NONE); };
        D2D1_RECT_F ink = D2D1::RectF(at.x - over.left - 1, at.y - over.top - 1, at.x + it.tl->GetMaxWidth() + over.right + 1,
                                      at.y + it.tl->GetMaxHeight() + over.bottom + 1);
        if (s.blur <= 0 || !paintBlurred(rt, ink, s.blur, draw)) draw(rt);
    }
}

static bool paint_range(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, size_t from,
                        size_t to, float y0, float y1, uint64_t gen, WidgetPainter* wp);

// ---------------------------------------------------------------- SVG filters (Filter Effects 1, 9-15)
namespace {

// The numbers of an attribute (separated by white space or commas)
std::vector<float> filterNumbers(const std::string& v) {
    std::vector<float> out;
    const char* s = v.c_str();
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == '\t' || *s == '\n' || *s == '\r') ++s;
        if (!*s) break;
        char* end = nullptr;
        float f = std::strtof(s, &end);
        if (end == s) break;
        out.push_back(f);
        s = end;
    }
    return out;
}
// A length of a filter: a percentage of `of`, or a number, which in a bounding box's units is a fraction of it
float filterLength(const std::string& v, bool boxUnits, float of, float def) {
    std::string t(trim(v));
    if (t.empty()) return def;
    char* end = nullptr;
    float f = std::strtof(t.c_str(), &end);
    if (end == t.c_str()) return def;
    if (*end == '%') return f / 100 * of;
    return boxUnits ? f * of : f;
}
// sRGB and linear-light RGB (CSS Color 4, 10): the transfer function each way
float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float toSrgb(float c) { return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }

// Where an SVG filter's user space is on the page (Filter Effects 1, 9): its origin and the size of a user unit, and the
// box its objectBoundingBox units measure. An element's CSS box: its border box, whose corner is the origin.
struct FilterSpace {
    D2D1_RECT_F bbox;
    float ox, oy, unit = 1;
};
// A filter's region or a primitive's subregion on the page: x y width height in the box's units or in user units
// (a percentage of the box either way), any not given (or not a length) as in `def`
D2D1_RECT_F filterRect(const std::string& x, const std::string& y, const std::string& w, const std::string& h, bool boxUnits,
                       const FilterSpace& sp, const D2D1_RECT_F& def) {
    float unit = boxUnits ? 1 : sp.unit;
    auto at = [&](const std::string& v, bool across, float defAt) {
        float base = boxUnits ? (across ? sp.bbox.left : sp.bbox.top) : (across ? sp.ox : sp.oy);
        float of = across ? sp.bbox.right - sp.bbox.left : sp.bbox.bottom - sp.bbox.top;
        return base + filterLength(v, boxUnits, of / unit, (defAt - base) / unit) * unit;
    };
    auto size = [&](const std::string& v, bool across, float defSize) {
        float of = across ? sp.bbox.right - sp.bbox.left : sp.bbox.bottom - sp.bbox.top;
        return std::max(0.f, filterLength(v, boxUnits, of / unit, defSize / unit) * unit);
    };
    float l = at(x, true, def.left), t = at(y, false, def.top);
    return D2D1::RectF(l, t, l + size(w, true, def.right - def.left), t + size(h, false, def.bottom - def.top));
}

struct FilterResult {
    ImagePtr img;
    D2D1_RECT_F sub;  // its subregion, in the picture's pixels
};

// A transfer function on each channel that has a table (null: as it is): Direct2D's table transfer, which works on
// straight colour and goes linearly between the table's values
void thenTables(ID2D1DeviceContext* dc, const std::vector<float>* tables[4], ImagePtr& picture) {
    Microsoft::WRL::ComPtr<ID2D1Effect> fx;
    if (FAILED(dc->CreateEffect(CLSID_D2D1TableTransfer, &fx))) return;
    const D2D1_TABLETRANSFER_PROP table[4] = {D2D1_TABLETRANSFER_PROP_RED_TABLE, D2D1_TABLETRANSFER_PROP_GREEN_TABLE,
                                              D2D1_TABLETRANSFER_PROP_BLUE_TABLE, D2D1_TABLETRANSFER_PROP_ALPHA_TABLE};
    const D2D1_TABLETRANSFER_PROP off[4] = {D2D1_TABLETRANSFER_PROP_RED_DISABLE, D2D1_TABLETRANSFER_PROP_GREEN_DISABLE,
                                            D2D1_TABLETRANSFER_PROP_BLUE_DISABLE, D2D1_TABLETRANSFER_PROP_ALPHA_DISABLE};
    for (int ch = 0; ch < 4; ++ch) {
        if (tables[ch]) fx->SetValue(table[ch], (const BYTE*)tables[ch]->data(), (UINT32)(tables[ch]->size() * sizeof(float)));
        fx->SetValue(off[ch], (BOOL)(tables[ch] == nullptr));
    }
    fx->SetValue(D2D1_TABLETRANSFER_PROP_CLAMP_OUTPUT, TRUE);
    then(fx.Get(), picture);
}
// sRGB to linear light or back, on the colour channels
void thenColourSpace(ID2D1DeviceContext* dc, bool toLinearLight, ImagePtr& picture) {
    static std::vector<float> lin, srgb;
    if (lin.empty())
        for (int i = 0; i < 1024; ++i) {
            lin.push_back(toLinear(i / 1023.f));
            srgb.push_back(toSrgb(i / 1023.f));
        }
    const std::vector<float>* t = toLinearLight ? &lin : &srgb;
    const std::vector<float>* tables[4] = {t, t, t, nullptr};
    thenTables(dc, tables, picture);
}
// feComponentTransfer's function for a channel (15.11), as a table of 1024 values; null for identity
std::shared_ptr<std::vector<float>> transferTable(const SvgFilterPrimitive& fn) {
    std::string type = fn.attr("type", "identity");
    std::vector<float> v = filterNumbers(fn.attr("tableValues"));
    if (type == "identity" || ((type == "table" || type == "discrete") && v.empty())) return nullptr;
    auto t = std::make_shared<std::vector<float>>(1024);
    for (int i = 0; i < 1024; ++i) {
        float c = i / 1023.f, r = c;
        if (type == "table") {
            size_t n = v.size() - 1;
            size_t k = std::min(n ? (size_t)(c * n) : 0, n ? n - 1 : 0);
            r = n ? v[k] + (c * n - k) * (v[k + 1] - v[k]) : v[0];
        } else if (type == "discrete") {
            size_t n = v.size(), k = std::min((size_t)(c * n), n - 1);
            r = v[k];
        } else if (type == "linear") {
            r = std::strtof(fn.attr("slope", "1").c_str(), nullptr) * c + std::strtof(fn.attr("intercept", "0").c_str(), nullptr);
        } else if (type == "gamma") {
            r = std::strtof(fn.attr("amplitude", "1").c_str(), nullptr) * std::pow(c, std::strtof(fn.attr("exponent", "1").c_str(), nullptr)) +
                std::strtof(fn.attr("offset", "0").c_str(), nullptr);
        }
        (*t)[i] = std::clamp(r, 0.f, 1.f);
    }
    return t;
}
// A colour from flood-color and flood-opacity (or lighting-color, whose initial value is white), in the filter's
// colour space
D2D1_VECTOR_4F floodColour(const SvgFilterPrimitive& p, bool linear, const char* prop = "flood-color") {
    const Color initial = std::string_view(prop) == "lighting-color" ? Color{1, 1, 1, 1} : Color{0, 0, 0, 1};
    Color col = initial;
    std::string v = p.attr(prop);
    if (!v.empty() && !parse_color(v, col)) col = initial;
    float opacity = 1;
    std::string o(trim(p.attr("flood-opacity")));
    if (!o.empty()) opacity = std::clamp(o.back() == '%' ? std::strtof(o.c_str(), nullptr) / 100 : std::strtof(o.c_str(), nullptr), 0.f, 1.f);
    if (linear) col.r = toLinear(col.r), col.g = toLinear(col.g), col.b = toLinear(col.b);
    return D2D1::Vector4F(col.r, col.g, col.b, col.a * opacity);
}

}  // namespace

// An SVG filter on a picture whose pixel (0, 0) is at (px, py) of the page, for an element whose filter space is sp:
// each primitive a Direct2D effect on its inputs
// (SourceGraphic, SourceAlpha, an earlier result by name, else the one before), cut to its subregion, all in the
// filter's colour space; the last one's result cut to the filter region. For feImage, `picture` gives the page's
// pictures and `drawing` draws an element (one of the layout's svgs) with a matrix from its user space to the picture.
static ImagePtr svg_filter(ID2D1DeviceContext* dc, ImagePtr source, float px, float py, const FilterSpace& sp, const SvgFilter& f,
                           const std::function<ID2D1Bitmap*(int)>& picture, const std::function<ImagePtr(int, const D2D1_MATRIX_3X2_F&)>& drawing) {
    const D2D1_RECT_F& bbox = sp.bbox;
    float bw = bbox.right - bbox.left, bh = bbox.bottom - bbox.top;
    auto region = [&](const std::string& x, const std::string& y, const std::string& w, const std::string& h, bool boxUnits, const D2D1_RECT_F& def) {
        D2D1_RECT_F r = filterRect(x, y, w, h, boxUnits, sp, def);  // (in the picture's pixels)
        return D2D1::RectF(r.left - px, r.top - py, r.right - px, r.bottom - py);
    };
    D2D1_RECT_F whole = region(f.x, f.y, f.w, f.h, !f.regionUser, bbox);
    D2D1_RECT_F wholeDoc = D2D1::RectF(whole.left + px, whole.top + py, whole.right + px, whole.bottom + py);
    // (a primitive's numbers in its units, and the origin they are from)
    float ux = f.primitivesBox ? bw : sp.unit, uy = f.primitivesBox ? bh : sp.unit;
    float originX = f.primitivesBox ? bbox.left : sp.ox, originY = f.primitivesBox ? bbox.top : sp.oy;
    auto crop = [&](ImagePtr img, const D2D1_RECT_F& r) {
        Microsoft::WRL::ComPtr<ID2D1Effect> fx;
        if (FAILED(dc->CreateEffect(CLSID_D2D1Crop, &fx))) return img;
        fx->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(r.left, r.top, r.right, r.bottom));
        then(fx.Get(), img);
        return img;
    };
    struct NoEffect {};  // (Direct2D could not make an effect: the picture goes unfiltered)
    auto effect = [&](REFCLSID id) {
        Microsoft::WRL::ComPtr<ID2D1Effect> fx;
        if (FAILED(dc->CreateEffect(id, &fx)) || !fx) throw NoEffect{};
        return fx;
    };
    auto output = [](ID2D1Effect* fx) {
        ImagePtr img;
        fx->GetOutput(&img);
        return img;
    };
    try {
        FilterResult graphic{source, whole};
        if (f.linear) thenColourSpace(dc, true, graphic.img);
        FilterResult alpha{graphic.img, whole};
        if (auto m = effect(CLSID_D2D1ColorMatrix)) {  // (SourceAlpha: its alpha alone, black)
            D2D1_MATRIX_5X4_F cm{};
            cm._44 = 1;
            m->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, cm);
            m->SetInput(0, graphic.img.Get());
            alpha.img = output(m.Get());
        }
        std::unordered_map<std::string, FilterResult> named;
        FilterResult last = graphic;
        auto input = [&](const std::string& name) -> FilterResult {
            if (name == "SourceGraphic") return graphic;
            if (name == "SourceAlpha") return alpha;
            if (auto it = named.find(name); it != named.end()) return it->second;
            return last;
        };
        for (const SvgFilterPrimitive& p : f.prims) {
            FilterResult in = input(p.attr("in")), in2 = input(p.attr("in2"));
            const D2D1_RECT_F given = region(p.attr("x"), p.attr("y"), p.attr("width"), p.attr("height"), f.primitivesBox, wholeDoc);
            D2D1_RECT_F sub = given;  // (cut to the filter region)
            sub.left = std::max(sub.left, whole.left), sub.top = std::max(sub.top, whole.top);
            sub.right = std::min(sub.right, whole.right), sub.bottom = std::min(sub.bottom, whole.bottom);
            ImagePtr out = in.img;
            const std::string& t = p.type;
            std::vector<float> n;
            if (t == "feGaussianBlur") {
                n = filterNumbers(p.attr("stdDeviation", "0"));
                float sx = n.empty() ? 0 : n[0] * ux, sy = n.size() > 1 ? n[1] * uy : n.empty() ? 0 : n[0] * uy;
                if (sx < 0 || sy < 0) out = nullptr;  // (an error: the primitive gives nothing)
                else if (sx == sy && sx > 0) {
                    auto fx = effect(CLSID_D2D1GaussianBlur);
                    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sx);
                    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
                    then(fx.Get(), out);
                } else {
                    for (int axis = 0; axis < 2; ++axis)
                        if (float s = axis ? sy : sx; s > 0) {
                            auto fx = effect(CLSID_D2D1DirectionalBlur);
                            fx->SetValue(D2D1_DIRECTIONALBLUR_PROP_STANDARD_DEVIATION, s);
                            fx->SetValue(D2D1_DIRECTIONALBLUR_PROP_ANGLE, axis ? 90.f : 0.f);
                            fx->SetValue(D2D1_DIRECTIONALBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
                            then(fx.Get(), out);
                        }
                }
            } else if (t == "feOffset") {
                auto fx = effect(CLSID_D2D12DAffineTransform);
                float dx = std::strtof(p.attr("dx", "0").c_str(), nullptr) * ux, dy = std::strtof(p.attr("dy", "0").c_str(), nullptr) * uy;
                fx->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F::Translation(dx, dy));
                then(fx.Get(), out);
            } else if (t == "feFlood") {
                auto fx = effect(CLSID_D2D1Flood);
                D2D1_VECTOR_4F c = floodColour(p, f.linear);  // (Direct2D's flood takes it premultiplied)
                fx->SetValue(D2D1_FLOOD_PROP_COLOR, D2D1::Vector4F(c.x * c.w, c.y * c.w, c.z * c.w, c.w));
                out = output(fx.Get());
            } else if (t == "feColorMatrix") {
                std::string type = p.attr("type", "matrix");
                n = filterNumbers(p.attr("values"));
                std::array<float, 20> m{1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
                if (type == "matrix" && n.size() == 20) {
                    std::copy(n.begin(), n.end(), m.begin());
                } else if (type == "saturate") {
                    float s = n.empty() ? 1 : n[0];
                    m = {0.213f + 0.787f * s, 0.715f - 0.715f * s, 0.072f - 0.072f * s, 0, 0, 0.213f - 0.213f * s, 0.715f + 0.285f * s, 0.072f - 0.072f * s, 0, 0,
                         0.213f - 0.213f * s, 0.715f - 0.715f * s, 0.072f + 0.928f * s, 0, 0, 0, 0, 0, 1, 0};
                } else if (type == "hueRotate") {
                    float a = (n.empty() ? 0 : n[0]) * 3.14159265f / 180, cs = std::cos(a), sn = std::sin(a);
                    m = {0.213f + cs * 0.787f - sn * 0.213f, 0.715f - cs * 0.715f - sn * 0.715f, 0.072f - cs * 0.072f + sn * 0.928f, 0, 0,
                         0.213f - cs * 0.213f + sn * 0.143f, 0.715f + cs * 0.285f + sn * 0.140f, 0.072f - cs * 0.072f - sn * 0.283f, 0, 0,
                         0.213f - cs * 0.213f - sn * 0.787f, 0.715f - cs * 0.715f + sn * 0.715f, 0.072f + cs * 0.928f + sn * 0.072f, 0, 0,
                         0, 0, 0, 1, 0};
                } else if (type == "luminanceToAlpha") {
                    m = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.2125f, 0.7154f, 0.0721f, 0, 0};
                }
                then_colour(dc, m, out);
            } else if (t == "feComposite" || t == "feBlend") {
                std::string op = p.attr(t == "feComposite" ? "operator" : "mode", t == "feComposite" ? "over" : "normal");
                Microsoft::WRL::ComPtr<ID2D1Effect> fx;
                if (op == "arithmetic") {
                    fx = effect(CLSID_D2D1ArithmeticComposite);
                    auto k = [&](const char* name) { return std::strtof(p.attr(name, "0").c_str(), nullptr); };
                    fx->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(k("k1"), k("k2"), k("k3"), k("k4")));
                    fx->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, TRUE);
                    fx->SetInput(0, in.img.Get());  // (k2 goes with `in`, k3 with `in2`)
                    fx->SetInput(1, in2.img.Get());
                } else {
                    static const std::pair<const char*, D2D1_COMPOSITE_MODE> composites[] = {
                        {"over", D2D1_COMPOSITE_MODE_SOURCE_OVER}, {"in", D2D1_COMPOSITE_MODE_SOURCE_IN}, {"out", D2D1_COMPOSITE_MODE_SOURCE_OUT},
                        {"atop", D2D1_COMPOSITE_MODE_SOURCE_ATOP}, {"xor", D2D1_COMPOSITE_MODE_XOR}, {"lighter", D2D1_COMPOSITE_MODE_PLUS}, {"normal", D2D1_COMPOSITE_MODE_SOURCE_OVER}};
                    static const std::pair<const char*, D2D1_BLEND_MODE> blends[] = {
                        {"multiply", D2D1_BLEND_MODE_MULTIPLY}, {"screen", D2D1_BLEND_MODE_SCREEN}, {"darken", D2D1_BLEND_MODE_DARKEN},
                        {"lighten", D2D1_BLEND_MODE_LIGHTEN}, {"overlay", D2D1_BLEND_MODE_OVERLAY}, {"color-dodge", D2D1_BLEND_MODE_COLOR_DODGE},
                        {"color-burn", D2D1_BLEND_MODE_COLOR_BURN}, {"hard-light", D2D1_BLEND_MODE_HARD_LIGHT}, {"soft-light", D2D1_BLEND_MODE_SOFT_LIGHT},
                        {"difference", D2D1_BLEND_MODE_DIFFERENCE}, {"exclusion", D2D1_BLEND_MODE_EXCLUSION}, {"hue", D2D1_BLEND_MODE_HUE},
                        {"saturation", D2D1_BLEND_MODE_SATURATION}, {"color", D2D1_BLEND_MODE_COLOR}, {"luminosity", D2D1_BLEND_MODE_LUMINOSITY}};
                    for (auto& [name, mode] : blends)
                        if (op == name) {
                            fx = effect(CLSID_D2D1Blend);
                            fx->SetValue(D2D1_BLEND_PROP_MODE, mode);
                        }
                    if (!fx) {
                        fx = effect(CLSID_D2D1Composite);
                        for (auto& [name, mode] : composites)
                            if (op == name) fx->SetValue(D2D1_COMPOSITE_PROP_MODE, mode);
                    }
                    fx->SetInput(0, in2.img.Get());  // (the destination, under: in2; the source: in)
                    fx->SetInput(1, in.img.Get());
                }
                out = output(fx.Get());
            } else if (t == "feMerge") {
                auto fx = effect(CLSID_D2D1Composite);
                fx->SetInputCount((UINT32)p.kids.size());
                for (size_t k = 0; k < p.kids.size(); ++k) fx->SetInput((UINT32)k, input(p.kids[k].attr("in")).img.Get());
                out = p.kids.empty() ? nullptr : output(fx.Get());
            } else if (t == "feDropShadow") {
                n = filterNumbers(p.attr("stdDeviation", "2"));
                auto shadow = effect(CLSID_D2D1Shadow), move = effect(CLSID_D2D12DAffineTransform), over = effect(CLSID_D2D1Composite);
                shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, n.empty() ? 0.f : n[0] * ux);
                shadow->SetValue(D2D1_SHADOW_PROP_COLOR, floodColour(p, f.linear));
                ImagePtr under = in.img;
                then(shadow.Get(), under);
                move->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX,
                               D2D1::Matrix3x2F::Translation(std::strtof(p.attr("dx", "2").c_str(), nullptr) * ux, std::strtof(p.attr("dy", "2").c_str(), nullptr) * uy));
                then(move.Get(), under);
                over->SetInput(0, under.Get());
                over->SetInput(1, in.img.Get());
                out = output(over.Get());
            } else if (t == "feMorphology") {
                n = filterNumbers(p.attr("radius", "0"));
                float rx = n.empty() ? 0 : n[0] * ux, ry = n.size() > 1 ? n[1] * uy : rx * uy / ux;
                if (rx > 0 && ry > 0) {  // (zero or less: the input as it is)
                    auto fx = effect(CLSID_D2D1Morphology);
                    fx->SetValue(D2D1_MORPHOLOGY_PROP_MODE, p.attr("operator", "erode") == "dilate" ? D2D1_MORPHOLOGY_MODE_DILATE : D2D1_MORPHOLOGY_MODE_ERODE);
                    fx->SetValue(D2D1_MORPHOLOGY_PROP_WIDTH, (UINT32)std::clamp(2 * (int)std::lround(rx) + 1, 1, 100));
                    fx->SetValue(D2D1_MORPHOLOGY_PROP_HEIGHT, (UINT32)std::clamp(2 * (int)std::lround(ry) + 1, 1, 100));
                    then(fx.Get(), out);
                }
            } else if (t == "feComponentTransfer") {
                std::shared_ptr<std::vector<float>> fns[4];
                static const char* const names[4] = {"feFuncR", "feFuncG", "feFuncB", "feFuncA"};
                for (auto& k : p.kids)
                    for (int ch = 0; ch < 4; ++ch)
                        if (k.type == names[ch]) fns[ch] = transferTable(k);
                const std::vector<float>* tables[4] = {fns[0].get(), fns[1].get(), fns[2].get(), fns[3].get()};
                if (tables[0] || tables[1] || tables[2] || tables[3]) thenTables(dc, tables, out);
            } else if (t == "feTurbulence") {
                n = filterNumbers(p.attr("baseFrequency", "0"));
                auto fx = effect(CLSID_D2D1Turbulence), move = effect(CLSID_D2D12DAffineTransform);
                float fxq = n.empty() ? 0 : n[0] / ux, fyq = n.size() > 1 ? n[1] / uy : fxq * ux / uy;
                fx->SetValue(D2D1_TURBULENCE_PROP_OFFSET, D2D1::Vector2F(sub.left + px - originX, sub.top + py - originY));
                fx->SetValue(D2D1_TURBULENCE_PROP_SIZE, D2D1::Vector2F(sub.right - sub.left, sub.bottom - sub.top));
                fx->SetValue(D2D1_TURBULENCE_PROP_BASE_FREQUENCY, D2D1::Vector2F(std::max(0.f, fxq), std::max(0.f, fyq)));
                fx->SetValue(D2D1_TURBULENCE_PROP_NUM_OCTAVES, (UINT32)std::clamp(std::atoi(p.attr("numOctaves", "1").c_str()), 1, 64));
                fx->SetValue(D2D1_TURBULENCE_PROP_SEED, (UINT32)std::lround(std::strtof(p.attr("seed", "0").c_str(), nullptr)));
                fx->SetValue(D2D1_TURBULENCE_PROP_NOISE, p.attr("type", "turbulence") == "fractalNoise" ? D2D1_TURBULENCE_NOISE_FRACTAL_SUM : D2D1_TURBULENCE_NOISE_TURBULENCE);
                fx->SetValue(D2D1_TURBULENCE_PROP_STITCHABLE, (BOOL)(p.attr("stitchTiles") == "stitch"));
                out = output(fx.Get());
                move->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F::Translation(sub.left, sub.top));
                then(move.Get(), out);
            } else if (t == "feTile") {
                auto fx = effect(CLSID_D2D1Tile);
                fx->SetValue(D2D1_TILE_PROP_RECT, D2D1::Vector4F(in.sub.left, in.sub.top, in.sub.right, in.sub.bottom));
                then(fx.Get(), out);
            } else if (t == "feDisplacementMap") {
                auto fx = effect(CLSID_D2D1DisplacementMap);
                auto channel = [&](const char* name) {
                    std::string c = p.attr(name, "A");
                    return c == "R" ? D2D1_CHANNEL_SELECTOR_R : c == "G" ? D2D1_CHANNEL_SELECTOR_G : c == "B" ? D2D1_CHANNEL_SELECTOR_B : D2D1_CHANNEL_SELECTOR_A;
                };
                fx->SetValue(D2D1_DISPLACEMENTMAP_PROP_SCALE, std::strtof(p.attr("scale", "0").c_str(), nullptr) * ux);
                fx->SetValue(D2D1_DISPLACEMENTMAP_PROP_X_CHANNEL_SELECT, channel("xChannelSelector"));
                fx->SetValue(D2D1_DISPLACEMENTMAP_PROP_Y_CHANNEL_SELECT, channel("yChannelSelector"));
                fx->SetInput(0, in.img.Get());
                fx->SetInput(1, in2.img.Get());
                out = output(fx.Get());
            } else if (t == "feConvolveMatrix") {
                n = filterNumbers(p.attr("order", "3"));
                int ox = n.empty() ? 3 : (int)n[0], oy = n.size() > 1 ? (int)n[1] : ox;
                std::vector<float> kernel = filterNumbers(p.attr("kernelMatrix"));
                if (ox >= 1 && oy >= 1 && (int)kernel.size() == ox * oy) {
                    float sum = 0;
                    for (float k : kernel) sum += k;
                    std::string div = p.attr("divisor");
                    float divisor = div.empty() ? (sum == 0 ? 1 : sum) : std::strtof(div.c_str(), nullptr);
                    auto fx = effect(CLSID_D2D1ConvolveMatrix);
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_KERNEL_SIZE_X, (UINT32)ox);
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_KERNEL_SIZE_Y, (UINT32)oy);
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_KERNEL_MATRIX, (const BYTE*)kernel.data(), (UINT32)(kernel.size() * sizeof(float)));
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_DIVISOR, divisor == 0 ? 1.f : divisor);
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_BIAS, std::strtof(p.attr("bias", "0").c_str(), nullptr));
                    int tx = p.attr("targetX").empty() ? ox / 2 : std::atoi(p.attr("targetX").c_str());
                    int ty = p.attr("targetY").empty() ? oy / 2 : std::atoi(p.attr("targetY").c_str());
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_KERNEL_OFFSET, D2D1::Vector2F((float)(ox / 2 - tx), (float)(oy / 2 - ty)));
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_PRESERVE_ALPHA, (BOOL)(p.attr("preserveAlpha") == "true"));
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
                    fx->SetValue(D2D1_CONVOLVEMATRIX_PROP_CLAMP_OUTPUT, TRUE);
                    then(fx.Get(), out);
                }
            } else if (t == "feImage" && p.svg >= 0) {
                // (9.15) an element of the document, drawn as a use element would draw it, in the filter's user space
                // moved to the subregion's corner (as other browsers place it)
                D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(ux, uy) * D2D1::Matrix3x2F::Translation(given.left, given.top);
                out = drawing(p.svg, m);
                if (out && f.linear) thenColourSpace(dc, true, out);
            } else if (t == "feImage") {
                // (9.15) its picture drawn as an image element's into the subregion, as its preserveAspectRatio says;
                // none, or one that did not load: transparent black
                ID2D1Bitmap* bmp = p.img >= 0 ? picture(p.img) : nullptr;
                D2D1_SIZE_F size = bmp ? bmp->GetSize() : D2D1::SizeF();
                float boxW = given.right - given.left, boxH = given.bottom - given.top;
                out = nullptr;
                if (size.width > 0 && size.height > 0 && boxW > 0 && boxH > 0) {
                    std::string ratio = lower(p.attr("preserveAspectRatio", "xMidYMid meet"));
                    float sx = boxW / size.width, sy = boxH / size.height;
                    if (ratio.find("none") == std::string::npos) sx = sy = ratio.find("slice") != std::string::npos ? std::max(sx, sy) : std::min(sx, sy);
                    float free[2] = {boxW - size.width * sx, boxH - size.height * sy}, at[2];
                    for (int axis = 0; axis < 2; ++axis) {
                        const char* lo = axis ? "ymin" : "xmin";
                        const char* hi = axis ? "ymax" : "xmax";
                        at[axis] = ratio.find(lo) != std::string::npos ? 0 : ratio.find(hi) != std::string::npos ? free[axis] : free[axis] / 2;
                    }
                    auto fx = effect(CLSID_D2D12DAffineTransform);
                    fx->SetInput(0, bmp);
                    fx->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F(sx, 0, 0, sy, given.left + at[0], given.top + at[1]));
                    fx->SetValue(D2D1_2DAFFINETRANSFORM_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);  // (its edges sharp, as drawn)
                    out = output(fx.Get());
                    if (f.linear) thenColourSpace(dc, true, out);
                }
            } else if (t == "feDiffuseLighting" || t == "feSpecularLighting") {
                // (9.10, 9.19) the input's alpha as a surface lit by its first light source (none: transparent black),
                // by Direct2D's lighting effects, with the light's place in the picture's pixels: in a bounding box's
                // units, x and y fractions of its width and height and z, a length along neither, of its diagonal over
                // the square root of 2 (as SVG measures such lengths, and as other browsers do)
                const SvgFilterPrimitive* light = nullptr;
                for (auto& k : p.kids)
                    if (!light && (k.type == "feDistantLight" || k.type == "fePointLight" || k.type == "feSpotLight")) light = &k;
                out = nullptr;
                if (light) {
                    bool diffuse = t == "feDiffuseLighting";
                    auto num = [](const SvgFilterPrimitive& e, const char* name, float def) {
                        std::string v = e.attr(name);
                        return v.empty() ? def : std::strtof(v.c_str(), nullptr);
                    };
                    float uz = f.primitivesBox ? std::sqrt((bw * bw + bh * bh) / 2) : sp.unit;
                    auto place = [&](float x, float y, float z) {
                        return D2D1::Vector3F(originX + x * ux - px, originY + y * uy - py, z * uz);
                    };
                    auto angle = [](float degrees) {  // (Direct2D takes 0 to 360)
                        float a = std::fmod(degrees, 360.f);
                        return a < 0 ? a + 360 : a;
                    };
                    // the properties the six effects share, by light (distant, point, spot) and by kind
                    struct Shared { UINT32 constant, exponent, scale, colour, kernel; };
                    static const Shared diffuseProps[3] = {
                        {D2D1_DISTANTDIFFUSE_PROP_DIFFUSE_CONSTANT, 0, D2D1_DISTANTDIFFUSE_PROP_SURFACE_SCALE, D2D1_DISTANTDIFFUSE_PROP_COLOR, D2D1_DISTANTDIFFUSE_PROP_KERNEL_UNIT_LENGTH},
                        {D2D1_POINTDIFFUSE_PROP_DIFFUSE_CONSTANT, 0, D2D1_POINTDIFFUSE_PROP_SURFACE_SCALE, D2D1_POINTDIFFUSE_PROP_COLOR, D2D1_POINTDIFFUSE_PROP_KERNEL_UNIT_LENGTH},
                        {D2D1_SPOTDIFFUSE_PROP_DIFFUSE_CONSTANT, 0, D2D1_SPOTDIFFUSE_PROP_SURFACE_SCALE, D2D1_SPOTDIFFUSE_PROP_COLOR, D2D1_SPOTDIFFUSE_PROP_KERNEL_UNIT_LENGTH}};
                    static const Shared specularProps[3] = {
                        {D2D1_DISTANTSPECULAR_PROP_SPECULAR_CONSTANT, D2D1_DISTANTSPECULAR_PROP_SPECULAR_EXPONENT, D2D1_DISTANTSPECULAR_PROP_SURFACE_SCALE,
                         D2D1_DISTANTSPECULAR_PROP_COLOR, D2D1_DISTANTSPECULAR_PROP_KERNEL_UNIT_LENGTH},
                        {D2D1_POINTSPECULAR_PROP_SPECULAR_CONSTANT, D2D1_POINTSPECULAR_PROP_SPECULAR_EXPONENT, D2D1_POINTSPECULAR_PROP_SURFACE_SCALE,
                         D2D1_POINTSPECULAR_PROP_COLOR, D2D1_POINTSPECULAR_PROP_KERNEL_UNIT_LENGTH},
                        {D2D1_SPOTSPECULAR_PROP_SPECULAR_CONSTANT, D2D1_SPOTSPECULAR_PROP_SPECULAR_EXPONENT, D2D1_SPOTSPECULAR_PROP_SURFACE_SCALE,
                         D2D1_SPOTSPECULAR_PROP_COLOR, D2D1_SPOTSPECULAR_PROP_KERNEL_UNIT_LENGTH}};
                    int kind = light->type == "feDistantLight" ? 0 : light->type == "fePointLight" ? 1 : 2;
                    const Shared& shared = (diffuse ? diffuseProps : specularProps)[kind];
                    Microsoft::WRL::ComPtr<ID2D1Effect> fx;
                    if (kind == 0) {
                        fx = effect(diffuse ? CLSID_D2D1DistantDiffuse : CLSID_D2D1DistantSpecular);
                        fx->SetValue(diffuse ? (UINT32)D2D1_DISTANTDIFFUSE_PROP_AZIMUTH : (UINT32)D2D1_DISTANTSPECULAR_PROP_AZIMUTH, angle(num(*light, "azimuth", 0)));
                        fx->SetValue(diffuse ? (UINT32)D2D1_DISTANTDIFFUSE_PROP_ELEVATION : (UINT32)D2D1_DISTANTSPECULAR_PROP_ELEVATION, angle(num(*light, "elevation", 0)));
                    } else {
                        bool spot = kind == 2;
                        fx = effect(spot ? (diffuse ? CLSID_D2D1SpotDiffuse : CLSID_D2D1SpotSpecular) : (diffuse ? CLSID_D2D1PointDiffuse : CLSID_D2D1PointSpecular));
                        static_assert(D2D1_POINTDIFFUSE_PROP_LIGHT_POSITION == 0 && D2D1_POINTSPECULAR_PROP_LIGHT_POSITION == 0 &&
                                      D2D1_SPOTDIFFUSE_PROP_LIGHT_POSITION == 0 && D2D1_SPOTSPECULAR_PROP_LIGHT_POSITION == 0);
                        fx->SetValue(0u, place(num(*light, "x", 0), num(*light, "y", 0), num(*light, "z", 0)));
                        if (spot) {
                            fx->SetValue(diffuse ? (UINT32)D2D1_SPOTDIFFUSE_PROP_POINTS_AT : (UINT32)D2D1_SPOTSPECULAR_PROP_POINTS_AT,
                                         place(num(*light, "pointsAtX", 0), num(*light, "pointsAtY", 0), num(*light, "pointsAtZ", 0)));
                            fx->SetValue(diffuse ? (UINT32)D2D1_SPOTDIFFUSE_PROP_FOCUS : (UINT32)D2D1_SPOTSPECULAR_PROP_FOCUS, std::clamp(num(*light, "specularExponent", 1), 0.f, 200.f));  // (Direct2D's range)
                            // (no limiting cone: light everywhere in front of it, which a cone of 90 degrees gives)
                            float cone = light->attr("limitingConeAngle").empty() ? 90 : std::min(std::fabs(num(*light, "limitingConeAngle", 90)), 90.f);
                            fx->SetValue(diffuse ? (UINT32)D2D1_SPOTDIFFUSE_PROP_LIMITING_CONE_ANGLE : (UINT32)D2D1_SPOTSPECULAR_PROP_LIMITING_CONE_ANGLE, cone);
                        }
                    }
                    fx->SetValue(shared.scale, num(p, "surfaceScale", 1));
                    if (diffuse) fx->SetValue(shared.constant, std::max(0.f, num(p, "diffuseConstant", 1)));
                    else {
                        fx->SetValue(shared.constant, std::max(0.f, num(p, "specularConstant", 1)));
                        fx->SetValue(shared.exponent, std::clamp(num(p, "specularExponent", 1), 1.f, 128.f));  // (SVG 1.1's range)
                    }
                    D2D1_VECTOR_4F c = floodColour(p, f.linear, "lighting-color");
                    fx->SetValue(shared.colour, D2D1::Vector3F(c.x, c.y, c.z));
                    n = filterNumbers(p.attr("kernelUnitLength"));  // (zero or less: as if not given)
                    if (!n.empty() && n[0] > 0 && (n.size() < 2 || n[1] > 0))
                        fx->SetValue(shared.kernel, D2D1::Vector2F(n[0] * ux, (n.size() > 1 ? n[1] : n[0]) * uy));
                    fx->SetInput(0, in.img.Get());
                    out = output(fx.Get());
                    if (!diffuse) {
                        // (the standard's result is premultiplied, its alpha the largest colour channel; Direct2D's
                        // multiplies the colour by that alpha once more, which unpremultiplying undoes)
                        auto un = effect(CLSID_D2D1UnPremultiply);
                        then(un.Get(), out);
                    }
                }
            }
            if (!out) {  // (nothing: transparent black)
                auto fx = effect(CLSID_D2D1Flood);
                fx->SetValue(D2D1_FLOOD_PROP_COLOR, D2D1::Vector4F(0, 0, 0, 0));
                out = output(fx.Get());
            }
            last = {crop(out, sub), sub};
            if (std::string r = p.attr("result"); !r.empty()) named[r] = last;
        }
        ImagePtr result = crop(last.img, whole);
        if (f.linear) thenColourSpace(dc, false, result);
        return result;
    } catch (NoEffect&) {
        return source;
    }
}

// What a filter with blur(), drop-shadow() or url() applies to (Filter Effects 1, 12), which `paint` paints (into a
// target, between two heights of the page) and which covers x0 y0 x1 y1 of the page: painted into a picture of that
// region, as far as the effects carry it, which then goes through the functions in order as Direct2D effects, and then
// through the colour filters around it. Only the band of the page being painted (top to bottom, unless it is the
// whole page) is painted, with what the effects carry into it. (backdropFrom: the item that is a backdrop root, if
// any.) Too large a picture, or no effects: painted without them.
static bool paint_through(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, uint64_t gen, float x0,
                          float y0, float x1, float y1, float top, float bottom, const FilterOps& ops, const FilterSpace& sp, size_t backdropFrom,
                          const std::function<bool(ID2D1RenderTarget*, float, float)>& paint) {
    const D2D1_RECT_F& bbox = sp.bbox;
    float reach = 0;  // how far the effects carry what is painted: three deviations of each blur, and the offsets
    for (const FilterOp& op : ops) {
        if (op.kind == FilterOp::Kind::Blur) reach += 3 * op.blur;
        else if (op.kind == FilterOp::Kind::Drop) reach += 3 * op.blur / 2 + std::max(std::fabs(op.dx), std::fabs(op.dy));
    }
    x0 = std::floor(x0 - reach), y0 = std::floor(std::max(y0 - reach, top - reach)), x1 = std::ceil(x1 + reach);
    y1 = std::ceil(std::min(y1 + reach, bottom + reach));
    for (const FilterOp& op : ops)  // (and an SVG filter's region, which it may fill: a flood, an offset)
        if (op.svg) {
            D2D1_RECT_F r = filterRect(op.svg->x, op.svg->y, op.svg->w, op.svg->h, !op.svg->regionUser, sp, bbox);
            x0 = std::min(x0, std::floor(r.left)), x1 = std::max(x1, std::ceil(r.right));
            y0 = std::min(y0, std::floor(std::max(r.top, top - reach))), y1 = std::max(y1, std::ceil(std::min(r.bottom, bottom + reach)));
        }
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> brt;
    if (x0 >= x1 || y0 >= y1 || x1 - x0 > 8192 || y1 - y0 > 8192 || FAILED(rt->QueryInterface(IID_PPV_ARGS(&dc))) ||
        FAILED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(x1 - x0, y1 - y0), &brt)))
        return paint(rt, top, bottom);
    std::vector<const FilterOps*> around;  // (the colour filters around it apply to its picture, after it)
    around.swap(g_colorFilters);
    brt->BeginDraw();
    brt->Clear(D2D1::ColorF(0, 0, 0, 0));
    brt->SetTransform(D2D1::Matrix3x2F::Translation(-x0, -y0));
    if (backdropFrom != SIZE_MAX) g_backdropRoots.push_back({backdropFrom, D2D1::Matrix3x2F::Translation(-x0, -y0)});  // (a filter is a backdrop root)
    bool running = paint(brt.Get(), top - reach, bottom + reach);
    if (backdropFrom != SIZE_MAX) g_backdropRoots.pop_back();
    g_colorFilters.swap(around);
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(brt->EndDraw()) || FAILED(brt->GetBitmap(&bitmap))) return running;
    ImagePtr picture = bitmap.Get();
    for (const FilterOp& op : ops) {
        if (op.kind == FilterOp::Kind::Color) {
            then_colour(dc.Get(), op.m, picture);
        } else if (op.kind == FilterOp::Kind::Blur) {
            Microsoft::WRL::ComPtr<ID2D1Effect> blur;
            if (FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blur))) continue;
            blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, op.blur);
            blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
            then(blur.Get(), picture);
        } else if (op.kind == FilterOp::Kind::Drop) {
            // the picture's alpha, blurred by half the radius, in the colour, offset, under the picture
            Microsoft::WRL::ComPtr<ID2D1Effect> shadow, offset, composite;
            if (FAILED(dc->CreateEffect(CLSID_D2D1Shadow, &shadow)) || FAILED(dc->CreateEffect(CLSID_D2D12DAffineTransform, &offset)) ||
                FAILED(dc->CreateEffect(CLSID_D2D1Composite, &composite)))
                continue;
            shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, op.blur / 2);
            shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(op.c.r, op.c.g, op.c.b, op.c.a));
            ImagePtr under = picture;
            then(shadow.Get(), under);
            offset->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F::Translation(op.dx, op.dy));
            then(offset.Get(), under);
            composite->SetInputCount(2);
            composite->SetInput(0, under.Get());
            composite->SetInput(1, picture.Get());
            picture.Reset();
            composite->GetOutput(&picture);
        } else if (op.svg) {
            auto pictureOf = [&](int n) -> ID2D1Bitmap* {
                return n >= 0 && n < (int)imgs.size() && imgs[n].w > 0 ? image_bitmap(rt, imgs[n], gen) : nullptr;
            };
            auto drawing = [&](int n, const D2D1_MATRIX_3X2_F& m) -> ImagePtr {  // (into a picture as large as this one)
                Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> target;
                Microsoft::WRL::ComPtr<ID2D1Bitmap> drawn;
                if (n < 0 || n >= (int)lo.svgs.size() || FAILED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(x1 - x0, y1 - y0), &target))) return nullptr;
                target->BeginDraw();
                target->Clear(D2D1::ColorF(0, 0, 0, 0));
                // (svg_paint clips to a box and draws from its corner: one far round the origin, moved back)
                const float room = 1e4f;
                target->SetTransform(D2D1::Matrix3x2F::Translation(room, room) * m);
                svg_paint(target.Get(), br, lo.svgs[n], lo.svgShapes, -room, -room, 2 * room, 2 * room, pictureOf);
                if (FAILED(target->EndDraw()) || FAILED(target->GetBitmap(&drawn))) return nullptr;
                return drawn.Get();
            };
            picture = svg_filter(dc.Get(), picture, x0, y0, sp, *op.svg, pictureOf, drawing);
        }
    }
    then_colour_filters(dc.Get(), picture);
    dc->DrawImage(picture.Get(), D2D1::Point2F(x0, y0));
    return running;
}

// The items of a filter group (its element's border box bbox), through the filter
static bool paint_filtered(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, size_t from,
                           size_t to, float top, float bottom, uint64_t gen, WidgetPainter* wp, const FilterOps& ops, const D2D1_RECT_F& bbox) {
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (size_t i = from; i < to; ++i) {
        const DItem& d = lo.items[i];
        if (d.k == DItem::K::Text || d.k == DItem::K::Image || d.k == DItem::K::Rect || d.k == DItem::K::Box || d.k == DItem::K::Widget ||
            d.k == DItem::K::Svg || d.k == DItem::K::Background || d.k == DItem::K::Frame) {
            float out = 0;  // (and the shadows that fall outside it)
            if (d.shadows)
                for (const Shadow& sh : *d.shadows)
                    if (!sh.inset) out = std::max(out, std::max(std::fabs(sh.dx), std::fabs(sh.dy)) + 1.5f * sh.blur + std::max(sh.spread, 0.f));
            x0 = std::min(x0, d.x - out), y0 = std::min(y0, d.y - out), x1 = std::max(x1, d.x + d.w + out), y1 = std::max(y1, d.y + d.h + out);
        }
    }
    return paint_through(rt, br, lo, imgs, gen, x0, y0, x1, y1, top, bottom, ops, FilterSpace{bbox, bbox.left, bbox.top}, from,
                         [&](ID2D1RenderTarget* t, float a, float b) { return paint_range(t, br, lo, imgs, from, to, a, b, gen, wp); });
}

// backdrop-filter (Filter Effects 2, 3): the items from the backdrop root up to this one, painted again into a
// picture of the border box, its edges mirrored (what lies outside the box does not bleed in), through the
// functions, and drawn in the box (rounded by its radius) under the element's own background. Painting again rather
// than reading the target back works under clips and layers, and keeps what lies behind the root out.
static bool paint_backdrop(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, size_t at,
                           uint64_t gen, WidgetPainter* wp) {
    const DItem& it = lo.items[at];
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    if (!it.filter || it.w <= 0 || it.h <= 0 || g_backdropRoots.empty() || FAILED(rt->QueryInterface(IID_PPV_ARGS(&dc)))) return false;
    rt->GetFactory(&factory);
    const BackdropRoot root = g_backdropRoots.back();
    // the box in the root's coordinates (the bounds of its corners, for a box a transform turned)
    D2D1_MATRIX_3X2_F now;
    rt->GetTransform(&now);
    D2D1::Matrix3x2F toRoot = *D2D1::Matrix3x2F::ReinterpretBaseType(&now), inverse = *D2D1::Matrix3x2F::ReinterpretBaseType(&root.base);
    if (!inverse.Invert()) return false;
    toRoot = toRoot * inverse;
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (D2D1_POINT_2F corner : {D2D1::Point2F(it.x, it.y), D2D1::Point2F(it.x + it.w, it.y), D2D1::Point2F(it.x, it.y + it.h),
                                 D2D1::Point2F(it.x + it.w, it.y + it.h)}) {
        D2D1_POINT_2F q = toRoot.TransformPoint(corner);
        x0 = std::min(x0, q.x), y0 = std::min(y0, q.y), x1 = std::max(x1, q.x), y1 = std::max(y1, q.y);
    }
    x0 = std::floor(x0), y0 = std::floor(y0), x1 = std::ceil(x1), y1 = std::ceil(y1);
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> brt;
    if (x1 - x0 > 8192 || y1 - y0 > 8192 || FAILED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(x1 - x0, y1 - y0), &brt))) return false;
    std::vector<const FilterOps*> around;  // (what lies behind is painted as it was, its own filters and all)
    around.swap(g_colorFilters);
    brt->BeginDraw();
    brt->Clear(root.document ? D2D1::ColorF(lo.canvas.r, lo.canvas.g, lo.canvas.b, lo.canvas.a) : D2D1::ColorF(0, 0, 0, 0));
    brt->SetTransform(D2D1::Matrix3x2F::Translation(-x0, -y0));
    g_backdropRoots.push_back({root.from, D2D1::Matrix3x2F::Translation(-x0, -y0), root.document});
    bool running = paint_range(brt.Get(), br, lo, imgs, root.from, at, y0, y1, gen, wp);
    g_backdropRoots.pop_back();
    g_colorFilters.swap(around);
    Microsoft::WRL::ComPtr<ID2D1Bitmap> behind;
    if (FAILED(brt->EndDraw()) || FAILED(brt->GetBitmap(&behind))) return running;
    ImagePtr picture = behind.Get();
    Microsoft::WRL::ComPtr<ID2D1Effect> mirror;
    if (SUCCEEDED(dc->CreateEffect(CLSID_D2D1Border, &mirror))) {
        mirror->SetValue(D2D1_BORDER_PROP_EDGE_MODE_X, D2D1_BORDER_EDGE_MODE_MIRROR);
        mirror->SetValue(D2D1_BORDER_PROP_EDGE_MODE_Y, D2D1_BORDER_EDGE_MODE_MIRROR);
        then(mirror.Get(), picture);
    }
    for (const FilterOp& op : *it.filter) {
        if (op.kind == FilterOp::Kind::Color) {
            then_colour(dc.Get(), op.m, picture);
        } else if (op.kind == FilterOp::Kind::Blur && op.blur > 0) {
            Microsoft::WRL::ComPtr<ID2D1Effect> blur;
            if (FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blur))) continue;
            blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, op.blur);
            then(blur.Get(), picture);
        }
        // (a drop-shadow() of the backdrop falls under the backdrop itself, which covers the box: nothing shows)
    }
    then_colour_filters(dc.Get(), picture);  // (the colour filters around the element, as for anything it paints)
    auto box = factory ? rounded_rect_geometry(factory.Get(), D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), itemRadii(it)) : nullptr;
    if (!box) return running;
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), box.Get()), nullptr);
    rt->SetTransform(root.base);
    dc->DrawImage(picture.Get(), D2D1::Point2F(x0, y0), D2D1::RectF(0, 0, x1 - x0, y1 - y0));
    rt->SetTransform(now);
    rt->PopLayer();
    return running;
}

// The item that closes the group `at` opens (or `to`, when none does)
static size_t closing(const LayoutOut& lo, size_t at, size_t to, DItem::K open, DItem::K close) {
    size_t end = at + 1;
    for (int depth = 1; end < to; ++end) {
        if (lo.items[end].k == open) ++depth;
        else if (lo.items[end].k == close && --depth == 0) break;
    }
    return end;
}

// Items under a transform that is not affine in the page's plane (a perspective, CSS Transforms 2, 6): painted flat
// into a picture of their bounds, which Direct2D then draws through the 4x4 matrix (page coordinates in and out,
// before the transform in force). The matrix is column-major for column vectors, which is the row-vector matrix
// Direct2D takes, transposed: the same 16 numbers in the same order.
static bool paint_projected(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, size_t from,
                            size_t to, uint64_t gen, WidgetPainter* wp, const Matrix4& page, float opacity) {
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (size_t i = from; i < to; ++i) {
        const DItem& d = lo.items[i];
        if (d.k == DItem::K::Text || d.k == DItem::K::Image || d.k == DItem::K::Rect || d.k == DItem::K::Box || d.k == DItem::K::Widget ||
            d.k == DItem::K::Svg || d.k == DItem::K::Background || d.k == DItem::K::Frame) {
            float out = 0;  // (and the shadows that fall outside it)
            if (d.shadows)
                for (const Shadow& sh : *d.shadows)
                    if (!sh.inset) out = std::max(out, std::max(std::fabs(sh.dx), std::fabs(sh.dy)) + 1.5f * sh.blur + std::max(sh.spread, 0.f));
            x0 = std::min(x0, d.x - out), y0 = std::min(y0, d.y - out), x1 = std::max(x1, d.x + d.w + out), y1 = std::max(y1, d.y + d.h + out);
        }
    }
    x0 = std::floor(x0), y0 = std::floor(y0), x1 = std::ceil(x1), y1 = std::ceil(y1);
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> brt;
    if (x0 >= x1 || y0 >= y1 || x1 - x0 > 8192 || y1 - y0 > 8192 || FAILED(rt->QueryInterface(IID_PPV_ARGS(&dc))) ||
        FAILED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(x1 - x0, y1 - y0), &brt)))
        return false;
    brt->BeginDraw();
    brt->Clear(D2D1::ColorF(0, 0, 0, 0));
    brt->SetTransform(D2D1::Matrix3x2F::Translation(-x0, -y0));
    g_backdropRoots.push_back({from, D2D1::Matrix3x2F::Translation(-x0, -y0)});  // (a 3D transform is a backdrop root)
    bool running = paint_range(brt.Get(), br, lo, imgs, from, to, -FLT_MAX, FLT_MAX, gen, wp);
    g_backdropRoots.pop_back();
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(brt->EndDraw()) || FAILED(brt->GetBitmap(&bitmap))) return running;
    D2D1_MATRIX_4X4_F m;
    float* cell = &m._11;
    for (int i = 0; i < 16; ++i) cell[i] = (float)page.m[i];
    dc->DrawBitmap(bitmap.Get(), D2D1::RectF(x0, y0, x1, y1), opacity, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, &m);
    return running;
}

bool paint_items(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs,
                 float y0, float y1, uint64_t gen, WidgetPainter* wp) {
    g_colorFilters.clear();
    D2D1_MATRIX_3X2_F base;
    rt->GetTransform(&base);
    g_backdropRoots.assign(1, {0, base, true});
    bool running = paint_range(rt, br, lo, imgs, 0, lo.items.size(), y0, y1, gen, wp);
    g_backdropRoots.clear();
    return running;
}

static bool paint_range(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, LayoutOut& lo, std::vector<ImageRes>& imgs, size_t from,
                        size_t to, float y0, float y1, uint64_t gen, WidgetPainter* wp) {
    std::vector<bool> clips;  // the open clips, innermost last: a clip-path layer (true) or a rectangle
    std::vector<bool> animLayers;  // the open PushAnims: whether each pushed an opacity layer
    std::vector<bool> masks;       // the open PushMasks: whether each pushed a layer
    bool running = false;
    std::vector<D2D1_MATRIX_3X2_F> outer;  // the transforms in force around each open PushTransform
    for (size_t at = from; at < to; ++at) {
        auto& it = lo.items[at];
        if (it.k == DItem::K::PushFilter) {  // the group, to its PopFilter, painted through the filter
            size_t end = at + 1;
            for (int depth = 1; end < to; ++end) {
                if (lo.items[end].k == DItem::K::PushFilter) ++depth;
                else if (lo.items[end].k == DItem::K::PopFilter && --depth == 0) break;
            }
            // (inside a transform, positions say little about what shows)
            float top = outer.empty() ? y0 : -FLT_MAX, bottom = outer.empty() ? y1 : FLT_MAX;
            bool colours = it.filter && colours_only(*it.filter);
            if (it.filter && !colours) {
                running = paint_filtered(rt, br, lo, imgs, at + 1, end, top, bottom, gen, wp, *it.filter, D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h)) || running;
            } else {
                if (colours) {  // (a backdrop root too, its items painted where they stand)
                    g_colorFilters.push_back(it.filter.get());
                    D2D1_MATRIX_3X2_F here;
                    rt->GetTransform(&here);
                    g_backdropRoots.push_back({at + 1, here});
                }
                running = paint_range(rt, br, lo, imgs, at + 1, end, top, bottom, gen, wp) || running;
                if (colours) g_colorFilters.pop_back(), g_backdropRoots.pop_back();
            }
            at = end;  // (its PopFilter)
            continue;
        }
        if (it.k == DItem::K::PopFilter) continue;  // (one without its PushFilter)
        if (it.k == DItem::K::PushAnim && it.anim) {  // opacity and transform as the animations have them now
            const AnimPaint& a = *it.anim;
            float opacity;
            std::shared_ptr<const TransformList> list;
            running = animate(a, animation_now(), opacity, list) || running;
            D2D1_MATRIX_3X2_F now;
            rt->GetTransform(&now);
            if (a.transform) {
                // translate, rotate, scale and the transform about the origin, the parent's perspective before them
                Matrix4 m = Matrix4::translation(0, 0, a.originZ);
                for (const TransformFn* f : {a.translate.get(), a.rotate.get(), a.scale.get()})
                    if (f) m = m * f->matrix(it.w, it.h);
                if (list) m = m * transform_matrix(*list, it.w, it.h);
                m = m * Matrix4::translation(0, 0, -a.originZ);
                double ox = it.x + a.origin[0].resolve(it.w), oy = it.y + a.origin[1].resolve(it.h);
                Matrix4 page = Matrix4::translation(ox, oy) * m * Matrix4::translation(-ox, -oy);
                if (a.perspective) page = Matrix4::translation(it.x, it.y) * *a.perspective * Matrix4::translation(-it.x, -it.y) * page;
                double affine[6];
                bool flat = page.affine(affine);
                if ((a.backfaceHidden && m.m[10] < 0) || !flat) {
                    size_t end = closing(lo, at, to, DItem::K::PushAnim, DItem::K::PopAnim);
                    if (!(a.backfaceHidden && m.m[10] < 0))
                        running = paint_projected(rt, br, lo, imgs, at + 1, end, gen, wp, page, a.opacity ? opacity : 1.f) || running;
                    at = end;  // (its PopAnim)
                    continue;
                }
                outer.push_back(now);
                D2D1::Matrix3x2F local((float)affine[0], (float)affine[1], (float)affine[2], (float)affine[3], (float)affine[4], (float)affine[5]);
                rt->SetTransform(local * *D2D1::Matrix3x2F::ReinterpretBaseType(&now));
            } else {
                outer.push_back(now);
            }
            bool faded = a.opacity && opacity < 0.999f;
            if (faded) {  // (a group, and a backdrop root: Filter Effects 2, 3.1)
                rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity),
                              nullptr);
                D2D1_MATRIX_3X2_F here;
                rt->GetTransform(&here);
                g_backdropRoots.push_back({at + 1, here});
            }
            animLayers.push_back(faded);
            continue;
        }
        if (it.k == DItem::K::PopAnim) {
            if (!animLayers.empty()) {
                if (animLayers.back()) rt->PopLayer(), g_backdropRoots.pop_back();
                animLayers.pop_back();
            }
            if (!outer.empty()) {
                rt->SetTransform(outer.back());
                outer.pop_back();
            }
            continue;
        }
        if (it.k == DItem::K::PushTransform) {
            D2D1_MATRIX_3X2_F now;
            rt->GetTransform(&now);
            if (it.matrix) {  // an element's transform: affine in the page's plane, or projected through a picture
                Matrix4 page = Matrix4::translation(it.x, it.y) * *it.matrix * Matrix4::translation(-it.x, -it.y);
                double affine[6];
                bool back = it.backfaceHidden && it.matrix->m[10] < 0;
                if (back || !page.affine(affine)) {
                    size_t end = closing(lo, at, to, DItem::K::PushTransform, DItem::K::PopTransform);
                    if (!back) running = paint_projected(rt, br, lo, imgs, at + 1, end, gen, wp, page, 1.f) || running;
                    at = end;  // (its PopTransform)
                    continue;
                }
                outer.push_back(now);
                D2D1::Matrix3x2F local((float)affine[0], (float)affine[1], (float)affine[2], (float)affine[3], (float)affine[4], (float)affine[5]);
                rt->SetTransform(local * *D2D1::Matrix3x2F::ReinterpretBaseType(&now));
                continue;
            }
            outer.push_back(now);
            D2D1::Matrix3x2F m(it.bw[0], it.bw[1], it.bw[2], it.bw[3], it.w, it.h);
            D2D1::Matrix3x2F local = D2D1::Matrix3x2F::Translation(-it.x, -it.y) * m * D2D1::Matrix3x2F::Translation(it.x, it.y);
            rt->SetTransform(local * *D2D1::Matrix3x2F::ReinterpretBaseType(&now));
            continue;
        }
        if (it.k == DItem::K::PopTransform) {
            if (!outer.empty()) {
                rt->SetTransform(outer.back());
                outer.pop_back();
            }
            continue;
        }
        if (it.k == DItem::K::PushMask) {
            // CSS Masking 1, 7: the mask layers are drawn as background layers into a picture of the border box, with
            // a transparent edge around it, whose alpha then lets what the element paints show
            bool pushed = false;
            Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> mrt;
            if (it.mask && it.w > 0 && it.h > 0 && it.w < 8192 && it.h < 8192 &&
                SUCCEEDED(rt->CreateCompatibleRenderTarget(D2D1::SizeF(it.w + 2, it.h + 2), &mrt))) {
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> mbr;
                mrt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &mbr);
                mrt->BeginDraw();
                mrt->Clear(D2D1::ColorF(0, 0, 0, 0));
                mrt->SetTransform(D2D1::Matrix3x2F::Translation(1 - it.x, 1 - it.y));
                const MaskPaint& m = *it.mask;
                for (size_t i = m.layers->images.size(); i-- > 0 && mbr;) {  // the last layer first, as backgrounds go
                    if (m.layers->images[i].k == BgImage::None) continue;
                    auto paint = std::make_shared<BgPaint>();
                    paint->bg = m.layers;
                    paint->layer = i;
                    paint->img = i < m.img.size() ? m.img[i] : -1;
                    std::copy(m.b, m.b + 4, paint->b);
                    std::copy(m.p, m.p + 4, paint->p);
                    DItem layer;
                    layer.k = DItem::K::Background;
                    layer.x = it.x, layer.y = it.y, layer.w = it.w, layer.h = it.h;
                    layer.c = Color{0, 0, 0, 1};
                    layer.bg = std::move(paint);
                    paint_background(mrt.Get(), mbr.Get(), layer, imgs, gen);
                }
                Microsoft::WRL::ComPtr<ID2D1Bitmap> picture;
                Microsoft::WRL::ComPtr<ID2D1BitmapBrush> brush;
                if (SUCCEEDED(mrt->EndDraw()) && SUCCEEDED(mrt->GetBitmap(&picture)) &&
                    SUCCEEDED(rt->CreateBitmapBrush(picture.Get(), D2D1::BitmapBrushProperties(),
                                                    D2D1::BrushProperties(1.f, D2D1::Matrix3x2F::Translation(it.x - 1, it.y - 1)), &brush))) {
                    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.f,
                                                        brush.Get()),
                                  nullptr);
                    pushed = true;
                    D2D1_MATRIX_3X2_F here;  // (a mask makes a backdrop root: Filter Effects 2, 3.1)
                    rt->GetTransform(&here);
                    g_backdropRoots.push_back({at + 1, here});
                }
            }
            masks.push_back(pushed);
            continue;
        }
        if (it.k == DItem::K::PopMask) {
            if (!masks.empty()) {
                if (masks.back()) rt->PopLayer(), g_backdropRoots.pop_back();
                masks.pop_back();
            }
            continue;
        }
        if (it.k == DItem::K::PushClip) {
            Microsoft::WRL::ComPtr<ID2D1Geometry> geometry = it.shape ? clipGeometry(rt, *it.shape, it.x, it.y, it.w, it.h) : nullptr;
            if (!geometry && it.radii) {  // overflow: the padding box's curve (CSS Backgrounds 3, 5.3), bw inside the border box
                const float* b = it.bw;
                CornerRadii pad = moved_radii(used_radii(*it.radii, it.w + b[1] + b[3], it.h + b[0] + b[2]), b[0], b[1], b[2], b[3]);
                Microsoft::WRL::ComPtr<ID2D1Factory> factory;
                rt->GetFactory(&factory);
                if (pad.any()) geometry = rounded_rect_geometry(factory.Get(), D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), pad);
            }
            if (geometry) {
                rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geometry.Get()), nullptr);
            } else {
                rt->PushAxisAlignedClip(D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), D2D1_ANTIALIAS_MODE_ALIASED);
            }
            clips.push_back(geometry != nullptr);
            continue;
        }
        if (it.k == DItem::K::PopClip) {
            if (!clips.empty()) {
                if (clips.back()) rt->PopLayer();
                else rt->PopAxisAlignedClip();
                clips.pop_back();
            }
            continue;
        }
        if (outer.empty() && (it.y > y1 || it.y + it.h < y0)) continue;  // inside a transform, positions say little
        switch (it.k) {
            case DItem::K::Box:
                if (it.shadows && (it.shadowParts & 1)) paintBoxShadows(rt, br, it, false);
                if (it.shadows && (it.shadowParts & 2)) {  // the inset shadows go between the background and the borders
                    DItem fill = it;
                    for (Color& bc : fill.bc) bc = Color{};
                    paintBox(rt, br, fill);
                    paintBoxShadows(rt, br, it, true);
                    DItem borders = it;
                    borders.c = Color{};
                    paintBox(rt, br, borders);
                    break;
                }
                paintBox(rt, br, it);
                break;
            case DItem::K::Rect:
                br->SetColor(cf(it.c));
                rt->FillRectangle(D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), br);
                break;
            case DItem::K::Text: {
                // (turned text: drawn from its own origin under a quarter turn that puts it in its box)
                float ox = it.x, oy = it.y;
                D2D1_MATRIX_3X2_F was;
                if (it.turn) {
                    rt->GetTransform(&was);
                    D2D1::Matrix3x2F turn = it.turn == 1 ? D2D1::Matrix3x2F::Rotation(90) * D2D1::Matrix3x2F::Translation(it.x + it.w, it.y)
                                                         : D2D1::Matrix3x2F::Rotation(-90) * D2D1::Matrix3x2F::Translation(it.x, it.y + it.h);
                    rt->SetTransform(turn * *D2D1::Matrix3x2F::ReinterpretBaseType(&was));
                    ox = oy = 0;
                }
                if (it.shadows) paintTextShadows(rt, br, it, ox, oy);
                // what custom highlights cover: their backgrounds under the text, their colours over it (CSS Custom
                // Highlight API 1, 4; under the selection)
                std::vector<WidgetPainter::TextHighlight> marks;
                std::vector<std::vector<DWRITE_HIT_TEST_METRICS>> markRects;
                if (wp && it.pieceCount) wp->highlightsIn(it, marks);
                for (auto& h : marks) {
                    UINT32 n = 0;
                    it.tl->HitTestTextRange(h.a, h.b - h.a, 0, 0, nullptr, 0, &n);
                    auto& rects = markRects.emplace_back(n);
                    if (n && FAILED(it.tl->HitTestTextRange(h.a, h.b - h.a, 0, 0, rects.data(), n, &n))) rects.clear();
                    if (h.bg.a <= 0) continue;
                    br->SetColor(cf(h.bg));
                    for (auto& m : rects) rt->FillRectangle(D2D1::RectF(ox + m.left, oy + m.top, ox + m.left + m.width, oy + m.top + m.height), br);
                }
                // what of it is selected: on the Highlight system colour, in HighlightText (CSS Pseudo 4, 3.2)
                uint32_t a = 0, b = 0;
                std::vector<DWRITE_HIT_TEST_METRICS> sel;
                if (wp && it.pieceCount && wp->selectedText(it, a, b) && b > a) {
                    UINT32 n = 0;
                    it.tl->HitTestTextRange(a, b - a, 0, 0, nullptr, 0, &n);
                    sel.resize(n);
                    if (n && FAILED(it.tl->HitTestTextRange(a, b - a, 0, 0, sel.data(), n, &n))) sel.clear();
                    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT);
                    br->SetColor(it.selFg.a >= 0 ? cf(it.selBg) : D2D1::ColorF(GetRValue(hl) / 255.f, GetGValue(hl) / 255.f, GetBValue(hl) / 255.f, 1));
                    for (auto& m : sel) rt->FillRectangle(D2D1::RectF(ox + m.left, oy + m.top, ox + m.left + m.width, oy + m.top + m.height), br);
                }
                br->SetColor(cf(it.c));
                rt->DrawTextLayout(D2D1::Point2F(ox, oy), it.tl.Get(), br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                for (size_t k = 0; k < marks.size(); ++k) {
                    if (marks[k].color.a < 0) continue;
                    br->SetColor(cf(marks[k].color));
                    for (auto& m : markRects[k]) {
                        rt->PushAxisAlignedClip(D2D1::RectF(ox + m.left, oy + m.top, ox + m.left + m.width, oy + m.top + m.height), D2D1_ANTIALIAS_MODE_ALIASED);
                        rt->DrawTextLayout(D2D1::Point2F(ox, oy), it.tl.Get(), br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                        rt->PopAxisAlignedClip();
                    }
                }
                if (uint32_t at = 0; wp && it.pieceCount && wp->caretIn(it, at)) {  // (in the text's colour: caret-color auto)
                    float px = 0, py = 0;
                    DWRITE_HIT_TEST_METRICS m{};
                    if (SUCCEEDED(it.tl->HitTestTextPosition(at, FALSE, &px, &py, &m)))
                        rt->FillRectangle(D2D1::RectF(ox + px, oy + m.top, ox + px + 1, oy + m.top + m.height), br);
                }
                if (!sel.empty()) {
                    COLORREF ht = GetSysColor(COLOR_HIGHLIGHTTEXT);
                    br->SetColor(it.selFg.a >= 0 ? cf(it.selFg) : D2D1::ColorF(GetRValue(ht) / 255.f, GetGValue(ht) / 255.f, GetBValue(ht) / 255.f, 1));
                    for (auto& m : sel) {
                        rt->PushAxisAlignedClip(D2D1::RectF(ox + m.left, oy + m.top, ox + m.left + m.width, oy + m.top + m.height), D2D1_ANTIALIAS_MODE_ALIASED);
                        rt->DrawTextLayout(D2D1::Point2F(ox, oy), it.tl.Get(), br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                        rt->PopAxisAlignedClip();
                    }
                }
                if (it.turn) rt->SetTransform(was);
                break;
            }
            case DItem::K::Widget:
                if (wp) wp->paintWidget(rt, it);
                break;
            case DItem::K::Background:
                if (it.bg) paint_background(rt, br, it, imgs, gen);
                break;
            case DItem::K::Frame:
                if (wp) wp->paintFrame(rt, it);
                break;
            case DItem::K::Backdrop:
                running = paint_backdrop(rt, br, lo, imgs, at, gen, wp) || running;
                break;
            case DItem::K::Svg:
                if (it.img >= 0 && it.img < (int)lo.svgs.size()) {
                    // an element inside with a filter: through it, its user space where the svg puts it, the lengths
                    // of its CSS functions in user units
                    auto through = [&](const SvgFilterCall& call) {
                        FilterOps ops = call.ops;
                        for (FilterOp& op : ops) op.blur *= call.unit, op.dx *= call.unit, op.dy *= call.unit;
                        running = paint_through(rt, br, lo, imgs, gen, call.covers.left, call.covers.top, call.covers.right, call.covers.bottom, y0,
                                                y1, ops, FilterSpace{call.box, call.ox, call.oy, call.unit}, SIZE_MAX,
                                                [&](ID2D1RenderTarget* t, float, float) {
                                                    call.draw(t);
                                                    return false;
                                                }) ||
                                  running;
                    };
                    svg_paint(rt, br, lo.svgs[it.img], lo.svgShapes, it.x, it.y, it.w, it.h, [&](int n) -> ID2D1Bitmap* {
                        return n >= 0 && n < (int)imgs.size() && imgs[n].w > 0 ? image_bitmap(rt, imgs[n], gen) : nullptr;
                    }, through);
                }
                break;
            case DItem::K::Image: {
                D2D1_RECT_F r = D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h);
                if (it.img >= 0 && it.img < (int)imgs.size() && imgs[it.img].w > 0) {
                    ImageRes& im = imgs[it.img];
                    image_bitmap(rt, im, gen);
                    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc;
                    if (im.bmp && !g_colorFilters.empty() && it.objectFit == 0 && SUCCEEDED(rt->QueryInterface(IID_PPV_ARGS(&dc)))) {
                        ImagePtr picture = im.bmp.Get();  // through the colour filters
                        then_colour_filters(dc.Get(), picture);
                        D2D1_SIZE_F size = im.bmp->GetSize();
                        D2D1_MATRIX_3X2_F was;
                        dc->GetTransform(&was);
                        dc->SetTransform(D2D1::Matrix3x2F::Scale(it.w / size.width, it.h / size.height) * D2D1::Matrix3x2F::Translation(it.x, it.y) *
                                         *D2D1::Matrix3x2F::ReinterpretBaseType(&was));
                        dc->DrawImage(picture.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
                        dc->SetTransform(was);
                    } else if (im.bmp && it.objectFit == 0) rt->DrawBitmap(im.bmp.Get(), r, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    else if (im.bmp) {  // object-fit and object-position (CSS Images 3, 5.5-5.6), clipped to the box
                        float sx = it.w / im.w, sy = it.h / im.h, k = 1;
                        switch (it.objectFit) {
                            case 1: k = std::min(sx, sy); break;
                            case 2: k = std::max(sx, sy); break;
                            case 3: k = 1; break;
                            case 4: k = std::min(1.f, std::min(sx, sy)); break;
                        }
                        float w = im.w * k, h = im.h * k;
                        auto place = [](const Len& l, float room) { return l.u == Len::Pct ? room * l.v / 100.f + l.off : l.resolve(room); };
                        float x = it.x + place(it.objectPos[0], it.w - w), y = it.y + place(it.objectPos[1], it.h - h);
                        rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
                        rt->DrawBitmap(im.bmp.Get(), D2D1::RectF(x, y, x + w, y + h), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                        rt->PopAxisAlignedClip();
                    }
                } else if (it.img == -1 && it.w > 2 && it.h > 2) {
                    br->SetColor(D2D1::ColorF(0xf1f3f4));
                    rt->FillRectangle(r, br);
                    br->SetColor(D2D1::ColorF(0xc4c7c5));
                    rt->DrawRectangle(D2D1::RectF(r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f), br, 1.f);
                }
                break;
            }
            default: break;
        }
    }
    for (; !clips.empty(); clips.pop_back()) {
        if (clips.back()) rt->PopLayer();
        else rt->PopAxisAlignedClip();
    }
    for (; !animLayers.empty(); animLayers.pop_back())
        if (animLayers.back()) rt->PopLayer(), g_backdropRoots.pop_back();
    for (; !masks.empty(); masks.pop_back())
        if (masks.back()) rt->PopLayer(), g_backdropRoots.pop_back();
    if (!outer.empty()) rt->SetTransform(outer.front());
    return running;
}

}  // namespace tb
