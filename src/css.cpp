#include "css.h"
#include "html.h"
#include "url.h"
#include "anim.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <unordered_set>

namespace tb {

Node::Node() = default;
Node::~Node() = default;

StyleEngine::FontResolver StyleEngine::fontResolver = nullptr;

static constexpr auto npos = std::string_view::npos;
static float g_vw = 1024, g_vh = 768, g_rootFont = 16;
bool parse_math_scalar(std::string_view v, bool angle, double& out);

namespace {
bool parse_position(const std::vector<std::string>& T, float fs, Len& x, Len& y);

bool in(std::string_view n, std::initializer_list<std::string_view> l) {
    for (auto x : l)
        if (x == n) return true;
    return false;
}

// Splits at `sep` outside of (), [] and quotes.
std::vector<std::string_view> split_top(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    int depth = 0;
    char q = 0;
    size_t st = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (q) {
            if (c == '\\')
                ++i;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '\\')  // an escaped character is just a character (CSS Syntax 3, 4.3.7)
            ++i;
        else if (c == '"' || c == '\'')
            q = c;
        else if (c == '(' || c == '[')
            ++depth;
        else if (c == ')' || c == ']') {
            if (depth > 0) --depth;
        } else if (c == sep && depth == 0) {
            out.push_back(s.substr(st, i - st));
            st = i + 1;
        }
    }
    out.push_back(s.substr(st));
    return out;
}

// Whitespace-separated component values, respecting parentheses and quotes.
std::vector<std::string> tokens(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    char q = 0;
    for (char c : s) {
        if (q) {
            cur += c;
            if (c == q) q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
            cur += c;
            continue;
        }
        if (c == '(') ++depth;
        if (c == ')' && depth) --depth;
        if (isws(c) && depth == 0) {
            if (!cur.empty()) out.push_back(std::move(cur)), cur.clear();
            continue;
        }
        cur += c;
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

// A number as CSS writes one (CSS Syntax 3, 4.3.12): a sign, digits with a fraction after a point, an exponent; what
// follows is its unit. No hexadecimal, no infinity, no point without digits after it.
bool parse_num(std::string_view s, float& v, std::string_view& unit) {
    size_t i = 0;
    auto digits = [&] {
        size_t from = i;
        while (i < s.size() && isdigit_(s[i])) ++i;
        return i > from;
    };
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    bool whole = digits(), fraction = false;
    if (i + 1 < s.size() && s[i] == '.' && isdigit_(s[i + 1])) {
        ++i;
        fraction = digits();
    }
    if (!whole && !fraction) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {  // an exponent, when digits follow (1em is no exponent)
        size_t j = i + 1;
        if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
        if (j < s.size() && isdigit_(s[j])) {
            i = j;
            digits();
        }
    }
    std::string number(s.substr(0, i));
    v = std::strtof(number.c_str(), nullptr);
    unit = s.substr(i);
    return std::isfinite(v);
}

bool parse_len(std::string_view sv, float fs, Len& out, bool allowAuto);

// <angle> (CSS Values 4, 7.1) in radians; a plain 0 is allowed where the grammar says <zero>.
bool parse_angle(std::string_view t, double& rad) {  // double: cos(90deg) must come out as 6e-17, not 4e-8
    float v;
    std::string_view u;
    if (!parse_num(t, v, u)) return false;
    const double pi = 3.14159265358979323846;
    if (u == "deg") rad = v * pi / 180;
    else if (u == "rad") rad = v;
    else if (u == "grad") rad = v * pi / 200;
    else if (u == "turn") rad = v * 2 * pi;
    else if (u.empty() && v == 0) rad = 0;
    else return false;
    return true;
}

// A <number>, or where `percent` allows it a <percentage> as a fraction; or a math function of numbers
bool number_arg(std::string_view t, double& v, bool percent) {
    float n;
    std::string_view u;
    if (parse_num(t, n, u)) {
        if (!u.empty() && !(percent && u == "%")) return false;
        v = u.empty() ? n : n / 100.0;
        return true;
    }
    return parse_math_scalar(t, false, v);
}
// An <angle> in degrees, or 0 where the grammar allows <zero>; or a math function of angles
bool angle_arg(std::string_view t, double& deg, bool zero) {
    float n;
    std::string_view u;
    if (!parse_num(t, n, u)) return parse_math_scalar(t, true, deg);
    if (u == "deg") deg = n;
    else if (u == "rad") deg = n * 180 / 3.14159265358979323846;
    else if (u == "grad") deg = n * 360.0 / 400;
    else if (u == "turn") deg = n * 360.0;
    else if (u.empty() && n == 0 && zero) deg = 0;
    else return false;
    return true;
}
bool lp_arg(std::string_view t, float fs, Len& l) { return parse_len(t, fs, l, false) && (l.u == Len::Px || l.u == Len::Pct); }
bool length_arg(std::string_view t, float fs, float& px) {  // a <length>, no percentage
    Len l;
    if (!parse_len(t, fs, l, false) || l.u != Len::Px) return false;
    px = l.v;
    return true;
}

// One <transform-function> (CSS Transforms 1, 7.1; CSS Transforms 2, 13), its name in lower case
bool transform_function(const std::string& name, const std::vector<std::string>& a, float fs, TransformFn& f) {
    size_t n = a.size();
    auto num = [&](size_t k, float& out, bool percent) {
        double d;
        if (!number_arg(a[k], d, percent)) return false;
        out = (float)d;
        return true;
    };
    if (name == "matrix" || name == "matrix3d") {
        bool three = name == "matrix3d";
        double v[16];
        if (n != (three ? 16u : 6u)) return false;
        for (size_t k = 0; k < n; ++k)
            if (!number_arg(a[k], v[k], false)) return false;
        f = TransformFn::identity(TransformFn::Matrix);
        if (three) std::copy(v, v + 16, f.m.m);
        else f.m.m[0] = v[0], f.m.m[1] = v[1], f.m.m[4] = v[2], f.m.m[5] = v[3], f.m.m[12] = v[4], f.m.m[13] = v[5];
        return true;
    }
    if (name.rfind("translate", 0) == 0) {
        f = TransformFn::identity(TransformFn::Translate);
        if (name == "translate") return (n == 1 || n == 2) && lp_arg(a[0], fs, f.tx) && (n == 1 || lp_arg(a[1], fs, f.ty));
        if (name == "translatex") return n == 1 && lp_arg(a[0], fs, f.tx);
        if (name == "translatey") return n == 1 && lp_arg(a[0], fs, f.ty);
        if (name == "translatez") return n == 1 && length_arg(a[0], fs, f.tz);
        if (name == "translate3d") return n == 3 && lp_arg(a[0], fs, f.tx) && lp_arg(a[1], fs, f.ty) && length_arg(a[2], fs, f.tz);
        return false;
    }
    if (name.rfind("scale", 0) == 0) {  // (a percentage is a fraction: CSS Transforms 2, 13)
        f = TransformFn::identity(TransformFn::Scale);
        if (name == "scale") {
            if (n < 1 || n > 2 || !num(0, f.x, true)) return false;
            f.y = f.x;
            return n == 1 || num(1, f.y, true);
        }
        if (name == "scalex") return n == 1 && num(0, f.x, true);
        if (name == "scaley") return n == 1 && num(0, f.y, true);
        if (name == "scalez") return n == 1 && num(0, f.z, true);
        if (name == "scale3d") return n == 3 && num(0, f.x, true) && num(1, f.y, true) && num(2, f.z, true);
        return false;
    }
    if (name.rfind("rotate", 0) == 0) {
        f = TransformFn::identity(TransformFn::Rotate);
        double deg;
        if (name == "rotate3d") {
            if (n != 4 || !num(0, f.x, false) || !num(1, f.y, false) || !num(2, f.z, false) || !angle_arg(a[3], deg, true)) return false;
        } else {
            if (n != 1 || !angle_arg(a[0], deg, true)) return false;
            if (name == "rotatex") f.x = 1, f.z = 0;
            else if (name == "rotatey") f.y = 1, f.z = 0;
            else if (name != "rotate" && name != "rotatez") return false;
        }
        f.angle = (float)deg;
        return true;
    }
    if (name == "skew" || name == "skewx" || name == "skewy") {
        f = TransformFn::identity(TransformFn::Skew);
        double ax = 0, ay = 0;
        if (name == "skewy") {
            if (n != 1 || !angle_arg(a[0], ay, true)) return false;
        } else if (n < 1 || n > (name == "skew" ? 2u : 1u) || !angle_arg(a[0], ax, true) || (n == 2 && !angle_arg(a[1], ay, true))) {
            return false;
        }
        f.x = (float)ax, f.y = (float)ay;
        return true;
    }
    if (name == "perspective") {  // <length [0,inf]> | none: a math function below 0 is clamped
        f = TransformFn::identity(TransformFn::Perspective);
        if (n != 1) return false;
        if (a[0] == "none") return true;
        float d;
        if (!length_arg(a[0], fs, d) || (d < 0 && a[0].find('(') == npos)) return false;
        f.x = std::max(d, 0.f);
        return true;
    }
    return false;
}

// <transform-list> (CSS Transforms 1, 7; CSS Transforms 2, 13), in lower case. False when any function is malformed,
// which makes the whole declaration invalid.
bool parse_transform(std::string_view lv, float fs, TransformList& out) {
    size_t i = 0;
    while (i < lv.size()) {
        while (i < lv.size() && isws(lv[i])) ++i;
        if (i >= lv.size()) break;
        size_t open = lv.find('(', i);
        if (open == npos) return false;
        std::string name(lv.substr(i, open - i));  // (a function token: its name right before the parenthesis)
        if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != npos) return false;
        size_t close = open;
        for (int depth = 0; close < lv.size(); ++close)
            if (lv[close] == '(') ++depth;
            else if (lv[close] == ')' && --depth == 0) break;
        if (close >= lv.size()) return false;
        std::vector<std::string> args;
        for (auto a : split_top(lv.substr(open + 1, close - open - 1), ',')) args.emplace_back(trim(a));
        i = close + 1;
        TransformFn f;
        if (!transform_function(name, args, fs, f)) return false;
        out.push_back(std::move(f));
    }
    return !out.empty();
}

// translate, rotate or scale (CSS Transforms 2, 5), other than none, as its function
bool parse_individual_transform(std::string_view prop, const std::vector<std::string>& T, float fs, TransformFn& f) {
    size_t n = T.size();
    if (prop == "translate") {  // <length-percentage> [<length-percentage> <length>?]?
        f = TransformFn::identity(TransformFn::Translate);
        return n >= 1 && n <= 3 && lp_arg(T[0], fs, f.tx) && (n < 2 || lp_arg(T[1], fs, f.ty)) && (n < 3 || length_arg(T[2], fs, f.tz));
    }
    if (prop == "scale") {  // [<number> | <percentage>]{1,3}: y as x, z 1 when not given
        f = TransformFn::identity(TransformFn::Scale);
        double v[3] = {1, 1, 1};
        if (n < 1 || n > 3) return false;
        for (size_t k = 0; k < n; ++k)
            if (!number_arg(T[k], v[k], true)) return false;
        f.x = (float)v[0], f.y = (float)(n > 1 ? v[1] : v[0]), f.z = (float)v[2];
        return true;
    }
    if (prop == "rotate") {  // <angle> | [x | y | z | <number>{3}] && <angle>
        f = TransformFn::identity(TransformFn::Rotate);
        double deg;
        size_t at;  // where the angle is: first or last
        if (n >= 1 && angle_arg(T[0], deg, false)) at = 0;
        else if (n >= 2 && angle_arg(T[n - 1], deg, false)) at = n - 1;
        else return false;
        std::vector<std::string> axis(T.begin() + (at == 0 ? 1 : 0), T.begin() + (at == 0 ? n : n - 1));
        if (axis.size() == 1) {
            if (axis[0] == "x") f.x = 1, f.z = 0;
            else if (axis[0] == "y") f.y = 1, f.z = 0;
            else if (axis[0] != "z") return false;
        } else if (axis.size() == 3) {
            double v[3];
            for (int k = 0; k < 3; ++k)
                if (!number_arg(axis[k], v[k], false)) return false;
            f.x = (float)v[0], f.y = (float)v[1], f.z = (float)v[2];
        } else if (!axis.empty()) {
            return false;
        }
        f.angle = (float)deg;
        return true;
    }
    return false;
}

// transform-origin (CSS Transforms 1, 6): one value, or x then y (two keywords may come y first), and a length for z
bool parse_transform_origin(const std::vector<std::string>& T, float fs, Len& x, Len& y, float& z) {
    x = y = Len{Len::Pct, 50};
    z = 0;
    auto edge = [](const std::string& t, bool horizontal, Len& l) {
        if (t == "center") l = Len{Len::Pct, 50};
        else if (horizontal && (t == "left" || t == "right")) l = Len{Len::Pct, t == "left" ? 0.f : 100.f};
        else if (!horizontal && (t == "top" || t == "bottom")) l = Len{Len::Pct, t == "top" ? 0.f : 100.f};
        else return false;
        return true;
    };
    if (T.size() == 1) return edge(T[0], true, x) || lp_arg(T[0], fs, x) || edge(T[0], false, y);
    if (T.size() != 2 && T.size() != 3) return false;
    if (T.size() == 3 && !length_arg(T[2], fs, z)) return false;
    Len a, b;
    if ((edge(T[0], true, a) || lp_arg(T[0], fs, a)) && (edge(T[1], false, b) || lp_arg(T[1], fs, b))) {
        x = a, y = b;
        return true;
    }
    if (edge(T[0], false, a) && edge(T[1], true, b)) {  // ("top left", "bottom center")
        y = a, x = b;
        return true;
    }
    return false;
}

// sin and cos of an angle in degrees, exact at the multiples of 90 degrees (as Chrome's are), so that rotate(90deg)
// is matrix(0, 1, -1, 0, 0, 0)
void sincos_degrees(double deg, double& s, double& c) {
    double r = std::fmod(deg, 360.0);
    if (r < 0) r += 360;
    if (r == 0) s = 0, c = 1;
    else if (r == 90) s = 1, c = 0;
    else if (r == 180) s = 0, c = -1;
    else if (r == 270) s = -1, c = 0;
    else {
        double a = deg * 3.14159265358979323846 / 180;
        s = std::sin(a), c = std::cos(a);
    }
}

}  // namespace

Matrix4 Matrix4::operator*(const Matrix4& b) const {
    Matrix4 r;
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = sum;
        }
    return r;
}
Matrix4 Matrix4::translation(double x, double y, double z) {
    Matrix4 r;
    r.m[12] = x, r.m[13] = y, r.m[14] = z;
    return r;
}
bool Matrix4::is2d() const {
    return m[2] == 0 && m[3] == 0 && m[6] == 0 && m[7] == 0 && m[8] == 0 && m[9] == 0 && m[10] == 1 && m[11] == 0 && m[14] == 0 && m[15] == 1;
}
bool Matrix4::affine(double out[6]) const {
    if (m[3] != 0 || m[7] != 0 || !(m[15] > 0)) return false;
    double w = m[15];
    out[0] = m[0] / w, out[1] = m[1] / w, out[2] = m[4] / w, out[3] = m[5] / w, out[4] = m[12] / w, out[5] = m[13] / w;
    return true;
}

TransformFn TransformFn::identity(K k) {
    TransformFn f;
    f.k = k;
    if (k == Rotate) f.x = 0, f.y = 0, f.z = 1;
    else if (k == Skew) f.x = 0, f.y = 0;
    else if (k == Perspective) f.x = -1;
    return f;
}

Matrix4 TransformFn::matrix(float width, float height) const {
    Matrix4 r;
    switch (k) {
        case Matrix: return m;
        case Translate:
            r.m[12] = tx.resolve(width), r.m[13] = ty.resolve(height), r.m[14] = tz;
            return r;
        case Scale:
            r.m[0] = x, r.m[5] = y, r.m[10] = z;
            return r;
        case Rotate: {  // about the axis x y z (CSS Transforms 2, 13: rotate3d); none, about no axis at all
            double ux = x, uy = y, uz = z, len = std::sqrt(ux * ux + uy * uy + uz * uz);
            if (len == 0) return r;
            ux /= len, uy /= len, uz /= len;
            double s, c;
            sincos_degrees(angle, s, c);
            double sc = s / 2, sq = (1 - c) / 2;  // sin(a/2) cos(a/2) and sin(a/2)^2
            r.m[0] = 1 - 2 * (uy * uy + uz * uz) * sq;
            r.m[1] = 2 * (ux * uy * sq + uz * sc);
            r.m[2] = 2 * (ux * uz * sq - uy * sc);
            r.m[4] = 2 * (ux * uy * sq - uz * sc);
            r.m[5] = 1 - 2 * (ux * ux + uz * uz) * sq;
            r.m[6] = 2 * (uy * uz * sq + ux * sc);
            r.m[8] = 2 * (ux * uz * sq + uy * sc);
            r.m[9] = 2 * (uy * uz * sq - ux * sc);
            r.m[10] = 1 - 2 * (ux * ux + uy * uy) * sq;
            return r;
        }
        case Skew: {
            double s, c;
            sincos_degrees(x, s, c);
            r.m[4] = s / c;
            sincos_degrees(y, s, c);
            r.m[1] = s / c;
            return r;
        }
        case Perspective:  // (a depth below 1px is 1px: CSS Transforms 2, 12.2)
            if (x >= 0) r.m[11] = -1.0 / std::max(x, 1.f);
            return r;
    }
    return r;
}

Matrix4 transform_matrix(const TransformList& list, float width, float height) {
    Matrix4 m;
    for (const TransformFn& f : list) m = m * f.matrix(width, height);
    return m;
}

Matrix4 element_matrix(const Style& s, const TransformList* transform, float width, float height) {
    Matrix4 m = Matrix4::translation(0, 0, s.transformOriginZ);
    for (const TransformFn* f : {s.translate.get(), s.rotate.get(), s.scale.get()})
        if (f) m = m * f->matrix(width, height);
    if (transform) m = m * transform_matrix(*transform, width, height);
    return m * Matrix4::translation(0, 0, -s.transformOriginZ);
}

Matrix4 perspective_matrix(float depth, float ox, float oy) {
    Matrix4 p;
    p.m[11] = -1.0 / std::max(depth, 1.f);
    return Matrix4::translation(ox, oy) * p * Matrix4::translation(-ox, -oy);
}

namespace {
std::string six_digits(double v) {  // (six significant digits, as Chrome writes computed numbers)
    char b[32];
    snprintf(b, sizeof b, "%.6g", v);
    std::string s = b;
    return s == "-0" ? "0" : s;
}
std::string computed_length(const Len& l) {
    if (l.u == Len::Px) return six_digits(l.v) + "px";
    if (l.off == 0) return six_digits(l.v) + "%";
    return "calc(" + six_digits(l.v) + "% " + (l.off < 0 ? "- " : "+ ") + six_digits(std::fabs(l.off)) + "px)";
}
}  // namespace

std::string transform_text(const Matrix4& m) {
    std::string out;
    if (m.is2d())
        for (int i : {0, 1, 4, 5, 12, 13}) out += (out.empty() ? "matrix(" : ", ") + six_digits(m.m[i]);
    else
        for (int i = 0; i < 16; ++i) out += (i ? ", " : "matrix3d(") + six_digits(m.m[i]);
    return out + ")";
}

std::string individual_transform_text(const TransformFn* f) {
    if (!f) return "none";
    if (f->k == TransformFn::Translate) {  // (a 0 z, then a 0px y, left out)
        bool zeroY = f->ty.u == Len::Px && f->ty.v == 0;
        std::string out = computed_length(f->tx);
        if (f->tz != 0 || !zeroY) out += " " + computed_length(f->ty);
        if (f->tz != 0) out += " " + six_digits(f->tz) + "px";
        return out;
    }
    if (f->k == TransformFn::Scale) {  // (a z of 1, then a y as x, left out)
        std::string out = six_digits(f->x);
        if (f->z != 1 || f->y != f->x) out += " " + six_digits(f->y);
        if (f->z != 1) out += " " + six_digits(f->z);
        return out;
    }
    // rotate: an axis along x, y or z by its name (z by none), the angle turned for an axis the other way
    std::string angle = six_digits(f->angle) + "deg", minus = six_digits(-f->angle) + "deg";
    if (f->y == 0 && f->z == 0 && f->x != 0) return (f->x > 0 ? "x " + angle : "x " + minus);
    if (f->x == 0 && f->z == 0 && f->y != 0) return (f->y > 0 ? "y " + angle : "y " + minus);
    if (f->x == 0 && f->y == 0 && f->z != 0) return f->z > 0 ? angle : minus;
    return six_digits(f->x) + " " + six_digits(f->y) + " " + six_digits(f->z) + " " + angle;
}

// ---- CSS Values 4, 10: math functions. An expression is parsed into a tree whose leaves are numbers, lengths in px
// (every absolute and relative unit is converted when the declaration is applied) and percentages. One without
// percentages is worked out at once; one whose percentages only add up (calc(100% - 2em)) becomes a percentage and an
// offset; any other keeps its tree, which Len::resolve evaluates against the percentage's basis.
struct MathExpr {
    enum K : uint8_t { Num, Px, Pct, Add, Sub, Mul, Div, Neg, Fn } k = Num;
    double v = 0;
    std::string fn;  // Fn: the function; for round() the rounding strategy goes in `arg`
    std::string arg;
    std::vector<std::shared_ptr<const MathExpr>> args;
};

namespace {
using MathPtr = std::shared_ptr<const MathExpr>;
MathPtr leaf(MathExpr::K k, double v) {
    auto e = std::make_shared<MathExpr>();
    e->k = k;
    e->v = v;
    return e;
}
MathPtr node(MathExpr::K k, MathPtr a, MathPtr b = nullptr) {
    auto e = std::make_shared<MathExpr>();
    e->k = k;
    e->args.push_back(std::move(a));
    if (b) e->args.push_back(std::move(b));
    return e;
}
bool is_math_function(std::string_view name) {
    static const char* const names[] = {"calc", "-webkit-calc", "min", "max", "clamp", "round", "mod", "rem", "abs", "sign", "sin",
                                        "cos", "tan", "asin", "acos", "atan", "atan2", "pow", "sqrt", "hypot", "log", "exp"};
    for (const char* n : names)
        if (name == n) return true;
    return false;
}

struct MathParser {
    std::string_view s;
    size_t i = 0;
    float fs;
    bool pct = false;  // a percentage was met
    bool angle = false, length = false;  // an angle, a length was met
    void ws() {
        while (i < s.size() && isws(s[i])) ++i;
    }
    MathPtr sum() {
        MathPtr a = product();
        while (a) {
            size_t save = i;
            bool spaced = i < s.size() && isws(s[i]);
            ws();
            if (i < s.size() && (s[i] == '+' || s[i] == '-') && spaced && i + 1 < s.size() && isws(s[i + 1])) {
                char op = s[i++];
                MathPtr b = product();
                if (!b) return nullptr;
                a = node(op == '+' ? MathExpr::Add : MathExpr::Sub, a, b);
            } else {
                i = save;
                break;
            }
        }
        return a;
    }
    MathPtr product() {
        MathPtr a = value();
        while (a) {
            size_t save = i;
            ws();
            if (i < s.size() && (s[i] == '*' || s[i] == '/')) {
                char op = s[i++];
                MathPtr b = value();
                if (!b) return nullptr;
                a = node(op == '*' ? MathExpr::Mul : MathExpr::Div, a, b);
            } else {
                i = save;
                break;
            }
        }
        return a;
    }
    MathPtr value() {
        ws();
        if (i >= s.size()) return nullptr;
        if (s[i] == '(') {
            ++i;
            MathPtr e = sum();
            ws();
            if (!e || i >= s.size() || s[i] != ')') return nullptr;
            ++i;
            return e;
        }
        size_t st = i;
        if (isalpha((unsigned char)s[i]) || (s[i] == '-' && i + 1 < s.size() && isalpha((unsigned char)s[i + 1]))) {
            while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '_')) ++i;
            std::string name = lower(s.substr(st, i - st));
            if (i < s.size() && s[i] == '(') {
                ++i;
                if (!is_math_function(name)) return nullptr;
                auto f = std::make_shared<MathExpr>();
                f->k = MathExpr::Fn;
                f->fn = name == "-webkit-calc" ? "calc" : name;
                ws();
                if (name == "round") {  // an optional rounding strategy first
                    size_t k = i;
                    while (k < s.size() && isalpha((unsigned char)s[k]) || (k < s.size() && s[k] == '-')) ++k;
                    std::string word = lower(s.substr(i, k - i));
                    if (word == "nearest" || word == "up" || word == "down" || word == "to-zero") {
                        f->arg = word;
                        i = k;
                        ws();
                        if (i < s.size() && s[i] == ',') ++i;
                    }
                }
                for (;;) {
                    MathPtr a = sum();
                    if (!a) return nullptr;
                    f->args.push_back(a);
                    ws();
                    if (i < s.size() && s[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < s.size() && s[i] == ')') {
                        ++i;
                        break;
                    }
                    return nullptr;
                }
                return f;
            }
            if (name == "e") return leaf(MathExpr::Num, 2.718281828459045);
            if (name == "pi") return leaf(MathExpr::Num, 3.141592653589793);
            if (name == "infinity") return leaf(MathExpr::Num, INFINITY);
            if (name == "-infinity") return leaf(MathExpr::Num, -INFINITY);
            if (name == "nan") return leaf(MathExpr::Num, NAN);
            return nullptr;
        }
        // a number, with a unit or a percent sign
        if (s[i] == '+' || s[i] == '-') ++i;
        bool digits = false;
        while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '.')) ++i, digits = true;
        if (!digits) return nullptr;
        if (i + 1 < s.size() && (s[i] == 'e' || s[i] == 'E') && (isdigit((unsigned char)s[i + 1]) || ((s[i + 1] == '-' || s[i + 1] == '+') && i + 2 < s.size() && isdigit((unsigned char)s[i + 2])))) {
            i += 2;
            while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        }
        double n = atof(std::string(s.substr(st, i - st)).c_str());
        size_t u0 = i;
        if (i < s.size() && s[i] == '%') {
            ++i;
            pct = true;
            return leaf(MathExpr::Pct, n);
        }
        while (i < s.size() && isalpha((unsigned char)s[i])) ++i;
        std::string unit = lower(s.substr(u0, i - u0));
        if (unit.empty()) return leaf(MathExpr::Num, n);
        static const double pi = 3.141592653589793;
        angle = unit == "deg" || unit == "rad" || unit == "grad" || unit == "turn" || angle;
        if (unit == "deg") return leaf(MathExpr::Num, n * pi / 180);  // angles as radians, for the trigonometric functions
        if (unit == "rad") return leaf(MathExpr::Num, n);
        if (unit == "grad") return leaf(MathExpr::Num, n * pi / 200);
        if (unit == "turn") return leaf(MathExpr::Num, n * 2 * pi);
        Len l;
        if (!parse_len(std::to_string(n) + unit, fs, l, false) || l.u != Len::Px) return nullptr;
        length = true;
        return leaf(MathExpr::Px, l.v);
    }
};

double eval_node(const MathExpr& e, double base) {
    auto a = [&](size_t k) { return k < e.args.size() ? eval_node(*e.args[k], base) : 0.0; };
    switch (e.k) {
        case MathExpr::Num:
        case MathExpr::Px: return e.v;
        case MathExpr::Pct: return e.v * base / 100;
        case MathExpr::Add: return a(0) + a(1);
        case MathExpr::Sub: return a(0) - a(1);
        case MathExpr::Mul: return a(0) * a(1);
        case MathExpr::Div: return a(0) / a(1);
        case MathExpr::Neg: return -a(0);
        case MathExpr::Fn: break;
    }
    const std::string& f = e.fn;
    size_t n = e.args.size();
    if (f == "calc") return a(0);
    if (f == "min" || f == "max") {
        double r = a(0);
        for (size_t k = 1; k < n; ++k) r = f == "min" ? std::min(r, a(k)) : std::max(r, a(k));
        return r;
    }
    if (f == "clamp") return std::max(a(0), std::min(a(1), a(2)));
    if (f == "round") {
        double v = a(0), step = n > 1 ? a(1) : 1;
        if (step == 0) return NAN;
        double q = v / step;
        double r = e.arg == "up" ? std::ceil(q) : e.arg == "down" ? std::floor(q) : e.arg == "to-zero" ? std::trunc(q) : std::floor(q + 0.5);
        return r * step;
    }
    if (f == "mod") {  // the sign of the divisor
        double b = a(1), r = std::fmod(a(0), b);
        return r != 0 && (r < 0) != (b < 0) ? r + b : r;
    }
    if (f == "rem") return std::fmod(a(0), a(1));
    if (f == "abs") return std::fabs(a(0));
    if (f == "sign") return a(0) > 0 ? 1 : a(0) < 0 ? -1 : 0;
    if (f == "sin") return std::sin(a(0));
    if (f == "cos") return std::cos(a(0));
    if (f == "tan") return std::tan(a(0));
    if (f == "asin") return std::asin(a(0));
    if (f == "acos") return std::acos(a(0));
    if (f == "atan") return std::atan(a(0));
    if (f == "atan2") return std::atan2(a(0), a(1));
    if (f == "pow") return std::pow(a(0), a(1));
    if (f == "sqrt") return std::sqrt(a(0));
    if (f == "hypot") {
        double r = 0;
        for (size_t k = 0; k < n; ++k) r += a(k) * a(k);
        return std::sqrt(r);
    }
    if (f == "log") return n > 1 ? std::log(a(0)) / std::log(a(1)) : std::log(a(0));
    if (f == "exp") return std::exp(a(0));
    return NAN;
}
// The expression as percentage + offset, when it is that simple: sums, and products and quotients by plain numbers
bool linear(const MathExpr& e, double& pct, double& px, bool& constant) {
    switch (e.k) {
        case MathExpr::Num:
        case MathExpr::Px: pct = 0, px = e.v, constant = true; return true;
        case MathExpr::Pct: pct = e.v, px = 0, constant = false; return true;
        case MathExpr::Add:
        case MathExpr::Sub:
        case MathExpr::Mul:
        case MathExpr::Div: {
            double p1, x1, p2, x2;
            bool c1, c2;
            if (!linear(*e.args[0], p1, x1, c1) || !linear(*e.args[1], p2, x2, c2)) return false;
            double sign = e.k == MathExpr::Sub ? -1 : 1;
            if (e.k == MathExpr::Add || e.k == MathExpr::Sub) {
                pct = p1 + sign * p2, px = x1 + sign * x2, constant = c1 && c2;
                return true;
            }
            if (e.k == MathExpr::Mul && (c1 || c2)) {
                double k = c1 ? x1 : x2;
                pct = (c1 ? p2 : p1) * k, px = (c1 ? x2 : x1) * k, constant = c1 && c2;
                return true;
            }
            if (e.k == MathExpr::Div && c2 && x2 != 0) {
                pct = p1 / x2, px = x1 / x2, constant = c1;
                return true;
            }
            return false;
        }
        case MathExpr::Fn:
            if (e.fn == "calc" && e.args.size() == 1) return linear(*e.args[0], pct, px, constant);
            return false;
        default: return false;
    }
}
// A clamp to what a float holds: infinities in lengths become very large ones (CSS Values 4, 10.9)
float finite(double v) { return std::isnan(v) ? 0.f : (float)std::clamp(v, -1e7, 1e7); }
}  // namespace

double eval_math(const MathExpr& e, float base) { return finite(eval_node(e, base)); }

// A math function as a length: worked out now, a percentage and an offset, or kept to be evaluated later
bool parse_math_len(std::string_view v, float fs, Len& out) {
    MathParser p{v, 0, fs};
    MathPtr e = p.value();
    p.ws();
    if (!e || p.i != v.size() || e->k != MathExpr::Fn) return false;
    double pct, px;
    bool constant;
    if (!p.pct) out = {Len::Px, finite(eval_node(*e, 0))};
    else if (linear(*e, pct, px, constant)) out = {Len::Pct, finite(pct), finite(px)};
    else {
        out = {Len::Pct, 0, 0};
        out.expr = e;
    }
    return true;
}

// A math function of numbers alone, or (angle) of angles, in degrees, worked out: false when it is not one, or gives
// another type
bool parse_math_scalar(std::string_view v, bool angle, double& out) {
    MathParser p{v, 0, 16};
    MathPtr e = p.value();
    p.ws();
    if (!e || p.i != v.size() || e->k != MathExpr::Fn || p.pct || p.length || p.angle != angle) return false;
    double r = eval_node(*e, 0);
    if (std::isnan(r)) return false;
    r = std::clamp(r, -1e7, 1e7);  // (an infinity as a very large value: CSS Values 4, 10.9)
    out = angle ? r * 180 / 3.141592653589793 : r;
    return true;
}

// Container query length units (CSS Contain 3, 7): the element whose styles are being computed starts the search for
// the nearest query container (its parent; for a pseudo-element, its originating element), and the sizes looked at
// are recorded, so that a container laid out at another size gets its contents styled again
static const Node* g_cqFrom = nullptr;
static std::unordered_map<const Node*, std::pair<float, float>>* g_cqUsed = nullptr;
// One cq unit along an axis ('w' width or inline, 'h' height or block): 1% of the nearest container's content box
// that can be queried in that axis, else of the small viewport
static float container_unit(char axis) {
    for (const Node* a = g_cqFrom; a; a = a->parent) {
        if (a->type != Node::T::Element || !a->style) continue;
        const std::string& type = *style_keyword(*a->style, "container-type");
        if (type != "size" && (type != "inline-size" || axis != 'w')) continue;
        if (!a->hasBox) {  // not laid out yet: the viewport's for now, and styled again once it is
            if (g_cqUsed) (*g_cqUsed)[a] = {-1.f, -1.f};
            break;
        }
        const Style& s = *a->style;
        float w = a->bw - s.border[1] - s.border[3] - s.padding[1].resolve(a->bw) - s.padding[3].resolve(a->bw);
        float h = a->bh - s.border[0] - s.border[2] - s.padding[0].resolve(a->bw) - s.padding[2].resolve(a->bw);
        if (g_cqUsed) (*g_cqUsed)[a] = {w, h};
        return std::max(0.f, axis == 'w' ? w : h) / 100.f;
    }
    return (axis == 'w' ? g_vw : g_vh) / 100.f;
}

namespace {

bool parse_len(std::string_view sv, float fs, Len& out, bool allowAuto) {
    std::string s = lower(trim(sv));
    if (s.empty()) return false;
    if (s == "auto" || s == "fit-content" || s == "max-content" || s == "min-content") {
        if (!allowAuto) return false;
        out = {Len::Auto, 0};
        return true;
    }
    if (s == "none") {
        out = {Len::None, 0};
        return true;
    }
    if (size_t open = s.find('('); open != std::string::npos && is_math_function(std::string_view(s).substr(0, open)))
        return parse_math_len(s, fs, out);
    float v;
    std::string_view u;
    if (!parse_num(s, v, u)) return false;
    if (u.empty()) {
        if (v == 0) {
            out = {Len::Px, 0};
            return true;
        }
        return false;
    }
    if (u == "px")
        out = {Len::Px, v};
    else if (u == "%")
        out = {Len::Pct, v};
    else if (u == "em")
        out = {Len::Px, v * fs};
    else if (u == "rem")
        out = {Len::Px, v * g_rootFont};
    else if (u == "pt")
        out = {Len::Px, v * 4.f / 3.f};
    else if (u == "pc")
        out = {Len::Px, v * 16.f};
    else if (u == "in")
        out = {Len::Px, v * 96.f};
    else if (u == "cm")
        out = {Len::Px, v * (96.f / 2.54f)};
    else if (u == "mm")
        out = {Len::Px, v * (96.f / 25.4f)};
    else if (u == "vw" || u == "dvw" || u == "svw" || u == "lvw")
        out = {Len::Px, v * g_vw / 100.f};
    else if (u == "vh" || u == "dvh" || u == "svh" || u == "lvh")
        out = {Len::Px, v * g_vh / 100.f};
    else if (u == "vmin")
        out = {Len::Px, v * std::min(g_vw, g_vh) / 100.f};
    else if (u == "vmax")
        out = {Len::Px, v * std::max(g_vw, g_vh) / 100.f};
    else if (u == "cqw" || u == "cqi")
        out = {Len::Px, v * container_unit('w')};
    else if (u == "cqh" || u == "cqb")
        out = {Len::Px, v * container_unit('h')};
    else if (u == "cqmin" || u == "cqmax") {
        float w = container_unit('w'), h = container_unit('h');
        out = {Len::Px, v * (u == "cqmin" ? std::min(w, h) : std::max(w, h))};
    }
    else if (u == "ex" || u == "ch")
        out = {Len::Px, v * fs * 0.5f};
    else if (u == "q")
        out = {Len::Px, v * 37.795f / 40.f};
    else if (u == "lh" || u == "rlh")
        out = {Len::Px, v * fs * 1.2f};
    else
        return false;
    return true;
}

struct NamedColor {
    const char* n;
    uint32_t v;
};
const NamedColor kColors[] = {
    {"aliceblue", 0xf0f8ff}, {"antiquewhite", 0xfaebd7}, {"aqua", 0x00ffff}, {"aquamarine", 0x7fffd4},
    {"azure", 0xf0ffff}, {"beige", 0xf5f5dc}, {"bisque", 0xffe4c4}, {"black", 0x000000},
    {"blanchedalmond", 0xffebcd}, {"blue", 0x0000ff}, {"blueviolet", 0x8a2be2}, {"brown", 0xa52a2a},
    {"burlywood", 0xdeb887}, {"cadetblue", 0x5f9ea0}, {"chartreuse", 0x7fff00}, {"chocolate", 0xd2691e},
    {"coral", 0xff7f50}, {"cornflowerblue", 0x6495ed}, {"cornsilk", 0xfff8dc}, {"crimson", 0xdc143c},
    {"cyan", 0x00ffff}, {"darkblue", 0x00008b}, {"darkcyan", 0x008b8b}, {"darkgoldenrod", 0xb8860b},
    {"darkgray", 0xa9a9a9}, {"darkgreen", 0x006400}, {"darkgrey", 0xa9a9a9}, {"darkkhaki", 0xbdb76b},
    {"darkmagenta", 0x8b008b}, {"darkolivegreen", 0x556b2f}, {"darkorange", 0xff8c00}, {"darkorchid", 0x9932cc},
    {"darkred", 0x8b0000}, {"darksalmon", 0xe9967a}, {"darkseagreen", 0x8fbc8f}, {"darkslateblue", 0x483d8b},
    {"darkslategray", 0x2f4f4f}, {"darkslategrey", 0x2f4f4f}, {"darkturquoise", 0x00ced1},
    {"darkviolet", 0x9400d3}, {"deeppink", 0xff1493}, {"deepskyblue", 0x00bfff}, {"dimgray", 0x696969},
    {"dimgrey", 0x696969}, {"dodgerblue", 0x1e90ff}, {"firebrick", 0xb22222}, {"floralwhite", 0xfffaf0},
    {"forestgreen", 0x228b22}, {"fuchsia", 0xff00ff}, {"gainsboro", 0xdcdcdc}, {"ghostwhite", 0xf8f8ff},
    {"gold", 0xffd700}, {"goldenrod", 0xdaa520}, {"gray", 0x808080}, {"grey", 0x808080}, {"green", 0x008000},
    {"greenyellow", 0xadff2f}, {"honeydew", 0xf0fff0}, {"hotpink", 0xff69b4}, {"indianred", 0xcd5c5c},
    {"indigo", 0x4b0082}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa},
    {"lavenderblush", 0xfff0f5}, {"lawngreen", 0x7cfc00}, {"lemonchiffon", 0xfffacd}, {"lightblue", 0xadd8e6},
    {"lightcoral", 0xf08080}, {"lightcyan", 0xe0ffff}, {"lightgoldenrodyellow", 0xfafad2},
    {"lightgray", 0xd3d3d3}, {"lightgreen", 0x90ee90}, {"lightgrey", 0xd3d3d3}, {"lightpink", 0xffb6c1},
    {"lightsalmon", 0xffa07a}, {"lightseagreen", 0x20b2aa}, {"lightskyblue", 0x87cefa},
    {"lightslategray", 0x778899}, {"lightslategrey", 0x778899}, {"lightsteelblue", 0xb0c4de},
    {"lightyellow", 0xffffe0}, {"lime", 0x00ff00}, {"limegreen", 0x32cd32}, {"linen", 0xfaf0e6},
    {"magenta", 0xff00ff}, {"maroon", 0x800000}, {"mediumaquamarine", 0x66cdaa}, {"mediumblue", 0x0000cd},
    {"mediumorchid", 0xba55d3}, {"mediumpurple", 0x9370db}, {"mediumseagreen", 0x3cb371},
    {"mediumslateblue", 0x7b68ee}, {"mediumspringgreen", 0x00fa9a}, {"mediumturquoise", 0x48d1cc},
    {"mediumvioletred", 0xc71585}, {"midnightblue", 0x191970}, {"mintcream", 0xf5fffa},
    {"mistyrose", 0xffe4e1}, {"moccasin", 0xffe4b5}, {"navajowhite", 0xffdead}, {"navy", 0x000080},
    {"oldlace", 0xfdf5e6}, {"olive", 0x808000}, {"olivedrab", 0x6b8e23}, {"orange", 0xffa500},
    {"orangered", 0xff4500}, {"orchid", 0xda70d6}, {"palegoldenrod", 0xeee8aa}, {"palegreen", 0x98fb98},
    {"paleturquoise", 0xafeeee}, {"palevioletred", 0xdb7093}, {"papayawhip", 0xffefd5},
    {"peachpuff", 0xffdab9}, {"peru", 0xcd853f}, {"pink", 0xffc0cb}, {"plum", 0xdda0dd},
    {"powderblue", 0xb0e0e6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399}, {"red", 0xff0000},
    {"rosybrown", 0xbc8f8f}, {"royalblue", 0x4169e1}, {"saddlebrown", 0x8b4513}, {"salmon", 0xfa8072},
    {"sandybrown", 0xf4a460}, {"seagreen", 0x2e8b57}, {"seashell", 0xfff5ee}, {"sienna", 0xa0522d},
    {"silver", 0xc0c0c0}, {"skyblue", 0x87ceeb}, {"slateblue", 0x6a5acd}, {"slategray", 0x708090},
    {"slategrey", 0x708090}, {"snow", 0xfffafa}, {"springgreen", 0x00ff7f}, {"steelblue", 0x4682b4},
    {"tan", 0xd2b48c}, {"teal", 0x008080}, {"thistle", 0xd8bfd8}, {"tomato", 0xff6347},
    {"turquoise", 0x40e0d0}, {"violet", 0xee82ee}, {"wheat", 0xf5deb3}, {"white", 0xffffff},
    {"whitesmoke", 0xf5f5f5}, {"yellow", 0xffff00}, {"yellowgreen", 0x9acd32},
    // CSS system colors
    {"canvas", 0xffffff}, {"canvastext", 0x000000}, {"linktext", 0x0000ee}, {"visitedtext", 0x551a8b},
    {"buttonface", 0xefefef}, {"buttontext", 0x000000}, {"buttonborder", 0x767676}, {"field", 0xffffff},
    {"fieldtext", 0x000000}, {"graytext", 0x808080}, {"highlight", 0x0078d7}, {"highlighttext", 0xffffff},
    {"window", 0xffffff}, {"windowtext", 0x000000},
};

float hue2rgb(float p, float q, float t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
    return p;
}

}  // namespace

// ---- CSS Color 4 and 5: the colour spaces beyond sRGB, all brought to sRGB in the end (clipped to its gamut)
namespace {
struct Vec3 {
    double x, y, z;
};
Vec3 mul(const double m[9], Vec3 v) {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[3] * v.x + m[4] * v.y + m[5] * v.z, m[6] * v.x + m[7] * v.y + m[8] * v.z};
}
double srgbToLinear(double c) {
    double a = std::fabs(c);
    return (a <= 0.04045 ? c / 12.92 : std::copysign(std::pow((a + 0.055) / 1.055, 2.4), c));
}
double linearToSrgb(double c) {
    double a = std::fabs(c);
    return a <= 0.0031308 ? c * 12.92 : std::copysign(1.055 * std::pow(a, 1 / 2.4) - 0.055, c);
}
// the matrices of CSS Color 4, section 18 (sample code)
const double kLinSrgbToXyz65[9] = {0.41239079926595934, 0.357584339383878, 0.1804807884018343, 0.21263900587151027, 0.715168678767756,
                                   0.07219231536073371, 0.01933081871559182, 0.11919477979462598, 0.9505321522496607};
const double kXyz65ToLinSrgb[9] = {3.2409699419045226, -1.537383177570094, -0.4986107602930034, -0.9692436362808796, 1.8759675015077202,
                                   0.04155505740717559, 0.05563007969699366, -0.20397695888897652, 1.0569715142428786};
const double kD50ToD65[9] = {0.955473421488075, -0.02309845494876471, 0.06325924320057072, -0.0283697093338637, 1.0099953980813041,
                             0.021041441191917323, 0.012314014864481998, -0.020507649298898964, 1.330365926242124};
const double kD65ToD50[9] = {1.0479297925449969, 0.022946870601609652, -0.05019226628920524, 0.02962780877005599, 0.9904344267538799,
                             -0.017073799063418826, -0.009243040646204504, 0.015055191490298152, 0.7518742814281371};
const double kLinP3ToXyz65[9] = {0.4865709486482162, 0.26566769316909306, 0.1982172852343625, 0.2289745640697488, 0.6917385218365064,
                                 0.079286914093745, 0.0, 0.04511338185890264, 1.043944368900976};
const double kLin2020ToXyz65[9] = {0.6369580483012914, 0.14461690358620832, 0.1688809751641721, 0.2627002120112671, 0.6779980715188708,
                                   0.05930171646986196, 0.0, 0.028072693049087428, 1.060985057710791};
const double kOklabToLms[9] = {1.0, 0.3963377773761749, 0.2158037573099136, 1.0, -0.1055613458156586, -0.0638541728258133,
                               1.0, -0.0894841775298119, -1.2914855480194092};
const double kLmsToXyz65[9] = {1.2268798758459243, -0.5578149944602171, 0.2813910456659647, -0.0405757452148008, 1.1122868032803170,
                               -0.0717110580655164, -0.0763729366746601, -0.4214933324022432, 1.5869240198367816};
const double kXyz65ToLms[9] = {0.8190224379967030, 0.3619062600528904, -0.1288737815209879, 0.0329836539323885, 0.9292868615863434,
                               0.0361446663506424, 0.0481771893596242, 0.2642395317527308, 0.6335478284694309};
const double kLmsToOklab[9] = {0.2104542683093140, 0.7936177747023054, -0.0040720430116193, 1.9779985324311684, -2.4285922420485799,
                               0.4505937096174110, 0.0259040424655478, 0.7827717124575296, -0.8086757549230774};
const double kLinA98ToXyz65[9] = {0.5766690429101305, 0.1855582379065463, 0.1882286462349947, 0.29734497525053605, 0.6273635662554661,
                                  0.0752914584939978, 0.02703136138641234, 0.07068885253582723, 0.9913375368376388};
const double kLinProPhotoToXyz50[9] = {0.7977666449006423, 0.13518129740053308, 0.0313477341283922, 0.2880748288194013, 0.711835234241873,
                                       0.00008993693872564, 0.0, 0.0, 0.8251046025104602};
const double kD50White[3] = {0.3457 / 0.3585, 1.0, (1.0 - 0.3457 - 0.3585) / 0.3585};
std::array<double, 9> mul(const double a[9], const double b[9]) {
    std::array<double, 9> m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    return m;
}
std::array<double, 9> invert(const std::array<double, 9>& m) {
    double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    return {(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det, (f * g - d * i) / det, (a * i - c * g) / det,
            (c * d - a * f) / det, (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
}
// The transfer functions of the RGB spaces that are not sRGB's (CSS Color 4, 10): a98-rgb is a pure power,
// prophoto-rgb a power with a short straight part, rec2020 its own curve
double linearIdentity(double c) { return c; }
double a98ToLinear(double c) { return std::copysign(std::pow(std::fabs(c), 563.0 / 256), c); }
double linearToA98(double c) { return std::copysign(std::pow(std::fabs(c), 256.0 / 563), c); }
double prophotoToLinear(double c) { return std::fabs(c) <= 16.0 / 512 ? c / 16 : std::copysign(std::pow(std::fabs(c), 1.8), c); }
double linearToProphoto(double c) { return std::fabs(c) >= 1.0 / 512 ? std::copysign(std::pow(std::fabs(c), 1 / 1.8), c) : c * 16; }
const double kRec2020A = 1.09929682680944, kRec2020B = 0.018053968510807;
double rec2020ToLinear(double c) {
    double x = std::fabs(c);
    return std::copysign(x < kRec2020B * 4.5 ? x / 4.5 : std::pow((x + kRec2020A - 1) / kRec2020A, 1 / 0.45), c);
}
double linearToRec2020(double c) {
    double x = std::fabs(c);
    return std::copysign(x < kRec2020B ? x * 4.5 : kRec2020A * std::pow(x, 0.45) - (kRec2020A - 1), c);
}
// An RGB space of color() and of mixing: its transfer function both ways, and its primaries as a matrix from linear
// light to XYZ D65 and back
struct RgbSpace {
    double (*toLinear)(double);
    double (*fromLinear)(double);
    std::array<double, 9> toXyz, fromXyz;
};
const RgbSpace* rgb_space(MixSpace sp) {
    auto make = [](double (*to)(double), double (*from)(double), std::array<double, 9> m) { return RgbSpace{to, from, m, invert(m)}; };
    static const RgbSpace srgb = make(srgbToLinear, linearToSrgb, std::to_array(kLinSrgbToXyz65)),
                          srgbLinear = make(linearIdentity, linearIdentity, std::to_array(kLinSrgbToXyz65)),
                          p3 = make(srgbToLinear, linearToSrgb, std::to_array(kLinP3ToXyz65)),
                          p3Linear = make(linearIdentity, linearIdentity, std::to_array(kLinP3ToXyz65)),
                          a98 = make(a98ToLinear, linearToA98, std::to_array(kLinA98ToXyz65)),
                          prophoto = make(prophotoToLinear, linearToProphoto, mul(kD50ToD65, kLinProPhotoToXyz50)),
                          rec2020 = make(rec2020ToLinear, linearToRec2020, std::to_array(kLin2020ToXyz65));
    switch (sp) {
        case MixSpace::Srgb: return &srgb;
        case MixSpace::SrgbLinear: return &srgbLinear;
        case MixSpace::DisplayP3: return &p3;
        case MixSpace::DisplayP3Linear: return &p3Linear;
        case MixSpace::A98: return &a98;
        case MixSpace::ProPhoto: return &prophoto;
        case MixSpace::Rec2020: return &rec2020;
        default: return nullptr;
    }
}
// The names of the colour spaces of color() and of <color-interpolation-method> (CSS Color 4, 10 and 13.3); the first
// name of a space is the one it is written back with
const std::pair<const char*, MixSpace> kMixSpaces[] = {
    {"srgb", MixSpace::Srgb},       {"srgb-linear", MixSpace::SrgbLinear}, {"display-p3", MixSpace::DisplayP3},
    {"display-p3-linear", MixSpace::DisplayP3Linear}, {"a98-rgb", MixSpace::A98}, {"prophoto-rgb", MixSpace::ProPhoto},
    {"rec2020", MixSpace::Rec2020}, {"lab", MixSpace::Lab},  {"oklab", MixSpace::Oklab}, {"xyz-d65", MixSpace::XyzD65},
    {"xyz", MixSpace::XyzD65},      {"xyz-d50", MixSpace::XyzD50},         {"lch", MixSpace::Lch},
    {"oklch", MixSpace::Oklch},     {"hsl", MixSpace::Hsl},                {"hwb", MixSpace::Hwb}};
bool mix_space(const std::string& name, MixSpace& sp) {
    for (auto& [n, v] : kMixSpaces)
        if (name == n) {
            sp = v;
            return true;
        }
    return false;
}

Vec3 labToXyz50(Vec3 lab) {
    const double k = 24389.0 / 27, e = 216.0 / 24389;
    double f1 = (lab.x + 16) / 116, f0 = lab.y / 500 + f1, f2 = f1 - lab.z / 200;
    double x = std::pow(f0, 3) > e ? std::pow(f0, 3) : (116 * f0 - 16) / k;
    double y = lab.x > k * e ? std::pow((lab.x + 16) / 116, 3) : lab.x / k;
    double z = std::pow(f2, 3) > e ? std::pow(f2, 3) : (116 * f2 - 16) / k;
    return {x * kD50White[0], y * kD50White[1], z * kD50White[2]};
}
Vec3 xyz50ToLab(Vec3 xyz) {
    const double k = 24389.0 / 27, e = 216.0 / 24389;
    double v[3] = {xyz.x / kD50White[0], xyz.y / kD50White[1], xyz.z / kD50White[2]};
    double f[3];
    for (int i = 0; i < 3; ++i) f[i] = v[i] > e ? std::cbrt(v[i]) : (k * v[i] + 16) / 116;
    return {116 * f[1] - 16, 500 * (f[0] - f[1]), 200 * (f[1] - f[2])};
}
Vec3 oklabToXyz65(Vec3 lab) {
    Vec3 lms = mul(kOklabToLms, lab);
    return mul(kLmsToXyz65, {lms.x * lms.x * lms.x, lms.y * lms.y * lms.y, lms.z * lms.z * lms.z});
}
Vec3 xyz65ToOklab(Vec3 xyz) {
    Vec3 lms = mul(kXyz65ToLms, xyz);
    return mul(kLmsToOklab, {std::cbrt(lms.x), std::cbrt(lms.y), std::cbrt(lms.z)});
}
Vec3 polarToLab(Vec3 lch) {  // L, C, H in degrees to L, a, b
    double h = lch.z * 3.14159265358979323846 / 180;
    return {lch.x, lch.y * std::cos(h), lch.y * std::sin(h)};
}
Vec3 labToPolar(Vec3 lab) {
    double h = std::atan2(lab.z, lab.y) * 180 / 3.14159265358979323846;
    return {lab.x, std::sqrt(lab.y * lab.y + lab.z * lab.z), h < 0 ? h + 360 : h};
}
Vec3 xyz65FromSrgb(const Color& c) { return mul(kLinSrgbToXyz65, {srgbToLinear(c.r), srgbToLinear(c.g), srgbToLinear(c.b)}); }
Color srgbFromXyz65(Vec3 xyz, float alpha) {
    Vec3 lin = mul(kXyz65ToLinSrgb, xyz);
    auto ch = [](double v) { return (float)std::clamp(linearToSrgb(v), 0.0, 1.0); };
    return {ch(lin.x), ch(lin.y), ch(lin.z), alpha};
}

// A hue: a number of degrees or an angle
bool parse_hue(const std::string& t, double& deg) {
    float v;
    std::string_view u;
    if (!parse_num(t, v, u)) return false;
    if (u.empty() || u == "deg") deg = v;
    else if (u == "grad") deg = v * 0.9;
    else if (u == "rad") deg = v * 180 / 3.14159265358979323846;
    else if (u == "turn") deg = v * 360;
    else return false;
    return true;
}
// The channels of a colour function: up to three values (none is 0), and the alpha after a slash
bool color_channels(std::string_view inner, std::vector<std::string>& ch, float& alpha) {
    std::string s(inner);
    size_t slash = s.find('/');
    std::string a = slash == std::string::npos ? std::string() : s.substr(slash + 1);
    if (slash != std::string::npos) s = s.substr(0, slash);
    for (auto& c : s)
        if (c == ',') c = ' ';
    ch = tokens(s);
    alpha = 1;
    if (!trim(a).empty()) {
        float v;
        std::string_view u;
        std::string at = lower(trim(a));
        if (at == "none") alpha = 0;
        else if (!parse_num(at, v, u)) return false;
        else alpha = std::clamp(u == "%" ? v / 100 : v, 0.f, 1.f);
    }
    return true;
}
// A channel as a number: a percentage maps 100% to `full`
bool channel(const std::string& t, double full, double& out) {
    if (t == "none") {
        out = 0;
        return true;
    }
    float v;
    std::string_view u;
    if (!parse_num(t, v, u)) return false;
    if (u == "%") out = v / 100.0 * full;
    else if (u.empty()) out = v;
    else return false;
    return true;
}

Vec3 toSpace(MixSpace sp, const Color& c);
Color fromSpace(MixSpace sp, Vec3 v, float alpha);
}  // namespace
bool parse_interpolation(const std::vector<std::string>& T, size_t& i, MixSpace& sp, HueMethod& hue);

// lab(), lch(), oklab(), oklch(), hwb() and color() (CSS Color 4, 8-10), color-mix() (CSS Color 5, 2)
bool parse_color_function(const std::string& s, Color& out) {
    size_t open = s.find('(');
    if (open == std::string::npos || s.back() != ')') return false;
    std::string fn = s.substr(0, open), inner = s.substr(open + 1, s.size() - open - 2);
    if (fn == "color-mix") {
        // color-mix(<color-interpolation-method>?, [<color> && <percentage [0,100]>?]#{2}): without a method, Oklab
        auto args = split_top(inner, ',');
        if (args.size() != 2 && args.size() != 3) return false;
        MixSpace sp = MixSpace::Oklab;
        HueMethod hue = HueMethod::Shorter;
        if (args.size() == 3) {
            auto how = tokens(lower(trim(args[0])));
            size_t at = 0;
            if (!parse_interpolation(how, at, sp, hue) || at != how.size()) return false;
        }
        Color c[2];
        double p[2] = {NAN, NAN};
        for (int i = 0; i < 2; ++i) {
            auto T = tokens(trim(args[args.size() - 2 + i]));
            std::string color;
            for (auto& t : T) {
                float v;
                std::string_view u;
                if (parse_num(t, v, u) && u == "%") {
                    if (!std::isnan(p[i]) || v < 0 || v > 100) return false;
                    p[i] = v;
                } else color += (color.empty() ? "" : " ") + t;
            }
            if (!parse_color(color, c[i])) return false;
        }
        if (std::isnan(p[0]) && std::isnan(p[1])) p[0] = p[1] = 50;
        else if (std::isnan(p[0])) p[0] = 100 - p[1];
        else if (std::isnan(p[1])) p[1] = 100 - p[0];
        double sum = p[0] + p[1];
        if (sum <= 0) return false;
        double t = p[1] / sum, alphaScale = std::min(1.0, sum / 100);
        out = interpolate_color(sp, hue, c[0], c[1], t);
        out.a = (float)(out.a * alphaScale);
        return true;
    }
    std::vector<std::string> ch;
    float alpha;
    if (!color_channels(inner, ch, alpha)) return false;
    if (fn == "color") {  // color(<space> c1 c2 c3 [/ alpha]?)
        if (ch.size() != 4) return false;
        double v[3];
        for (int i = 0; i < 3; ++i)
            if (!channel(ch[i + 1], 1, v[i])) return false;
        MixSpace sp;
        if (!mix_space(ch[0], sp)) return false;
        Vec3 xyz;
        if (const RgbSpace* rs = rgb_space(sp)) xyz = mul(rs->toXyz.data(), {rs->toLinear(v[0]), rs->toLinear(v[1]), rs->toLinear(v[2])});
        else if (sp == MixSpace::XyzD65) xyz = {v[0], v[1], v[2]};
        else if (sp == MixSpace::XyzD50) xyz = mul(kD50ToD65, {v[0], v[1], v[2]});
        else return false;  // (lab(), oklch() and the others are functions of their own)
        out = srgbFromXyz65(xyz, alpha);
        return true;
    }
    if (ch.size() != 3) return false;
    double a, b, c;
    if (fn == "lab" || fn == "lch") {
        if (!channel(ch[0], 100, a)) return false;
        if (fn == "lab") {
            if (!channel(ch[1], 125, b) || !channel(ch[2], 125, c)) return false;
        } else if (!channel(ch[1], 150, b) || !parse_hue(ch[2] == "none" ? "0" : ch[2], c))
            return false;
        Vec3 lab = fn == "lab" ? Vec3{a, b, c} : polarToLab({a, b, c});
        out = srgbFromXyz65(mul(kD50ToD65, labToXyz50(lab)), alpha);
        return true;
    }
    if (fn == "oklab" || fn == "oklch") {
        if (!channel(ch[0], 1, a)) return false;
        if (fn == "oklab") {
            if (!channel(ch[1], 0.4, b) || !channel(ch[2], 0.4, c)) return false;
        } else if (!channel(ch[1], 0.4, b) || !parse_hue(ch[2] == "none" ? "0" : ch[2], c))
            return false;
        Vec3 lab = fn == "oklab" ? Vec3{a, b, c} : polarToLab({a, b, c});
        out = srgbFromXyz65(oklabToXyz65(lab), alpha);
        return true;
    }
    if (fn == "hwb") {
        double h, w, bl;
        if (!parse_hue(ch[0] == "none" ? "0" : ch[0], h) || !channel(ch[1], 100, w) || !channel(ch[2], 100, bl)) return false;
        out = fromSpace(MixSpace::Hwb, {h, w, bl}, alpha);
        return true;
    }
    return false;
}

namespace {
Vec3 toSpace(MixSpace sp, const Color& c) {
    switch (sp) {
        case MixSpace::Srgb: return {c.r, c.g, c.b};
        case MixSpace::SrgbLinear: return {srgbToLinear(c.r), srgbToLinear(c.g), srgbToLinear(c.b)};
        case MixSpace::DisplayP3:
        case MixSpace::DisplayP3Linear:
        case MixSpace::A98:
        case MixSpace::ProPhoto:
        case MixSpace::Rec2020: {
            const RgbSpace* rs = rgb_space(sp);
            Vec3 lin = mul(rs->fromXyz.data(), xyz65FromSrgb(c));
            return {rs->fromLinear(lin.x), rs->fromLinear(lin.y), rs->fromLinear(lin.z)};
        }
        case MixSpace::XyzD65: return xyz65FromSrgb(c);
        case MixSpace::XyzD50: return mul(kD65ToD50, xyz65FromSrgb(c));
        case MixSpace::Lab: return xyz50ToLab(mul(kD65ToD50, xyz65FromSrgb(c)));
        case MixSpace::Lch: return labToPolar(xyz50ToLab(mul(kD65ToD50, xyz65FromSrgb(c))));
        case MixSpace::Oklab: return xyz65ToOklab(xyz65FromSrgb(c));
        case MixSpace::Oklch: return labToPolar(xyz65ToOklab(xyz65FromSrgb(c)));
        case MixSpace::Hsl:
        case MixSpace::Hwb: {
            double mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b}), d = mx - mn, h = 0;
            if (d > 0) {
                if (mx == c.r) h = std::fmod((c.g - c.b) / d, 6.0);
                else if (mx == c.g) h = (c.b - c.r) / d + 2;
                else h = (c.r - c.g) / d + 4;
                h *= 60;
                if (h < 0) h += 360;
            }
            if (sp == MixSpace::Hwb) return {h, mn * 100, (1 - mx) * 100};
            double l = (mx + mn) / 2, s = d == 0 ? 0 : d / (1 - std::fabs(2 * l - 1));
            return {h, s * 100, l * 100};
        }
    }
    return {};
}
Color fromSpace(MixSpace sp, Vec3 v, float alpha) {
    auto clip = [](double x) { return (float)std::clamp(x, 0.0, 1.0); };
    switch (sp) {
        case MixSpace::Srgb: return {clip(v.x), clip(v.y), clip(v.z), alpha};
        case MixSpace::SrgbLinear: return {clip(linearToSrgb(v.x)), clip(linearToSrgb(v.y)), clip(linearToSrgb(v.z)), alpha};
        case MixSpace::DisplayP3:
        case MixSpace::DisplayP3Linear:
        case MixSpace::A98:
        case MixSpace::ProPhoto:
        case MixSpace::Rec2020: {
            const RgbSpace* rs = rgb_space(sp);
            return srgbFromXyz65(mul(rs->toXyz.data(), {rs->toLinear(v.x), rs->toLinear(v.y), rs->toLinear(v.z)}), alpha);
        }
        case MixSpace::XyzD65: return srgbFromXyz65(v, alpha);
        case MixSpace::XyzD50: return srgbFromXyz65(mul(kD50ToD65, v), alpha);
        case MixSpace::Lab: return srgbFromXyz65(mul(kD50ToD65, labToXyz50(v)), alpha);
        case MixSpace::Lch: return srgbFromXyz65(mul(kD50ToD65, labToXyz50(polarToLab(v))), alpha);
        case MixSpace::Oklab: return srgbFromXyz65(oklabToXyz65(v), alpha);
        case MixSpace::Oklch: return srgbFromXyz65(oklabToXyz65(polarToLab(v)), alpha);
        case MixSpace::Hsl:
        case MixSpace::Hwb: {
            double h = std::fmod(v.x, 360.0);
            if (h < 0) h += 360;
            double w = v.y / 100, bl = v.z / 100, s = v.y / 100, l = v.z / 100;
            auto hslRgb = [&](double s, double l, double& r, double& g, double& b) {  // CSS Color 4, 7.1
                auto f = [&](double n) {
                    double k = std::fmod(n + h / 30, 12.0), a = s * std::min(l, 1 - l);
                    return l - a * std::max(-1.0, std::min({k - 3, 9 - k, 1.0}));
                };
                r = f(0), g = f(8), b = f(4);
            };
            double r, g, b;
            if (sp == MixSpace::Hsl) hslRgb(s, l, r, g, b);
            else if (w + bl >= 1) r = g = b = w / (w + bl);
            else {  // CSS Color 4, 8.1
                hslRgb(1, 0.5, r, g, b);
                r = r * (1 - w - bl) + w;
                g = g * (1 - w - bl) + w;
                b = b * (1 - w - bl) + w;
            }
            return {clip(r), clip(g), clip(b), alpha};
        }
    }
    return {};
}
}  // namespace

Color interpolate_color(MixSpace sp, HueMethod method, const Color& c0, const Color& c1, double t) {
    Vec3 a = toSpace(sp, c0), b = toSpace(sp, c1);
    bool hsx = sp == MixSpace::Hsl || sp == MixSpace::Hwb, polar = hsx || sp == MixSpace::Lch || sp == MixSpace::Oklch;
    int hueAt = !polar ? -1 : hsx ? 0 : 2;
    double va[3] = {a.x, a.y, a.z}, vb[3] = {b.x, b.y, b.z};
    if (polar) {
        // a grey's hue is powerless and so missing (13.4): it takes the other colour's, so white to blue stays blue
        auto grey = [](const Color& c) { return std::fabs(c.r - c.g) < 1e-4f && std::fabs(c.g - c.b) < 1e-4f; };
        double &h1 = va[hueAt], &h2 = vb[hueAt];
        if (grey(c0) && !grey(c1)) h1 = h2;
        else if (grey(c1) && !grey(c0)) h2 = h1;
        double d = h2 - h1;  // the hue goes the way the method says (13.6)
        switch (method) {
            case HueMethod::Shorter:
                if (d > 180) h1 += 360;
                else if (d < -180) h2 += 360;
                break;
            case HueMethod::Longer:
                if (0 < d && d < 180) h1 += 360;
                else if (-180 < d && d <= 0) h2 += 360;
                break;
            case HueMethod::Increasing:
                if (d < 0) h2 += 360;
                break;
            case HueMethod::Decreasing:
                if (d > 0) h1 += 360;
                break;
        }
    }
    // premultiplied by alpha, the hue not (13.5); undone after, unless the alpha comes out zero
    double al = c0.a + (c1.a - c0.a) * t, m[3];
    for (int k = 0; k < 3; ++k) {
        if (k == hueAt) m[k] = va[k] + (vb[k] - va[k]) * t;
        else {
            double v = va[k] * c0.a + (vb[k] * c1.a - va[k] * c0.a) * t;
            m[k] = al > 0 ? v / al : v;
        }
    }
    return fromSpace(sp, {m[0], m[1], m[2]}, (float)al);
}
const char* mix_space_name(MixSpace sp) {
    for (auto& [n, v] : kMixSpaces)
        if (v == sp) return n;
    return "";
}
// <color-interpolation-method> at T[i] (CSS Color 4, 13.3): "in", a space, and after a polar space a hue method and
// "hue"; i moves past it
bool parse_interpolation(const std::vector<std::string>& T, size_t& i, MixSpace& sp, HueMethod& hue) {
    if (i + 1 >= T.size() || T[i] != "in" || !mix_space(T[i + 1], sp)) return false;
    i += 2;
    hue = HueMethod::Shorter;
    static const std::pair<const char*, HueMethod> kHues[] = {
        {"shorter", HueMethod::Shorter}, {"longer", HueMethod::Longer}, {"increasing", HueMethod::Increasing}, {"decreasing", HueMethod::Decreasing}};
    bool polar = sp == MixSpace::Lch || sp == MixSpace::Oklch || sp == MixSpace::Hsl || sp == MixSpace::Hwb;
    if (polar && i + 1 < T.size() && T[i + 1] == "hue")
        for (auto& [n, v] : kHues)
            if (T[i] == n) {
                hue = v;
                i += 2;
                break;
            }
    return true;
}

bool parse_color(std::string_view sv, Color& out) {
    std::string s = lower(trim(sv));
    if (s.empty()) return false;
    if (s == "transparent") {
        out = {0, 0, 0, 0};
        return true;
    }
    if (s[0] == '#') {
        std::string h = s.substr(1);
        for (char c : h)
            if (!isdigit_(c) && !(c >= 'a' && c <= 'f')) return false;
        auto hv = [](char c) { return isdigit_(c) ? c - '0' : c - 'a' + 10; };
        if (h.size() == 3 || h.size() == 4) {
            out.r = hv(h[0]) * 17 / 255.f;
            out.g = hv(h[1]) * 17 / 255.f;
            out.b = hv(h[2]) * 17 / 255.f;
            out.a = h.size() == 4 ? hv(h[3]) * 17 / 255.f : 1.f;
            return true;
        }
        if (h.size() == 6 || h.size() == 8) {
            out.r = (hv(h[0]) * 16 + hv(h[1])) / 255.f;
            out.g = (hv(h[2]) * 16 + hv(h[3])) / 255.f;
            out.b = (hv(h[4]) * 16 + hv(h[5])) / 255.f;
            out.a = h.size() == 8 ? (hv(h[6]) * 16 + hv(h[7])) / 255.f : 1.f;
            return true;
        }
        return false;
    }
    if (istarts(s, "lab(") || istarts(s, "lch(") || istarts(s, "oklab(") || istarts(s, "oklch(") || istarts(s, "hwb(") ||
        istarts(s, "color(") || istarts(s, "color-mix("))
        return parse_color_function(s, out);
    if (istarts(s, "light-dark(")) {
        auto args = split_top(std::string_view(s).substr(11, s.size() > 12 ? s.size() - 12 : 0), ',');
        return !args.empty() && parse_color(args[0], out);
    }
    if (istarts(s, "rgb") || istarts(s, "hsl")) {
        size_t a = s.find('('), b = s.rfind(')');
        if (a == std::string::npos) return false;
        std::string inner = s.substr(a + 1, (b == std::string::npos ? s.size() : b) - a - 1);
        for (auto& c : inner)
            if (c == ',' || c == '/') c = ' ';
        auto T = tokens(inner);
        if (T.size() < 3) return false;
        float v[4] = {0, 0, 0, 1};
        bool pct[4] = {};
        for (size_t i = 0; i < T.size() && i < 4; ++i) {
            std::string_view u;
            if (T[i] == "none") {
                v[i] = 0;
                continue;
            }
            if (i == 0 && s[0] == 'h') {  // a hue: degrees, or an angle (CSS Color 4, 7.1)
                double deg;
                if (!parse_hue(T[i], deg)) return false;
                v[i] = (float)deg;
                continue;
            }
            if (!parse_num(T[i], v[i], u)) return false;
            pct[i] = u == "%";
        }
        if (T.size() >= 4) out.a = std::clamp(pct[3] ? v[3] / 100.f : v[3], 0.f, 1.f);
        else out.a = 1;
        if (s[0] == 'r') {
            for (int i = 0; i < 3; ++i) v[i] = std::clamp(pct[i] ? v[i] / 100.f : v[i] / 255.f, 0.f, 1.f);
            out.r = v[0];
            out.g = v[1];
            out.b = v[2];
        } else {
            float h = std::fmod(v[0], 360.f) / 360.f;
            if (h < 0) h += 1;
            float sa = std::clamp(v[1] / 100.f, 0.f, 1.f), l = std::clamp(v[2] / 100.f, 0.f, 1.f);
            if (sa == 0) {
                out.r = out.g = out.b = l;
            } else {
                float q = l < 0.5f ? l * (1 + sa) : l + sa - l * sa, p = 2 * l - q;
                out.r = hue2rgb(p, q, h + 1.f / 3);
                out.g = hue2rgb(p, q, h);
                out.b = hue2rgb(p, q, h - 1.f / 3);
            }
        }
        return true;
    }
    for (auto& c : kColors)
        if (s == c.n) {
            out = rgb(c.v);
            return true;
        }
    // system colours (CSS Color 4, 6.2), as a light page shows them
    static const std::pair<const char*, uint32_t> systemColors[] = {
        {"canvas", 0xffffff}, {"canvastext", 0x000000}, {"linktext", 0x0000ee}, {"visitedtext", 0x551a8b},
        {"activetext", 0xff0000}, {"buttonface", 0xefefef}, {"buttontext", 0x000000}, {"buttonborder", 0x767676},
        {"field", 0xffffff}, {"fieldtext", 0x000000}, {"highlight", 0x3390ff}, {"highlighttext", 0xffffff},
        {"selecteditem", 0x3390ff}, {"selecteditemtext", 0xffffff}, {"mark", 0xffff00}, {"marktext", 0x000000},
        {"graytext", 0x808080}, {"accentcolor", 0x0075ff}, {"accentcolortext", 0xffffff}};
    for (auto& [n, v] : systemColors)
        if (s == n) {
            out = rgb(v);
            return true;
        }
    return false;
}

bool replaced_like(const Node* n) {
    const std::string& nm = n->name;
    return nm == "img" || nm == "input" || nm == "select" || nm == "textarea" || nm == "svg" ||
           nm == "canvas" || nm == "video" || nm == "iframe" || nm == "object" || nm == "embed" || nm == "audio";
}

const char* display_name(Display d) {
    switch (d) {
        case Display::Inline: return "inline";
        case Display::Contents: return "contents";
        case Display::Block: return "block";
        case Display::ListItem: return "list-item";
        case Display::InlineBlock: return "inline-block";
        case Display::None: return "none";
        case Display::Table: return "table";
        case Display::RowGroup: return "table-row-group";
        case Display::Row: return "table-row";
        case Display::Cell: return "table-cell";
        case Display::Flex: return "flex";
        case Display::InlineFlex: return "inline-flex";
        case Display::Grid: return "grid";
        case Display::InlineGrid: return "inline-grid";
    }
    return "?";
}

std::string color_str(const Color& c) {
    char buf[64];
    if (c.a >= 0.999f)
        snprintf(buf, sizeof buf, "#%02x%02x%02x", int(c.r * 255 + .5f), int(c.g * 255 + .5f), int(c.b * 255 + .5f));
    else
        snprintf(buf, sizeof buf, "rgba(%d,%d,%d,%.2f)", int(c.r * 255 + .5f), int(c.g * 255 + .5f), int(c.b * 255 + .5f), c.a);
    return buf;
}

// ============================================================================
// Stylesheet parsing
// ============================================================================
namespace {

std::string strip_comments(std::string_view s) {
    std::string r;
    r.reserve(s.size());
    char q = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (q) {
            r += c;
            if (c == '\\' && i + 1 < s.size()) {
                r += s[++i];
            } else if (c == q)
                q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            q = c;
            r += c;
            continue;
        }
        if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            size_t e = s.find("*/", i + 2);
            if (e == npos) break;
            i = e + 1;
            r += ' ';
            continue;
        }
        r += c;
    }
    return r;
}

size_t block_end(std::string_view s, size_t open) {
    int depth = 0;
    char q = 0;
    for (size_t i = open; i < s.size(); ++i) {
        char c = s[i];
        if (q) {
            if (c == '\\')
                ++i;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '\\')
            ++i;
        else if (c == '"' || c == '\'')
            q = c;
        else if (c == '{')
            ++depth;
        else if (c == '}') {
            if (--depth == 0) return i;
        }
    }
    return npos;
}

bool ident_char(char c) { return isalnum_(c) || c == '-' || c == '_' || (unsigned char)c >= 0x80; }

// Consume an escaped code point (CSS Syntax 3, 4.3.7), from just after the backslash: up to six hex digits and one
// whitespace after them, or the next character as it is; appended to out as UTF-8
void consume_escape(std::string_view s, size_t& i, std::string& out) {
    int n = 0;
    uint32_t cp = 0;
    while (n < 6 && i < s.size() && isxdigit((unsigned char)s[i])) {
        cp = cp * 16 + (uint32_t)(isdigit((unsigned char)s[i]) ? s[i] - '0' : (tolower(s[i]) - 'a' + 10));
        ++i;
        ++n;
    }
    if (n == 0) {
        if (i < s.size()) out += s[i++];  // (the rest of a multi-byte character follows as it is)
        else out += "\xEF\xBF\xBD";
        return;
    }
    if (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n')) ++i;
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 63));
        out += (char)(0x80 | (cp & 63));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 63));
        out += (char)(0x80 | ((cp >> 6) & 63));
        out += (char)(0x80 | (cp & 63));
    }
}

std::string read_ident(std::string_view s, size_t& i) {
    std::string r;
    while (i < s.size()) {
        char c = s[i];
        if (c == '\\') {
            if (i + 1 >= s.size() || s[i + 1] == '\n') break;  // not a valid escape (CSS Syntax 3, 4.3.8)
            ++i;
            consume_escape(s, i, r);
            continue;
        }
        if (!ident_char(c)) break;
        r += c;
        ++i;
    }
    return r;
}

bool parse_nth(std::string_view arg, int& a, int& b) {
    std::string s;
    for (char c : arg)
        if (!isws(c)) s += lc(c);
    size_t of = s.find("of");
    if (of != std::string::npos) s = s.substr(0, of);
    if (s == "odd") {
        a = 2;
        b = 1;
        return true;
    }
    if (s == "even") {
        a = 2;
        b = 0;
        return true;
    }
    size_t n = s.find('n');
    if (n == std::string::npos) {
        a = 0;
        b = atoi(s.c_str());
        return !s.empty();
    }
    std::string as = s.substr(0, n), bs = s.substr(n + 1);
    a = as.empty() || as == "+" ? 1 : as == "-" ? -1 : atoi(as.c_str());
    b = bs.empty() ? 0 : atoi(bs.c_str());
    return true;
}

bool parse_selector(std::string_view s, Selector& out);
bool parse_compound(std::string_view s, size_t& i, Compound& c, uint32_t& spec) {
    bool any = false;
    while (i < s.size()) {
        char ch = s[i];
        if (c.pseudoElement && (ch == '#' || ch == '.' || ch == '[' || ch == '*' || ch == '|')) return false;
        if (ch == '*') {
            ++i;
            any = true;
            continue;
        }
        if (ch == '|') {  // namespace prefix: ignore
            ++i;
            continue;
        }
        if (ident_char(ch) && !isdigit_(ch) && !any) {
            c.tag = lower(read_ident(s, i));
            spec += 1;
            any = true;
            continue;
        }
        if (ch == '#') {
            ++i;
            c.id = read_ident(s, i);
            if (c.id.empty()) return false;
            spec += 1 << 20;
            any = true;
            continue;
        }
        if (ch == '.') {
            ++i;
            c.classes.push_back(read_ident(s, i));
            if (c.classes.back().empty()) return false;
            spec += 1 << 10;
            any = true;
            continue;
        }
        if (ch == '[') {
            AttrSel a;
            ++i;
            while (i < s.size() && isws(s[i])) ++i;
            a.name = lower(read_ident(s, i));
            if (a.name.empty()) return false;
            while (i < s.size() && isws(s[i])) ++i;
            if (i < s.size() && s[i] != ']') {
                char op = s[i];
                if (op == '=') {
                    a.op = '=';
                    ++i;
                } else if ((op == '~' || op == '|' || op == '^' || op == '$' || op == '*') && i + 1 < s.size() && s[i + 1] == '=') {
                    a.op = op;
                    i += 2;
                } else
                    return false;
                while (i < s.size() && isws(s[i])) ++i;
                if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
                    char quote = s[i++];
                    while (i < s.size() && s[i] != quote) {
                        if (s[i] == '\n' || s[i] == '\r' || s[i] == '\f') return false;
                        if (s[i] == '\\') {
                            ++i;
                            if (i < s.size() && s[i] == '\r') { ++i; if (i < s.size() && s[i] == '\n') ++i; }
                            else if (i < s.size() && (s[i] == '\n' || s[i] == '\f')) ++i;
                            else consume_escape(s, i, a.val);
                        } else a.val += s[i++];
                    }
                    if (i == s.size()) return false;
                    ++i;
                } else {
                    a.val = read_ident(s, i);
                    if (a.val.empty()) return false;
                }
                while (i < s.size() && isws(s[i])) ++i;
                if (i < s.size() && (lc(s[i]) == 'i' || lc(s[i]) == 's')) a.caseFlag = lc(s[i++]);
                while (i < s.size() && isws(s[i])) ++i;
            }
            if (i == s.size() || s[i++] != ']') return false;
            c.attrs.push_back(std::move(a));
            spec += 1 << 10;
            any = true;
            continue;
        }
        if (ch == ':') {
            ++i;
            bool elem = false;
            if (i < s.size() && s[i] == ':') {
                elem = true;
                ++i;
            }
            std::string name = lower(read_ident(s, i));
            std::string arg;
            bool functional = i < s.size() && s[i] == '(';
            if (functional) {
                int depth = 0;
                char quote = 0;
                size_t st = i + 1;
                for (; i < s.size(); ++i) {
                    char ch = s[i];
                    if (ch == '\\') { ++i; continue; }
                    if (quote) { if (ch == quote) quote = 0; continue; }
                    if (ch == '"' || ch == '\'') quote = ch;
                    else if (ch == '(') ++depth;
                    else if (ch == ')' && --depth == 0) break;
                }
                if (i >= s.size()) return false;
                arg = std::string(s.substr(st, i - st));
                ++i;
            }
            bool takesArgument = in(name, {"slotted", "nth-child", "nth-last-child", "nth-of-type", "nth-last-of-type",
                                          "not", "is", "where", "matches", "-webkit-any", "has", "lang", "dir", "state", "highlight"});
            if (name != "host" && functional != takesArgument) return false;
            any = true;
            if (name == "host" || name == "slotted") {  // CSS Scoping 3.2 and 3.3: the host from inside, and what its slots hold
                if (elem != (name == "slotted") || (functional && trim(arg).empty())) return false;
                Pseudo hp;
                hp.k = name == "host" ? Pseudo::Host : Pseudo::Slotted;
                std::string_view a = trim(arg);
                if (!a.empty()) {
                    auto inner = std::make_shared<Compound>();
                    size_t k = 0;
                    uint32_t sp2 = 0;
                    if (!parse_compound(a, k, *inner, sp2) || k != a.size()) return false;
                    hp.inner = inner;
                } else if (hp.k == Pseudo::Slotted)
                    c.never = true;
                spec += 1 << 10;
                c.pseudos.push_back(std::move(hp));
                continue;
            }
            if ((name == "before" || name == "after") && arg.empty()) {  // CSS 2 12.1, CSS Pseudo-Elements 4: with one colon or two
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = name == "before" ? 1 : 2;
                spec += 1;
                continue;
            }
            if (name == "backdrop" && elem && arg.empty()) {  // CSS Position 4, 5.2: under an element of the top layer
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = 3;
                spec += 1;
                continue;
            }
            if ((name == "placeholder" || name == "marker" || name == "first-letter" || name == "first-line") && arg.empty() &&
                (elem || name == "first-letter" || name == "first-line")) {
                // CSS Pseudo 4, 4.2, 4.3, 2.2 and 2.1 (::first-letter and ::first-line also with CSS 2's one colon)
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = name == "placeholder" ? 4 : name == "marker" ? 5 : name == "first-letter" ? 6 : 7;
                spec += 1;
                continue;
            }
            if (name == "highlight" && elem && functional) {  // CSS Pseudo 4, 3.1: ::highlight(<custom-ident>)
                std::string id(trim(arg));
                if (id.empty() || id.find_first_of(" \t\n,()") != std::string::npos) return false;
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = 9;
                c.highlight = id;
                spec += 1;
                continue;
            }
            if (name == "target-text" && elem && !functional) {  // CSS Pseudo 4, 3.1: a highlight of its own name
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = 9;
                c.highlight = "::target-text";
                spec += 1;
                continue;
            }
            if (name == "selection" && elem && !functional) {  // CSS Pseudo 4, 3.1
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = 8;
                spec += 1;
                continue;
            }
            if (name == "file-selector-button" && elem && !functional) {  // CSS Pseudo 4, 4.4
                if (c.pseudoElement) c.never = true;
                c.pseudoElement = 10;
                spec += 1;
                continue;
            }
            if (elem && istarts(name, "-webkit-")) {
                c.never = true;
                continue;
            }
            if (elem) return false;
            if (c.pseudoElement) c.never = true;  // a pseudo-class after a pseudo-element is not supported
            spec += 1 << 10;
            Pseudo p;
            if (name == "first-child")
                p.k = Pseudo::FirstChild;
            else if (name == "last-child")
                p.k = Pseudo::LastChild;
            else if (name == "only-child")
                p.k = Pseudo::OnlyChild;
            else if (name == "root")
                p.k = Pseudo::Root;
            else if (name == "link" || name == "any-link")
                p.k = Pseudo::Link;
            else if (name == "empty")
                p.k = Pseudo::Empty;
            else if (name == "first-of-type")
                p.k = Pseudo::FirstOfType;
            else if (name == "last-of-type")
                p.k = Pseudo::LastOfType;
            else if (name == "nth-child" || name == "nth-last-child") {
                p.k = name == "nth-last-child" ? Pseudo::NthLastChild : Pseudo::NthChild;
                if (!parse_nth(arg, p.a, p.b)) c.never = true;
            } else if (name == "not" || name == "is" || name == "where" || name == "matches" || name == "-webkit-any" || name == "has") {
                // a selector list (Selectors 4, 4.2-4.5); :is() and :not() count as their most specific argument,
                // :where() as nothing. An argument that does not parse drops out of :is() and :where().
                auto list = std::make_shared<std::vector<Selector>>();
                uint32_t most = 0;
                bool bad = false;
                for (auto part : split_top(arg, ',')) {
                    std::string_view a = trim(part);
                    char comb = ' ';
                    if (name == "has" && !a.empty() && (a[0] == '>' || a[0] == '+' || a[0] == '~')) {
                        comb = a[0];
                        a = trim(a.substr(1));
                    }
                    Selector one;
                    bool parsed = parse_selector(a, one);
                    if (!parsed || one.parts.back().pseudoElement) {
                        bad = true;
                        continue;
                    }
                    most = std::max(most, one.spec);
                    if (name == "has") {  // anchor the relative selector at the element :has() is tried on
                        Selector rel;
                        rel.parts.emplace_back().pseudos.push_back(Pseudo{Pseudo::HasAnchor});
                        rel.combs.push_back(comb);
                        for (auto& part : one.parts) rel.parts.push_back(std::move(part));
                        for (char k : one.combs) rel.combs.push_back(k);
                        one = std::move(rel);
                    }
                    list->push_back(std::move(one));
                }
                // :not() and :has() take only arguments that parse (their lists are not forgiving); :is() and :where()
                // drop the ones that do not, and match nothing when none is left
                if (bad && (name == "not" || name == "has")) return false;
                if (list->empty()) {
                    c.never = true;
                    continue;
                }
                p.k = name == "not" ? Pseudo::Not : name == "has" ? Pseudo::Has : Pseudo::Is;
                p.list = list;
                spec -= 1 << 10;  // the pseudo-class itself counts as its argument does
                if (name != "where") spec += most;
            } else if (name == "defined") {
                p.k = Pseudo::Defined;
            } else if (name == "nth-of-type" || name == "nth-last-of-type") {
                p.k = name == "nth-of-type" ? Pseudo::NthOfType : Pseudo::NthLastOfType;
                if (!parse_nth(arg, p.a, p.b)) c.never = true;
            } else if (name == "only-of-type") {
                p.k = Pseudo::OnlyOfType;
            } else if (name == "hover") {
                p.k = Pseudo::Hover;
            } else if (name == "active") {
                p.k = Pseudo::Active;
            } else if (name == "focus") {
                p.k = Pseudo::Focus;
            } else if (name == "focus-within") {
                p.k = Pseudo::FocusWithin;
            } else if (name == "focus-visible") {
                p.k = Pseudo::FocusVisible;
            } else if (name == "checked") {
                p.k = Pseudo::Checked;
            } else if (name == "disabled") {
                p.k = Pseudo::Disabled;
            } else if (name == "enabled") {
                p.k = Pseudo::Enabled;
            } else if (name == "required") {
                p.k = Pseudo::Required;
            } else if (name == "optional") {
                p.k = Pseudo::Optional;
            } else if (name == "read-only") {
                p.k = Pseudo::ReadOnly;
            } else if (name == "read-write") {
                p.k = Pseudo::ReadWrite;
            } else if (name == "placeholder-shown") {
                p.k = Pseudo::PlaceholderShown;
            } else if (name == "target") {
                p.k = Pseudo::Target;
            } else if (name == "lang") {
                p.k = Pseudo::Lang;
                p.arg = lower(trim(arg));
                if (p.arg.size() >= 2 && (p.arg[0] == '"' || p.arg[0] == '\'')) p.arg = p.arg.substr(1, p.arg.size() - 2);
            } else if (name == "scope") {
                p.k = Pseudo::Scope;
            } else if (name == "state" && functional) {  // :state(<ident>): a custom element's custom state (CSS Selectors 4)
                p.k = Pseudo::State;
                p.arg = std::string(trim(arg));
                bool ident = !p.arg.empty() && !isdigit((unsigned char)p.arg[0]) && !(p.arg[0] == '-' && p.arg.size() > 1 && isdigit((unsigned char)p.arg[1]));
                for (char ch : p.arg) ident = ident && (isalnum((unsigned char)ch) || ch == '-' || ch == '_' || (unsigned char)ch >= 0x80);
                if (!ident) return false;
            } else if (name == "dir") {  // :dir(ltr) and :dir(rtl) (Selectors 4, 7.1); other values match nothing
                p.k = Pseudo::Dir;
                p.arg = lower(trim(arg));
            } else if (name == "valid" || name == "invalid") {
                p.k = name == "valid" ? Pseudo::Valid : Pseudo::Invalid;
            } else if (name == "in-range" || name == "out-of-range") {
                p.k = name == "in-range" ? Pseudo::InRange : Pseudo::OutOfRange;
            } else if (name == "indeterminate") {
                p.k = Pseudo::Indeterminate;
            } else if (name == "fullscreen") {
                p.k = Pseudo::Fullscreen;
            } else if (name == "modal") {
                p.k = Pseudo::Modal;
            } else if (name == "popover-open") {
                p.k = Pseudo::PopoverOpen;
            } else if (name == "open") {
                p.k = Pseudo::Open;
            } else if (name == "user-valid" || name == "user-invalid") {  // Selectors 4, 13.3.4
                p.k = name == "user-valid" ? Pseudo::UserValid : Pseudo::UserInvalid;
            } else if (in(name, {"playing", "paused", "seeking", "buffering", "stalled", "muted"})) {  // Selectors 4, 11.1-2
                static const Pseudo::K kinds[] = {Pseudo::Playing, Pseudo::Paused, Pseudo::Seeking, Pseudo::Buffering, Pseudo::Stalled, Pseudo::Muted};
                static const char* const names[] = {"playing", "paused", "seeking", "buffering", "stalled", "muted"};
                for (int k = 0; k < 6; ++k)
                    if (name == names[k]) p.k = kinds[k];
            } else if (name == "volume-locked") {
                p.k = Pseudo::Never;  // (the user agent never locks the volume here)
            } else if (in(name, {"visited", "autofill", "picture-in-picture"})) {
                p.k = Pseudo::Never;  // states that never hold here (a link is never reported as visited: Selectors 4, 8.1)
            } else {
                return false;  // vendor and unknown pseudo-classes make the selector invalid, and its whole rule (Selectors 4, 3.9)
            }
            c.pseudos.push_back(std::move(p));
            continue;
        }
        break;
    }
    return any;
}

bool parse_selector(std::string_view s, Selector& out) {
    size_t i = 0;
    while (i < s.size() && isws(s[i])) ++i;
    while (true) {
        Compound c;
        if (!parse_compound(s, i, c, out.spec)) return false;
        if (!out.parts.empty() && out.parts.back().pseudoElement) return false;  // a pseudo-element ends a selector
        out.parts.push_back(std::move(c));
        size_t before = i;
        while (i < s.size() && isws(s[i])) ++i;
        if (i >= s.size()) break;
        char comb = ' ';
        if (s[i] == '>' || s[i] == '+' || s[i] == '~') {
            comb = s[i++];
            while (i < s.size() && isws(s[i])) ++i;
        } else if (i == before) {
            return false;
        }
        out.combs.push_back(comb);
    }
    return !out.parts.empty();
}

int parse_media(std::string_view prelude, Sheet& sh) {
    sh.media.push_back(MediaQuery{std::string(trim(prelude))});
    return (int)sh.media.size() - 1;
}

bool parse_display(const std::string& v, Display& d);
bool parse_filter(std::string_view v, float fs, std::shared_ptr<const FilterOps>& out);
bool parse_shadows(std::string_view v, float fs, bool box, std::shared_ptr<const Shadows>& out);

// ---- registered custom properties (CSS Properties and Values API 1)
// The document's registered properties while it is styled
const std::unordered_map<std::string, PropertyRegistration>* g_properties = nullptr;

// One component of a <syntax> (5.1): a data type name or an identifier, maybe with + (a list separated by spaces)
// or # (by commas)
struct SyntaxPart {
    std::string type;  // the data type, or the identifier
    bool ident = false;
    char mult = 0;
};
// A <syntax> string: '*' (an empty list), or components joined by |. False when it is malformed.
bool parse_syntax(std::string_view text, std::vector<SyntaxPart>& out) {
    out.clear();
    std::string_view s = trim(text);
    if (s == "*") return true;
    static const char* const types[] = {"length", "number", "percentage", "length-percentage", "color", "image", "url", "integer",
                                        "angle", "time", "resolution", "transform-function", "custom-ident", "transform-list", "string"};
    for (auto piece : split_top(s, '|')) {
        std::string_view c = trim(piece);
        if (c.empty()) return false;
        SyntaxPart part;
        if (c.back() == '+' || c.back() == '#') {
            part.mult = c.back();
            c.remove_suffix(1);
        }
        if (c.size() > 2 && c.front() == '<' && c.back() == '>') {
            part.type = std::string(c.substr(1, c.size() - 2));
            if (std::find_if(std::begin(types), std::end(types), [&](const char* k) { return part.type == k; }) == std::end(types)) return false;
            if (part.mult && part.type == "transform-list") return false;  // (a list already)
        } else {
            // an identifier, not a CSS-wide keyword nor "default"
            bool ok = !c.empty() && (isalpha((unsigned char)c[0]) || c[0] == '_' || c[0] == '-' || (unsigned char)c[0] >= 0x80);
            for (char ch : c) ok = ok && (isalnum((unsigned char)ch) || ch == '-' || ch == '_' || (unsigned char)ch >= 0x80);
            std::string l = lower(c);
            if (!ok || in(l, {"inherit", "initial", "unset", "revert", "revert-layer", "default"})) return false;
            part.type = std::string(c);
            part.ident = true;
        }
        out.push_back(std::move(part));
    }
    return !out.empty();
}
std::string number_text(double v) {  // a number as CSSOM writes one: six decimals at most, no trailing zeros
    char buf[64];
    snprintf(buf, sizeof buf, "%.6f", v);
    std::string out = buf;
    out.erase(out.find_last_not_of('0') + 1);
    if (out.back() == '.') out.pop_back();
    return out == "-0" ? "0" : out;
}
std::string color_text(const Color& c) {  // rgb() or rgba(), as CSSOM serializes a computed colour
    char buf[64];
    int r = (int)std::lround(c.r * 255), g = (int)std::lround(c.g * 255), b = (int)std::lround(c.b * 255);
    if (c.a >= 1) snprintf(buf, sizeof buf, "rgb(%d, %d, %d)", r, g, b);
    else {  // (alpha in the fewest decimals, two or three, that give the same 8-bit value: CSS Color 4, 15.2)
        double two = std::round(c.a * 100) / 100, alpha = std::lround(two * 255) == std::lround(c.a * 255) ? two : std::round(c.a * 1000) / 1000;
        snprintf(buf, sizeof buf, "rgba(%d, %d, %d, %s)", r, g, b, number_text(alpha).c_str());
    }
    return buf;
}
// One value of a data type, computed (6.2): lengths absolute against the font size, numbers and colours canonical,
// the others as written. False when it is not of that type.
bool type_compute(const SyntaxPart& part, std::string_view raw, float fs, std::string& out) {
    std::string v(trim(raw)), l = lower(v);
    if (v.empty()) return false;
    if (part.ident) {
        out = v;
        return v == part.type;
    }
    const std::string& t = part.type;
    float n;
    std::string_view u;
    if (t == "length" || t == "length-percentage" || t == "percentage") {
        Len len;
        if (!parse_len(l, fs, len, false)) return false;
        if (len.u == Len::Px && t != "percentage") out = number_text(len.v) + "px";
        else if (len.u == Len::Pct && len.off == 0 && t != "length") out = number_text(len.v) + "%";
        else if (len.u == Len::Pct && t == "length-percentage") out = "calc(" + number_text(len.v) + "% + " + number_text(len.off) + "px)";
        else return false;
        return true;
    }
    if (t == "number" || t == "integer") {
        if (!parse_num(l, n, u) || !u.empty()) return false;
        if (t == "integer" && l.find_first_of(".e") != std::string::npos) return false;
        out = number_text(n);
        return true;
    }
    if (t == "angle") {
        double rad;
        if (!parse_angle(l, rad)) return false;
        out = number_text(rad * 180 / 3.14159265358979323846) + "deg";
        return true;
    }
    if (t == "time") {
        if (!parse_num(l, n, u) || (u != "s" && u != "ms")) return false;
        out = number_text(u == "ms" ? n / 1000 : n) + "s";
        return true;
    }
    if (t == "resolution") {
        if (!parse_num(l, n, u) || n < 0) return false;
        double dppx = u == "dppx" || u == "x" ? n : u == "dpi" ? n / 96 : u == "dpcm" ? n * 2.54 / 96 : -1;
        if (dppx < 0) return false;
        out = number_text(dppx) + "dppx";
        return true;
    }
    if (t == "color") {
        Color c;
        if (l == "currentcolor") out = "currentcolor";
        else if (parse_color(l, c)) out = color_text(c);
        else return false;
        return true;
    }
    out = v;
    if (t == "custom-ident")
        return !in(l, {"inherit", "initial", "unset", "revert", "revert-layer", "default"}) && v.find_first_of(" (),'\"") == std::string::npos &&
               !isdigit((unsigned char)v[0]);
    if (t == "string") return v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0];
    if (t == "url") return istarts(l, "url(") && l.back() == ')';
    if (t == "image") return (istarts(l, "url(") || l.find("gradient(") != std::string::npos) && l.back() == ')';
    if (t == "transform-function" || t == "transform-list") {
        TransformList list;
        return parse_transform(l, fs, list) && (t == "transform-list" || list.size() == 1);
    }
    return false;
}
// A value against a syntax (5.2): the first component it fits gives its computed value
bool syntax_compute(const std::vector<SyntaxPart>& syntax, std::string_view value, float fs, std::string& out) {
    for (const SyntaxPart& part : syntax) {
        if (!part.mult) {
            if (type_compute(part, value, fs, out)) return true;
            continue;
        }
        std::vector<std::string> items;
        if (part.mult == '+')
            items = tokens(value);
        else
            for (auto item : split_top(value, ',')) items.emplace_back(trim(item));
        std::string joined, one;
        bool ok = !items.empty();
        for (size_t i = 0; ok && i < items.size(); ++i) {
            ok = type_compute(part, items[i], fs, one);
            joined += (i ? (part.mult == '+' ? " " : ", ") : "") + one;
        }
        if (ok) {
            out = joined;
            return true;
        }
    }
    return false;
}
const std::vector<SyntaxPart>& syntax_of(const std::string& text) {  // (parsed once for each syntax string)
    static std::unordered_map<std::string, std::vector<SyntaxPart>> parsed;
    auto it = parsed.find(text);
    if (it == parsed.end()) {
        std::vector<SyntaxPart> parts;
        parse_syntax(text, parts);
        it = parsed.emplace(text, std::move(parts)).first;
    }
    return it->second;
}
// Whether a value computes alone (3.1): no var(), and no length relative to the font or the viewport
bool computationally_independent(std::string_view v) {
    std::string l = lower(v);
    if (l.find("var(") != std::string::npos || l.find("env(") != std::string::npos) return false;
    for (size_t i = 0; i < l.size(); ++i) {
        if (!isdigit((unsigned char)l[i])) continue;
        size_t j = i;
        while (j < l.size() && (isdigit((unsigned char)l[j]) || l[j] == '.')) ++j;
        size_t k = j;
        while (k < l.size() && isalpha((unsigned char)l[k])) ++k;
        std::string unit = l.substr(j, k - j);
        if (in(unit, {"em", "ex", "ch", "ic", "cap", "rem", "rex", "rch", "ric", "rcap", "lh", "rlh", "vw", "vh", "vi", "vb", "vmin", "vmax",
                      "svw", "svh", "lvw", "lvh", "dvw", "dvh", "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax"}))
            return false;
        i = k;
    }
    return true;
}
// A registration from its parts, as @property and CSS.registerProperty() take them: false when the name is not a
// custom property's, the syntax is malformed, or the initial value is missing, does not fit or does not compute alone
bool make_registration(const std::string& name, const std::string& syntax, bool inherits, const std::string* initial, PropertyRegistration& out) {
    std::vector<SyntaxPart> parts;
    if (name.size() < 3 || name.compare(0, 2, "--") != 0 || !parse_syntax(syntax, parts)) return false;
    out.name = name;
    out.syntax = std::string(trim(syntax));
    out.inherits = inherits;
    out.initial.clear();
    if (parts.empty()) {  // the universal syntax: any initial value, or none
        if (initial) out.initial = std::string(trim(*initial));
        return true;
    }
    return initial && computationally_independent(*initial) && syntax_compute(parts, *initial, 16, out.initial);
}
// @property <custom-property-name> { syntax; inherits; initial-value } (CSS Properties and Values API 1, 3.2)
void parse_property_rule(std::string_view prelude, std::string_view body, Sheet& sh) {
    PropertyRuleDescriptors d;
    PropertyRegistration r;
    if (property_rule(prelude, body, d, &r)) sh.properties.push_back(std::move(r));  // (an invalid rule does nothing)
}

// ---- border-radius (CSS Backgrounds 3, 5)
// <length-percentage [0,inf]>: a negative length or percentage is invalid; a math function's negative result is
// clamped where it is used (CSS Values 4, 10.12)
bool parse_radius(const std::string& t, float fs, Len& out) {
    if (!parse_len(t, fs, out, false) || (out.u != Len::Px && out.u != Len::Pct)) return false;
    return t.find('(') != npos || out.v >= 0;
}
// border-radius: <length-percentage [0,inf]>{1,4} [ / <length-percentage [0,inf]>{1,4} ]? (5.1): the horizontal
// radii, then the vertical ones (the same when there is no slash), each list given out to the corners as margin's
// are to the sides. legacy: -webkit-border-radius, whose two lengths without a slash are every corner's horizontal and
// vertical radius, as Chrome and Safari take them.
bool parse_border_radius(std::string_view v, float fs, Radii& out, bool legacy) {
    std::string spaced;  // (a slash need not have spaces round it)
    int depth = 0;
    for (char ch : v) {
        depth += ch == '(' ? 1 : ch == ')' ? -1 : 0;
        if (ch == '/' && depth == 0) spaced += " / ";
        else spaced += ch;
    }
    std::vector<Len> lists[2];
    int which = 0;
    for (const std::string& t : tokens(spaced)) {
        if (t == "/") {
            if (which == 1 || lists[0].empty()) return false;
            which = 1;
            continue;
        }
        Len l;
        if (lists[which].size() == 4 || !parse_radius(t, fs, l)) return false;
        lists[which].push_back(l);
    }
    if (lists[0].empty() || (which == 1 && lists[1].empty())) return false;
    if (legacy && which == 0 && lists[0].size() == 2) {
        lists[1] = {lists[0][1]};
        lists[0].pop_back();
    } else if (which == 0) {
        lists[1] = lists[0];
    }
    auto toCorners = [](const std::vector<Len>& l, Len* to) {
        to[0] = l[0];
        to[1] = l.size() > 1 ? l[1] : l[0];
        to[2] = l.size() > 2 ? l[2] : l[0];
        to[3] = l.size() > 3 ? l[3] : to[1];
    };
    toCorners(lists[0], out.x);
    toCorners(lists[1], out.y);
    return true;
}
// A corner's longhand: <length-percentage [0,inf]>{1,2}, its horizontal radius and its vertical one (the same when
// there is one)
bool parse_corner_radius(std::string_view v, float fs, Len& x, Len& y) {
    std::vector<std::string> T = tokens(v);
    if (T.empty() || T.size() > 2 || !parse_radius(T[0], fs, x)) return false;
    if (T.size() == 1) y = x;
    else if (!parse_radius(T[1], fs, y)) return false;
    return true;
}
// The corner a border radius property sets: 0 top-left, 1 top-right, 2 bottom-right, 3 bottom-left; -1 border-radius;
// -2 another property. (The -webkit- forms are the Compatibility Standard's aliases.)
int radius_corner(std::string_view prop) {
    if (istarts(prop, "-webkit-")) prop.remove_prefix(8);
    static const char* const names[] = {"border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius"};
    for (int i = 0; i < 4; ++i)
        if (prop == names[i]) return i;
    return prop == "border-radius" ? -1 : -2;
}
// The style's radii: none when every corner is square
std::shared_ptr<const Radii> kept_radii(const Radii& r) {
    for (int i = 0; i < 4; ++i)
        for (const Len* l : {&r.x[i], &r.y[i]})
            if (l->expr || l->v != 0 || l->off != 0) return std::make_shared<Radii>(r);
    return nullptr;
}

// ---- the properties this engine has no field of its own for: their computed values kept as text, for the scripts
// that read them (getComputedStyle), in Style::inheritedKw and ownKw
// A property's name, whether it is inherited, its initial value (as computed), and its grammar, in the syntax of CSS
// Properties and Values API 1, 5.1, with what property definitions add to it: a range ("<length [0,inf]>"), groups in
// brackets, components in any order ("a || b"), a function by its name ("path()", its arguments not checked), and the
// types <alpha> (CSS Color 4: a number or a percentage, computed to a number in [0, 1]), <line-width> (CSS Backgrounds
// 3: thin, medium, thick or a length not negative), <dashed-ident> and <counters> (CSS Lists 3, 4: a counter name and
// maybe an integer, again and again). A null grammar is one this engine does not have: any value is taken, and
// computed as far as its tokens say (kept_compute).
struct KeptValue {
    const char* name;
    bool inherited;
    const char* initial;
    const char* grammar;
};
const KeptValue kKeptValues[] = {
    {"-webkit-border-image", false, "none", nullptr},
    {"-webkit-box-align", false, "stretch", "stretch | start | end | center | baseline"},
    {"-webkit-box-decoration-break", false, "slice", "slice | clone"},
    {"-webkit-box-direction", false, "normal", "normal | reverse"},
    {"-webkit-box-flex", false, "0", "<number>"},
    {"-webkit-box-ordinal-group", false, "1", "<integer [1,inf]>"},
    {"-webkit-box-orient", false, "horizontal", "horizontal | vertical | inline-axis | block-axis"},
    {"-webkit-box-pack", false, "start", "start | end | center | justify"},
    {"-webkit-box-reflect", false, "none", nullptr},
    {"-webkit-font-smoothing", true, "auto", "auto | none | antialiased | subpixel-antialiased"},
    {"-webkit-line-break", true, "auto", "auto | loose | normal | strict | after-white-space"},
    {"-webkit-line-clamp", false, "none", "none | <integer [1,inf]>"},
    {"-webkit-locale", true, "auto", "auto | <string>"},
    {"-webkit-mask-box-image", false, "none", nullptr},
    {"-webkit-mask-box-image-outset", false, "0", nullptr},
    {"-webkit-mask-box-image-repeat", false, "stretch", nullptr},
    {"-webkit-mask-box-image-slice", false, "0 fill", nullptr},
    {"-webkit-mask-box-image-source", false, "none", "none | <image>"},
    {"-webkit-mask-box-image-width", false, "auto", nullptr},
    {"-webkit-mask-position-x", false, "0%", nullptr},
    {"-webkit-mask-position-y", false, "0%", nullptr},
    {"-webkit-rtl-ordering", true, "logical", "logical | visual"},
    {"-webkit-ruby-position", true, "before", "before | after"},
    {"-webkit-tap-highlight-color", true, "rgba(0, 0, 0, 0.18)", "<color>"},
    {"-webkit-text-combine", true, "none", "none | horizontal"},
    {"-webkit-text-fill-color", true, "currentcolor", "<color>"},
    {"-webkit-text-orientation", true, "vertical-right", "vertical-right | upright | sideways | sideways-right"},
    {"-webkit-text-security", true, "none", "none | disc | circle | square"},
    {"-webkit-text-stroke-color", true, "currentcolor", "<color>"},
    {"-webkit-text-stroke-width", true, "0px", "<line-width>"},
    {"-webkit-user-drag", false, "auto", "auto | none | element"},
    {"-webkit-user-modify", true, "read-only", "read-only | read-write | read-write-plaintext-only"},
    {"-webkit-writing-mode", true, "horizontal-tb", "horizontal-tb | vertical-rl | vertical-lr"},
    {"accent-color", true, "auto", "auto | <color>"},
    {"align-content", false, "normal", nullptr},
    {"alignment-baseline", false, "auto", "auto | baseline | before-edge | text-before-edge | middle | central | after-edge | text-after-edge | ideographic | alphabetic | hanging | mathematical | text-bottom | text-top"},
    {"anchor-name", false, "none", "none | <dashed-ident>#"},
    {"anchor-scope", false, "none", "none | all | <dashed-ident>#"},
    {"animation-composition", false, "replace", "[replace | add | accumulate]#"},
    {"animation-delay", false, "0s", "<time>#"},
    {"animation-direction", false, "normal", "[normal | reverse | alternate | alternate-reverse]#"},
    {"animation-duration", false, "0s", "[auto | <time [0,inf]>]#"},
    {"animation-fill-mode", false, "none", "[none | forwards | backwards | both]#"},
    {"animation-iteration-count", false, "1", "[infinite | <number [0,inf]>]#"},
    {"animation-name", false, "none", "[none | <custom-ident> | <string>]#"},
    {"animation-play-state", false, "running", "[running | paused]#"},
    {"animation-range-end", false, "normal", nullptr},
    {"animation-range-start", false, "normal", nullptr},
    {"animation-timeline", false, "auto", nullptr},
    {"animation-timing-function", false, "ease", nullptr},
    {"animation-trigger", false, "none", nullptr},
    {"app-region", true, "none", "none | drag | no-drag"},
    {"appearance", false, "none", "none | auto | base | base-select | menulist-button | textfield | searchfield | textarea | checkbox | radio | menulist | listbox | meter | progress-bar | button"},
    {"background-attachment", false, "scroll", "[scroll | fixed | local]#"},
    {"background-blend-mode", false, "normal", "[normal | multiply | screen | overlay | darken | lighten | color-dodge | color-burn | hard-light | soft-light | difference | exclusion | hue | saturation | color | luminosity]#"},
    {"baseline-shift", false, "0px", "sub | super | top | center | bottom | <length-percentage>"},
    {"baseline-source", false, "auto", "auto | first | last"},
    {"border-image-outset", false, "0", nullptr},
    {"border-image-repeat", false, "stretch", nullptr},
    {"border-image-slice", false, "100%", nullptr},
    {"border-image-source", false, "none", "none | <image>"},
    {"border-image-width", false, "1", nullptr},
    {"border-shape", false, "none", nullptr},
    {"box-decoration-break", false, "slice", "slice | clone"},
    {"break-after", false, "auto", "auto | avoid | always | all | avoid-page | page | left | right | recto | verso | avoid-column | column | avoid-region | region"},
    {"break-before", false, "auto", "auto | avoid | always | all | avoid-page | page | left | right | recto | verso | avoid-column | column | avoid-region | region"},
    {"break-inside", false, "auto", "auto | avoid | avoid-page | avoid-column | avoid-region"},
    {"buffered-rendering", false, "auto", "auto | dynamic | static"},
    {"caption-side", true, "top", "top | bottom"},
    {"caret-animation", true, "auto", "auto | manual"},
    {"caret-color", true, "auto", "auto | <color>"},
    {"caret-shape", true, "auto", "auto | bar | block | underscore"},
    {"clip", false, "auto", "auto | rect()"},
    {"clip-rule", true, "nonzero", "nonzero | evenodd"},
    {"color-interpolation", true, "srgb", "auto | srgb | linearrgb"},
    {"color-interpolation-filters", true, "linearrgb", "auto | srgb | linearrgb"},
    {"color-rendering", true, "auto", "auto | optimizespeed | optimizequality"},
    {"color-scheme", true, "normal", nullptr},
    {"column-height", false, "auto", "auto | <length [0,inf]>"},
    {"column-rule-break", false, "normal", "none | normal | intersection"},
    {"column-rule-inset-cap-end", false, "0px", "<length-percentage>"},
    {"column-rule-inset-cap-start", false, "0px", "<length-percentage>"},
    {"column-rule-inset-junction-end", false, "0px", "<length-percentage>"},
    {"column-rule-inset-junction-start", false, "0px", "<length-percentage>"},
    {"column-rule-visibility-items", false, "normal", "normal | all | around | between"},
    {"column-wrap", false, "auto", "auto | nowrap | wrap"},
    {"contain", false, "none", "none | strict | content | [size | inline-size] || layout || style || paint"},
    {"contain-intrinsic-height", false, "none", nullptr},
    {"contain-intrinsic-width", false, "none", nullptr},
    {"content-visibility", false, "visible", "visible | auto | hidden"},
    {"corner-bottom-left-shape", false, "superellipse(1)", "round | scoop | bevel | notch | square | squircle | superellipse()"},
    {"corner-bottom-right-shape", false, "superellipse(1)", "round | scoop | bevel | notch | square | squircle | superellipse()"},
    {"corner-top-left-shape", false, "superellipse(1)", "round | scoop | bevel | notch | square | squircle | superellipse()"},
    {"corner-top-right-shape", false, "superellipse(1)", "round | scoop | bevel | notch | square | squircle | superellipse()"},
    {"counter-increment", false, "none", "<counters>"},
    {"counter-reset", false, "none", "<counters>"},
    {"counter-set", false, "none", "<counters>"},
    {"cx", false, "0px", "<length-percentage>"},
    {"cy", false, "0px", "<length-percentage>"},
    {"d", false, "none", "none | path()"},
    {"dynamic-range-limit", true, "no-limit", "standard | no-limit | constrained | dynamic-range-limit-mix()"},
    {"empty-cells", true, "show", "show | hide"},
    {"field-sizing", false, "fixed", "fixed | content"},
    {"flex-line-count", false, "1", nullptr},
    {"flood-color", false, "rgb(0, 0, 0)", "<color>"},
    {"flood-opacity", false, "1", "<alpha>"},
    {"font-feature-settings", true, "normal", nullptr},
    {"font-kerning", true, "auto", "auto | normal | none"},
    {"font-language-override", true, "normal", "normal | <string>"},
    {"font-optical-sizing", true, "auto", "auto | none"},
    {"font-palette", true, "normal", "normal | light | dark | <dashed-ident>"},
    {"font-size-adjust", true, "none", nullptr},
    {"font-stretch", true, "100%", "normal | ultra-condensed | extra-condensed | condensed | semi-condensed | semi-expanded | expanded | extra-expanded | ultra-expanded | <percentage [0,inf]>"},
    {"font-synthesis-small-caps", true, "auto", "auto | none"},
    {"font-synthesis-style", true, "auto", "auto | none | oblique-only"},
    {"font-synthesis-weight", true, "auto", "auto | none"},
    {"font-variant-alternates", true, "normal", "normal | stylistic() || historical-forms || styleset() || character-variant() || swash() || ornaments() || annotation()"},
    {"font-variant-caps", true, "normal", "normal | small-caps | all-small-caps | petite-caps | all-petite-caps | unicase | titling-caps"},
    {"font-variant-east-asian", true, "normal", "normal | [jis78 | jis83 | jis90 | jis04 | simplified | traditional] || [full-width | proportional-width] || ruby"},
    {"font-variant-emoji", true, "normal", "normal | text | emoji | unicode"},
    {"font-variant-ligatures", true, "normal", "normal | none | [common-ligatures | no-common-ligatures] || [discretionary-ligatures | no-discretionary-ligatures] || [historical-ligatures | no-historical-ligatures] || [contextual | no-contextual]"},
    {"font-variant-numeric", true, "normal", "normal | [lining-nums | oldstyle-nums] || [proportional-nums | tabular-nums] || [diagonal-fractions | stacked-fractions] || ordinal || slashed-zero"},
    {"font-variant-position", true, "normal", "normal | sub | super"},
    {"font-variation-settings", true, "normal", nullptr},
    {"forced-color-adjust", true, "auto", "auto | none | preserve-parent-color"},
    {"frame-sizing", false, "auto", nullptr},
    {"grid-auto-columns", false, "auto", nullptr},
    {"grid-auto-flow", false, "row", nullptr},
    {"grid-auto-rows", false, "auto", nullptr},
    {"grid-column-end", false, "auto", nullptr},
    {"grid-column-start", false, "auto", nullptr},
    {"grid-row-end", false, "auto", nullptr},
    {"grid-row-start", false, "auto", nullptr},
    {"grid-template-areas", false, "none", nullptr},
    {"grid-template-columns", false, "none", nullptr},
    {"grid-template-rows", false, "none", nullptr},
    {"hyphenate-character", true, "auto", "auto | <string>"},
    {"hyphenate-limit-chars", true, "auto", nullptr},
    {"hyphens", true, "manual", "none | manual | auto"},
    {"image-orientation", true, "from-image", nullptr},
    {"image-rendering", true, "auto", "auto | smooth | high-quality | pixelated | crisp-edges | -webkit-optimize-contrast"},
    {"initial-letter", false, "normal", nullptr},
    {"interactivity", true, "auto", "auto | inert"},
    {"interest-delay-end", false, "normal", "normal | <time [0,inf]>"},
    {"interest-delay-start", false, "normal", "normal | <time [0,inf]>"},
    {"interpolate-size", true, "numeric-only", "numeric-only | allow-keywords"},
    {"justify-items", false, "normal", nullptr},
    {"justify-self", false, "auto", nullptr},
    {"lighting-color", false, "rgb(255, 255, 255)", "<color>"},
    {"line-break", true, "auto", "auto | loose | normal | strict | anywhere"},
    {"margin-trim", false, "none", "none | [block || inline] | [block-start || inline-start || block-end || inline-end]"},
    {"marker-end", true, "none", "none | <url>"},
    {"marker-mid", true, "none", "none | <url>"},
    {"marker-start", true, "none", "none | <url>"},
    {"mask-clip", false, "border-box", "[border-box | padding-box | content-box | fill-box | stroke-box | view-box | no-clip]#"},
    {"mask-composite", false, "add", "[add | subtract | intersect | exclude]#"},
    {"mask-mode", false, "match-source", "[alpha | luminance | match-source]#"},
    {"mask-origin", false, "border-box", "[border-box | padding-box | content-box | fill-box | stroke-box | view-box]#"},
    {"mask-repeat", false, "repeat", nullptr},
    {"mask-type", false, "luminance", "luminance | alpha"},
    {"math-depth", true, "0", "auto-add | <integer> | add()"},
    {"math-shift", true, "normal", "normal | compact"},
    {"math-style", true, "normal", "normal | compact"},
    {"object-view-box", false, "none", "none | inset() | rect() | xywh()"},
    {"offset-anchor", false, "auto", nullptr},
    {"offset-distance", false, "0px", "<length-percentage>"},
    {"offset-path", false, "none", nullptr},
    {"offset-position", false, "normal", nullptr},
    {"offset-rotate", false, "auto", nullptr},
    {"orphans", true, "2", "<integer [1,inf]>"},
    {"overflow-anchor", false, "auto", "auto | none"},
    {"overflow-clip-margin", false, "0px", nullptr},
    {"overlay", false, "none", "none | auto"},
    {"overscroll-behavior-x", false, "auto", "contain | none | auto"},
    {"overscroll-behavior-y", false, "auto", "contain | none | auto"},
    {"paint-order", true, "normal", nullptr},
    {"position-anchor", false, "normal", nullptr},
    {"position-area", false, "none", nullptr},
    {"position-try-fallbacks", false, "none", nullptr},
    {"position-try-order", false, "normal", "normal | most-width | most-height | most-block-size | most-inline-size"},
    {"position-visibility", false, "anchor-visible", "always | [anchors-valid || anchors-visible || no-overflow]"},
    {"print-color-adjust", true, "economy", "economy | exact"},
    {"quotes", true, "auto", nullptr},
    {"r", false, "0px", "<length-percentage [0,inf]>"},
    {"reading-flow", false, "normal", "normal | flex-visual | flex-flow | grid-rows | grid-columns | grid-order | source-order"},
    {"reading-order", false, "0", "<integer>"},
    {"resize", false, "none", "none | both | horizontal | vertical | block | inline"},
    {"row-rule-break", false, "normal", "none | normal | intersection"},
    {"row-rule-color", false, "currentcolor", "<color>"},
    {"row-rule-inset-cap-end", false, "0px", "<length-percentage>"},
    {"row-rule-inset-cap-start", false, "0px", "<length-percentage>"},
    {"row-rule-inset-junction-end", false, "0px", "<length-percentage>"},
    {"row-rule-inset-junction-start", false, "0px", "<length-percentage>"},
    {"row-rule-style", false, "none", "none | hidden | dotted | dashed | solid | double | groove | ridge | inset | outset"},
    {"row-rule-visibility-items", false, "normal", "normal | all | around | between"},
    {"row-rule-width", false, "3px", "<line-width>"},
    {"ruby-align", true, "space-around", "start | center | space-between | space-around"},
    {"ruby-overhang", true, "auto", "auto | none"},
    {"ruby-position", true, "over", nullptr},
    {"rule-overlap", false, "row-over-column", nullptr},
    {"rx", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"ry", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"scroll-axis-lock", false, "auto", nullptr},
    {"scroll-behavior", false, "auto", "auto | smooth"},
    {"scroll-initial-target", false, "none", "none | nearest"},
    {"scroll-margin-bottom", false, "0px", "<length>"},
    {"scroll-margin-left", false, "0px", "<length>"},
    {"scroll-margin-right", false, "0px", "<length>"},
    {"scroll-margin-top", false, "0px", "<length>"},
    {"scroll-marker-group", false, "none", nullptr},
    {"scroll-padding-bottom", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"scroll-padding-left", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"scroll-padding-right", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"scroll-padding-top", false, "auto", "auto | <length-percentage [0,inf]>"},
    {"scroll-snap-align", false, "none", nullptr},
    {"scroll-snap-stop", false, "normal", "normal | always"},
    {"scroll-snap-type", false, "none", nullptr},
    {"scroll-target-group", false, "none", "none | auto"},
    {"scroll-timeline-axis", false, "block", "[block | inline | x | y]#"},
    {"scroll-timeline-name", false, "none", "[none | <dashed-ident>]#"},
    {"scrollbar-color", true, "auto", nullptr},
    {"scrollbar-gutter", false, "auto", nullptr},
    {"scrollbar-width", false, "auto", "auto | thin | none"},
    {"shape-image-threshold", false, "0", "<alpha>"},
    {"shape-margin", false, "0px", "<length-percentage [0,inf]>"},
    {"shape-outside", false, "none", nullptr},
    {"shape-rendering", true, "auto", "auto | optimizespeed | crispedges | geometricprecision"},
    {"speak", true, "auto", "auto | never | always"},
    {"stop-color", false, "rgb(0, 0, 0)", "<color>"},
    {"stop-opacity", false, "1", "<alpha>"},
    {"stroke-dasharray", true, "none", nullptr},
    {"stroke-dashoffset", true, "0px", "<length-percentage> | <number>"},
    {"stroke-linecap", true, "butt", "butt | round | square"},
    {"stroke-linejoin", true, "miter", "miter | miter-clip | round | bevel | arcs"},
    {"stroke-miterlimit", true, "4", "<number [0,inf]>"},
    {"tab-size", true, "8", "<number [0,inf]> | <length [0,inf]>"},
    {"text-align-last", true, "auto", "auto | start | end | left | right | center | justify | match-parent"},
    {"text-autospace", true, "no-autospace", nullptr},
    {"text-box-edge", true, "auto", nullptr},
    {"text-box-trim", false, "none", "none | trim-start | trim-end | trim-both"},
    {"text-combine-upright", true, "none", nullptr},
    {"text-decoration-color", false, "currentcolor", "<color>"},
    {"text-decoration-inset", false, "0px", nullptr},
    {"text-decoration-skip-ink", true, "auto", "auto | none | all"},
    {"text-decoration-style", false, "solid", "solid | double | dotted | dashed | wavy"},
    {"text-decoration-thickness", false, "auto", "auto | from-font | <length-percentage>"},
    {"text-emphasis-color", true, "currentcolor", "<color>"},
    {"text-emphasis-position", true, "over", nullptr},
    {"text-emphasis-style", true, "none", nullptr},
    {"text-fit", false, "none", nullptr},
    {"text-justify", true, "auto", "auto | none | inter-word | inter-character | distribute"},
    {"text-orientation", true, "mixed", "mixed | upright | sideways | sideways-right"},
    {"text-rendering", true, "auto", "auto | optimizespeed | optimizelegibility | geometricprecision"},
    {"text-size-adjust", true, "auto", "auto | none | <percentage [0,inf]>"},
    {"text-spacing-trim", true, "normal", nullptr},
    {"text-underline-offset", true, "auto", "auto | <length-percentage>"},
    {"text-underline-position", true, "auto", "auto | from-font | [under || [left | right]]"},
    {"text-wrap-mode", true, "wrap", "wrap | nowrap"},
    {"text-wrap-style", true, "auto", "auto | balance | stable | pretty | avoid-orphans"},
    {"timeline-scope", false, "none", "none | all | <dashed-ident>#"},
    {"timeline-trigger-activation-range-end", false, "normal", nullptr},
    {"timeline-trigger-activation-range-start", false, "normal", nullptr},
    {"timeline-trigger-active-range-end", false, "auto", nullptr},
    {"timeline-trigger-active-range-start", false, "auto", nullptr},
    {"timeline-trigger-name", false, "none", nullptr},
    {"timeline-trigger-source", false, "auto", nullptr},
    {"touch-action", false, "auto", "auto | none | [[pan-x | pan-left | pan-right] || [pan-y | pan-up | pan-down] || pinch-zoom] | manipulation"},
    {"transition-behavior", false, "normal", "[normal | allow-discrete]#"},
    {"transition-delay", false, "0s", "<time>#"},
    {"transition-duration", false, "0s", "<time [0,inf]>#"},
    {"transition-property", false, "all", "none | [all | <custom-ident>]#"},
    {"transition-timing-function", false, "ease", nullptr},
    {"trigger-scope", false, "none", "none | all | <dashed-ident>#"},
    {"vector-effect", false, "none", "none | non-scaling-stroke | non-scaling-size | non-rotation | fixed-position"},
    {"view-timeline-axis", false, "block", "[block | inline | x | y]#"},
    {"view-timeline-inset", false, "auto", nullptr},
    {"view-timeline-name", false, "none", "[none | <dashed-ident>]#"},
    {"view-transition-class", false, "none", nullptr},
    {"view-transition-group", false, "normal", "normal | contain | nearest | <custom-ident>"},
    {"view-transition-name", false, "none", "none | auto | match-element | <custom-ident>"},
    {"view-transition-scope", false, "none", nullptr},
    {"white-space-collapse", true, "collapse", "collapse | discard | preserve | preserve-breaks | preserve-spaces | break-spaces"},
    {"widows", true, "2", "<integer [1,inf]>"},
    {"will-change", false, "auto", nullptr},
    {"window-drag", false, "none", nullptr},
    {"x", false, "0px", "<length-percentage>"},
    {"y", false, "0px", "<length-percentage>"},
    {"zoom", false, "1", "normal | <number [0,inf]> | <percentage [0,inf]>"},
};
const KeptValue* kept_value(std::string_view prop) {
    static const auto byName = [] {
        std::unordered_map<std::string_view, const KeptValue*> m;
        for (const KeptValue& k : kKeptValues) m[k.name] = &k;
        return m;
    }();
    auto it = byName.find(prop);
    return it == byName.end() ? nullptr : it->second;
}
// A kept property's value computed (CSS Cascade 4, 4.4), against the font size fs; false when it does not fit the
// property's grammar
bool kept_compute(const KeptValue& k, std::string_view value, float fs, std::string& out);

// The pieces of a grammar between its top-level | (or ||, with `doubleBar`)
std::vector<std::string_view> grammar_split(std::string_view g, bool doubleBar) {
    std::vector<std::string_view> out;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < g.size(); ++i) {
        char c = g[i];
        if (c == '[' || c == '<' || c == '(') ++depth;
        else if (c == ']' || c == '>' || c == ')') --depth;
        else if (c == '|' && depth == 0) {
            bool two = i + 1 < g.size() && g[i + 1] == '|';
            if (two == doubleBar) {
                out.push_back(trim(g.substr(start, i - start)));
                start = i + 1 + two;
            }
            i += two;
        }
    }
    out.push_back(trim(g.substr(start)));
    return out;
}
// One value against one term of a grammar: a keyword, a function by its name, or a type maybe with a range
bool grammar_term(std::string_view term, std::string_view value, float fs, std::string& out) {
    std::string v(trim(value)), l = lower(v);
    if (v.empty()) return false;
    if (term.front() != '<') {
        if (term.size() > 2 && term.substr(term.size() - 2) == "()") {
            std::string_view name = term.substr(0, term.size() - 1);  // ("path(")
            if (l.size() <= name.size() || l.compare(0, name.size(), name) != 0 || l.back() != ')') return false;
            out = std::string(name) + v.substr(name.size());
            return true;
        }
        out = l;
        return l == term;
    }
    size_t space = term.find(' ');
    std::string type(term.substr(1, (space == npos ? term.size() - 1 : space) - 1));
    float min = space == npos ? -INFINITY : (float)atof(std::string(term.substr(space + 2)).c_str());  // ("[0,inf]")
    float n;
    std::string_view unit;
    if (type == "alpha") {
        if (!parse_num(l, n, unit) || (!unit.empty() && unit != "%")) return false;
        out = number_text(std::clamp(unit.empty() ? n : n / 100, 0.f, 1.f));
        return true;
    }
    if (type == "line-width") {
        if (l == "thin" || l == "medium" || l == "thick") {
            out = l == "thin" ? "1px" : l == "medium" ? "3px" : "5px";
            return true;
        }
        type = "length";
        min = 0;
    }
    if (type == "dashed-ident") {
        out = v;
        return v.size() > 2 && v[0] == '-' && v[1] == '-' && v.find_first_of(" (),'\"") == npos;
    }
    SyntaxPart part{type};
    if (!type_compute(part, v, fs, out)) return false;
    if (parse_num(out, n, unit) && n < min) {
        if (l.find('(') == npos) return false;
        out = number_text(min) + std::string(unit);  // (a math function's result is clamped: CSS Values 4, 10.12)
    }
    return true;
}
// A value against a grammar: the first alternative it fits gives its computed value. Components that may come in any
// order are written in the grammar's (CSSOM 6.7.2: the canonical order).
bool grammar_compute(std::string_view g, std::string_view value, float fs, std::string& out) {
    auto component = [&](std::string_view c, std::string_view v, std::string& o) {
        char mult = c.back() == '#' || c.back() == '+' ? c.back() : 0;
        if (mult) c.remove_suffix(1);
        auto one = [&](std::string_view item, std::string& r) {
            return c.front() == '[' ? grammar_compute(c.substr(1, c.size() - 2), item, fs, r) : grammar_term(c, item, fs, r);
        };
        if (!mult) return one(v, o);
        std::vector<std::string> items;
        if (mult == '+') items = tokens(v);
        else
            for (auto item : split_top(v, ',')) items.emplace_back(trim(item));
        std::string joined, r;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!one(items[i], r)) return false;
            joined += (i ? (mult == '+' ? " " : ", ") : "") + r;
        }
        o = joined;
        return !items.empty();
    };
    for (std::string_view alt : grammar_split(g, false)) {
        auto parts = grammar_split(alt, true);
        if (parts.size() == 1) {
            if (component(alt, value, out)) return true;
            continue;
        }
        std::vector<std::string> got(parts.size());
        auto T = tokens(value);
        bool ok = !T.empty();
        std::string one;
        for (size_t t = 0; ok && t < T.size(); ++t) {
            ok = false;
            for (size_t i = 0; i < parts.size() && !ok; ++i)
                if (got[i].empty() && component(parts[i], T[t], one)) {
                    got[i] = one;
                    ok = true;
                }
        }
        if (!ok) continue;
        out.clear();
        for (auto& piece : got)
            if (!piece.empty()) out += (out.empty() ? "" : " ") + piece;
        return true;
    }
    return false;
}

// Sets (or, with no value, takes back to its initial value) a property kept for scripts. The map is shared with the
// parent's and the siblings', so it is copied, unless it stays as it is.
void set_kept(std::shared_ptr<const Style::Keywords>& slot, std::string_view name, const std::string* value) {
    auto it = slot ? slot->find(name) : Style::Keywords::const_iterator{};
    if (value ? slot && it != slot->end() && it->second == *value : !slot || it == slot->end()) return;
    auto m = slot ? std::make_shared<Style::Keywords>(*slot) : std::make_shared<Style::Keywords>();
    if (value) (*m)[std::string(name)] = *value;
    else if (auto it = m->find(name); it != m->end()) m->erase(it);
    slot = std::move(m);
}
// What a declaration of a kept property sets: its value computed, the parent's (inherit, and unset for an inherited
// property), or its initial value. `value` is in lower case when it is a CSS-wide keyword.
void keep_value(Style& s, const Style& parent, const KeptValue& k, const std::string& value) {
    std::string computed;
    const std::string* v = nullptr;
    if (value == "inherit" || (k.inherited && in(value, {"unset", "revert", "revert-layer"}))) {
        const auto& from = k.inherited ? parent.inheritedKw : parent.ownKw;
        if (from)
            if (auto it = from->find(k.name); it != from->end()) v = &it->second;
    } else if (!in(value, {"initial", "unset", "revert", "revert-layer"}) && value != k.initial) {  // (what shorthands mostly set)
        if (!kept_compute(k, value, s.fontSize, computed)) return;
        v = &computed;
    }
    set_kept(k.inherited ? s.inheritedKw : s.ownKw, k.name, v);
}
// The kept longhands a shorthand sets and their values (CSS Cascade 4, 3: those it leaves out, their initial values);
// false when the value does not fit the shorthand, or the shorthand sets no kept longhand
bool kept_longhands(std::string_view prop, const std::string& value, std::vector<std::pair<const KeptValue*, std::string>>& out);

// Whether a value fits its property's grammar, for the properties checked here; the others' values are taken as they
// come, each parser keeping what it understands. The value is trimmed, in lower case, with var() substituted and no
// CSS-wide keyword. Style sheets, style attributes, CSS.supports() and script setters all ask this.
bool value_valid(std::string_view prop, const std::string& v) {
    if (const KeptValue* k = kept_value(prop)) {
        std::string computed;
        return kept_compute(*k, v, 16, computed);
    }
    if (in(prop, {"white-space", "text-wrap", "font-variant", "contain-intrinsic-size"})) {
        std::vector<std::pair<const KeptValue*, std::string>> longhands;
        return kept_longhands(prop, v, longhands);
    }
    // <length-percentage>, or not negative: a negative length is invalid there, while a math function's result is
    // clamped (CSS Values 4, 10.12)
    auto length = [&](bool negative) {
        Len l;
        if (!parse_len(v, 16, l, false) || (l.u != Len::Px && l.u != Len::Pct)) return false;
        return negative || l.v >= 0 || v.find('(') != npos;
    };
    bool sizing = in(v, {"min-content", "max-content", "fit-content"});  // (CSS Sizing 3, 3.1)
    if (in(prop, {"width", "height", "min-width", "min-height", "inline-size", "block-size", "min-inline-size", "min-block-size"}))
        return v == "auto" || sizing || length(false);
    if (in(prop, {"max-width", "max-height", "max-inline-size", "max-block-size"})) return v == "none" || sizing || length(false);
    if (prop == "flex-basis") return v == "auto" || v == "content" || sizing || length(false);  // (Flexbox 7.3.3)
    if (in(prop, {"padding-top", "padding-right", "padding-bottom", "padding-left", "padding-inline-start", "padding-inline-end",
                  "padding-block-start", "padding-block-end"}))
        return length(false);
    if (in(prop, {"margin-top", "margin-right", "margin-bottom", "margin-left", "margin-inline-start", "margin-inline-end",
                  "margin-block-start", "margin-block-end", "top", "right", "bottom", "left", "inset-inline-start", "inset-inline-end",
                  "inset-block-start", "inset-block-end"}))
        return v == "auto" || length(true);
    if (prop == "row-gap" || prop == "column-gap") return v == "normal" || length(false);  // (CSS Box Alignment 3, 8.1)
    if (int corner = radius_corner(prop); corner != -2) {
        Radii r;
        return corner == -1 ? parse_border_radius(v, 16, r, prop[0] == '-') : parse_corner_radius(v, 16, r.x[0], r.y[0]);
    }
    if (in(prop, {"border-start-start-radius", "border-start-end-radius", "border-end-start-radius", "border-end-end-radius"})) {
        Len x, y;
        return parse_corner_radius(v, 16, x, y);
    }
    // CSS Transforms 1 and 2 (with the Compatibility Standard's -webkit- forms)
    if (prop == "transform" || prop == "-webkit-transform") {
        TransformList list;
        return v == "none" || parse_transform(v, 16, list);
    }
    if (prop == "translate" || prop == "rotate" || prop == "scale") {
        TransformFn f;
        return v == "none" || parse_individual_transform(prop, tokens(v), 16, f);
    }
    if (prop == "transform-origin" || prop == "-webkit-transform-origin") {
        Len x, y;
        float z;
        return parse_transform_origin(tokens(v), 16, x, y, z);
    }
    if (prop == "perspective" || prop == "-webkit-perspective") {  // none | <length [0,inf]>
        float depth;
        return v == "none" || (length_arg(v, 16, depth) && (depth >= 0 || v.find('(') != npos));
    }
    if (prop == "perspective-origin" || prop == "-webkit-perspective-origin") {
        Len x, y;
        return parse_position(tokens(v), 16, x, y);
    }
    Color c;
    if (prop == "color" || prop == "background-color" ||
        in(prop, {"border-top-color", "border-right-color", "border-bottom-color", "border-left-color", "column-rule-color"}))
        return v == "currentcolor" || parse_color(v, c);
    if (prop == "border-color") {  // one to four colours
        auto parts = tokens(v);
        if (parts.empty() || parts.size() > 4) return false;
        for (auto& part : parts)
            if (part != "currentcolor" && !parse_color(part, c)) return false;
        return true;
    }
    if (prop == "display") {
        Display d;
        return parse_display(v, d);
    }
    if (prop == "position") return in(v, {"static", "relative", "absolute", "fixed", "sticky"});
    if (prop == "filter" || prop == "-webkit-filter" || prop == "backdrop-filter") {
        std::shared_ptr<const FilterOps> list;
        return parse_filter(v, 16, list);
    }
    // the properties that take one keyword of a list (each property's own specification)
    static const struct {
        const char* prop;
        std::initializer_list<const char*> keywords;
    } keywordProps[] = {
        {"visibility", {"visible", "hidden", "collapse"}},
        {"float", {"left", "right", "none", "inline-start", "inline-end"}},
        {"clear", {"none", "left", "right", "both", "inline-start", "inline-end"}},
        {"box-sizing", {"content-box", "border-box"}},
        {"overflow-x", {"visible", "hidden", "clip", "scroll", "auto", "overlay"}},  // (overlay: a legacy alias of auto)
        {"overflow-y", {"visible", "hidden", "clip", "scroll", "auto", "overlay"}},
        {"flex-direction", {"row", "row-reverse", "column", "column-reverse"}},
        {"flex-wrap", {"nowrap", "wrap", "wrap-reverse"}},
        {"text-transform", {"none", "capitalize", "uppercase", "lowercase"}},
        {"direction", {"ltr", "rtl"}},
        {"unicode-bidi", {"normal", "embed", "isolate", "bidi-override", "isolate-override", "plaintext"}},
        {"text-anchor", {"start", "middle", "end"}},
        {"dominant-baseline", {"auto", "text-bottom", "alphabetic", "ideographic", "middle", "central", "mathematical", "hanging", "text-top"}},
        {"table-layout", {"auto", "fixed"}},
        {"border-collapse", {"separate", "collapse"}},
        {"list-style-position", {"inside", "outside"}},
        {"isolation", {"auto", "isolate"}},
        {"transform-style", {"flat", "preserve-3d"}},
        {"-webkit-transform-style", {"flat", "preserve-3d"}},
        {"backface-visibility", {"visible", "hidden"}},
        {"-webkit-backface-visibility", {"visible", "hidden"}},
        {"transform-box", {"content-box", "border-box", "fill-box", "stroke-box", "view-box"}},
        {"user-select", {"auto", "text", "none", "contain", "all"}},
        // (the -webkit- forms are what HTML's rendering of align and <center> uses)
        {"text-align", {"start", "end", "left", "right", "center", "justify", "-webkit-left", "-webkit-right", "-webkit-center"}},
        // (with SVG 1.1's values, which CSS Writing Modes 4, appendix C, keeps)
        {"writing-mode", {"horizontal-tb", "vertical-rl", "vertical-lr", "sideways-rl", "sideways-lr", "lr", "lr-tb", "rl", "rl-tb", "tb", "tb-rl"}},
        {"container-type", {"normal", "size", "inline-size"}},
        {"mix-blend-mode", {"normal", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light",
                            "soft-light", "difference", "exclusion", "hue", "saturation", "color", "luminosity", "plus-lighter"}},
        {"pointer-events", {"auto", "none", "visiblepainted", "visiblefill", "visiblestroke", "visible", "painted", "fill", "stroke", "all",
                            "bounding-box"}},
        {"text-overflow", {"clip", "ellipsis"}},
        {"word-break", {"normal", "break-all", "keep-all", "break-word", "auto-phrase"}},
        {"overflow-wrap", {"normal", "break-word", "anywhere"}},
        {"word-wrap", {"normal", "break-word", "anywhere"}},
        {"object-fit", {"fill", "contain", "cover", "none", "scale-down"}},
        {"outline-style", {"auto", "none", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset"}},
    };
    for (const auto& k : keywordProps)
        if (prop == k.prop) return std::find_if(k.keywords.begin(), k.keywords.end(), [&](const char* w) { return v == w; }) != k.keywords.end();
    if (prop == "overflow") {  // one or two of overflow-x's
        auto parts = tokens(v);
        return !parts.empty() && parts.size() <= 2 && value_valid("overflow-x", parts[0]) && value_valid("overflow-y", parts.back());
    }
    float n;
    std::string_view u;
    bool number = parse_num(v, n, u) && u.empty(), integer = number && v.find_first_of(".eE") == npos;
    if (prop == "opacity") return parse_num(v, n, u) && (u.empty() || u == "%");  // (clamped when computed)
    if (prop == "z-index") return v == "auto" || integer;
    if (prop == "order") return integer;
    if (prop == "flex-grow" || prop == "flex-shrink") return number && n >= 0;
    if (prop == "font-weight") return in(v, {"normal", "bold", "bolder", "lighter"}) || (number && n >= 1 && n <= 1000);
    if (prop == "font-style") {  // normal | italic | oblique <angle [-90deg,90deg]>?
        if (in(v, {"normal", "italic", "oblique"})) return true;
        double rad;
        return v.rfind("oblique ", 0) == 0 && parse_angle(trim(std::string_view(v).substr(8)), rad) && std::fabs(rad) <= 3.14159265358979323846 / 2 + 1e-9;
    }
    if (prop == "line-height") return v == "normal" || (number && n >= 0) || length(false);
    auto pxLength = [&](const std::string& part, bool negative) {  // a <length>, no percentage
        Len l;
        return parse_len(part, 16, l, false) && l.u == Len::Px && (negative || l.v >= 0 || part.find('(') != npos);
    };
    if (prop == "letter-spacing") return v == "normal" || length(true);
    if (prop == "word-spacing") return v == "normal" || pxLength(v, true);
    if (prop == "outline-offset") return pxLength(v, true);
    if (prop == "outline-width") return in(v, {"thin", "medium", "thick"}) || pxLength(v, false);
    if (prop == "outline-color") return v == "auto" || v == "currentcolor" || parse_color(v, c);
    if (prop == "outline") {  // its style, width and colour, each at most once, in any order
        bool style = false, width = false, colour = false;
        for (auto& part : tokens(v)) {
            bool* seen = value_valid("outline-style", part) ? &style : value_valid("outline-width", part) ? &width
                         : value_valid("outline-color", part) ? &colour : nullptr;
            if (!seen || *seen) return false;
            *seen = true;
        }
        return style || width || colour;
    }
    if (prop == "-webkit-border-horizontal-spacing" || prop == "-webkit-border-vertical-spacing") return pxLength(v, false);
    if (prop == "border-spacing") {  // one or two lengths, not negative
        auto parts = tokens(v);
        return !parts.empty() && parts.size() <= 2 && pxLength(parts[0], false) && pxLength(parts.back(), false);
    }
    if (prop == "text-indent") {  // <length-percentage> && hanging? && each-line?
        bool len = false, hanging = false, eachLine = false;
        for (auto& part : tokens(v)) {
            Len l;
            bool* seen = part == "hanging" ? &hanging : part == "each-line" ? &eachLine
                         : (parse_len(part, 16, l, false) && (l.u == Len::Px || l.u == Len::Pct)) ? &len : nullptr;
            if (!seen || *seen) return false;
            *seen = true;
        }
        return len;
    }
    if (prop == "aspect-ratio") {  // auto || <ratio>: a number not negative, and another after a slash
        std::string ratio;
        bool autoSeen = false;
        for (auto& part : tokens(v)) {
            if (part == "auto" && !autoSeen && (ratio.empty() || ratio.back() != '/')) autoSeen = true;
            else ratio += part;
        }
        if (ratio.empty()) return autoSeen;
        size_t slash = ratio.find('/');
        auto positive = [&](const std::string& s) { return parse_num(s, n, u) && u.empty() && n >= 0; };
        return slash == npos ? positive(ratio) : positive(ratio.substr(0, slash)) && positive(ratio.substr(slash + 1));
    }
    if (prop == "box-shadow" || prop == "text-shadow") {
        std::shared_ptr<const Shadows> list;
        return parse_shadows(v, 16, prop == "box-shadow", list);
    }
    // container-name: none | <custom-ident>+, not none, and, not or or; container: <container-name> [/ <container-type>]?
    auto ident = [](const std::string& s) {
        return !s.empty() && (isalpha((unsigned char)s[0]) || s[0] == '_' || (s[0] == '-' && s.size() > 1 && !isdigit((unsigned char)s[1]))) &&
               s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos;
    };
    if (prop == "container-name") {
        if (v == "none") return true;
        auto parts = tokens(v);
        for (auto& part : parts)
            if (!ident(part) || in(part, {"none", "and", "not", "or", "default"})) return false;
        return !parts.empty();
    }
    if (prop == "container") {
        size_t slash = v.find('/');
        std::string name(trim(std::string_view(v).substr(0, slash)));
        return value_valid("container-name", name) && (slash == npos || value_valid("container-type", std::string(trim(std::string_view(v).substr(slash + 1)))));
    }
    if (prop == "cursor") {  // [<url> [<x> <y>]?,]* <keyword> (CSS UI 4, 6.1)
        auto images = split_top(v, ',');
        for (size_t i = 0; i + 1 < images.size(); ++i) {
            auto parts = tokens(images[i]);
            if ((parts.size() != 1 && parts.size() != 3) || parts[0].rfind("url(", 0) != 0 || parts[0].back() != ')') return false;
            for (size_t k = 1; k < parts.size(); ++k)
                if (!parse_num(parts[k], n, u) || !u.empty()) return false;
        }
        return in(std::string(trim(images.back())),
                  {"auto", "default", "none", "context-menu", "help", "pointer", "progress", "wait", "cell", "crosshair", "text", "vertical-text",
                   "alias", "copy", "move", "no-drop", "not-allowed", "grab", "grabbing", "e-resize", "n-resize", "ne-resize", "nw-resize",
                   "s-resize", "se-resize", "sw-resize", "w-resize", "ew-resize", "ns-resize", "nesw-resize", "nwse-resize", "col-resize",
                   "row-resize", "all-scroll", "zoom-in", "zoom-out"});
    }
    return true;
}

// ---- @supports (CSS Conditional 3, section 2; selector() from Conditional 4)
// Whether this engine takes a declaration: a property it knows, with a value of the kind the property takes
bool supports_declaration(std::string_view decl) {
    size_t colon = decl.find(':');
    if (colon == npos) return false;
    std::string prop = lower(trim(decl.substr(0, colon)));
    std::string value = lower(trim(decl.substr(colon + 1)));
    if (value.empty() || contains(value, "!important")) return false;
    if (prop.size() > 2 && prop[0] == '-' && prop[1] == '-') return true;  // a custom property takes anything
    static const char* const known[] = {
        "align-content", "align-items", "align-self", "animation", "animation-name", "background", "background-attachment",
        "background-clip", "background-color", "background-image", "background-origin", "background-position",
        "background-repeat", "background-size", "block-size", "border", "border-bottom", "border-bottom-color",
        "border-bottom-style", "border-bottom-width", "border-color", "border-left", "border-left-color", "border-left-style",
        "border-left-width", "border-radius", "border-right", "border-right-color", "border-right-style", "border-right-width",
        "border-style", "border-top", "border-top-color", "border-top-style", "border-top-width", "border-width", "bottom",
        "box-sizing", "clear", "clip-path", "color", "column-count", "column-fill", "column-gap", "column-rule", "column-rule-color",
        "column-rule-style", "column-rule-width", "column-span", "column-width", "columns", "content", "counter-increment", "counter-reset",
        "counter-set", "display", "fill", "fill-opacity", "fill-rule", "flex", "flex-basis", "flex-direction", "flex-flow",
        "flex-grow", "flex-shrink", "flex-wrap", "float", "font", "font-family", "font-size", "font-style", "font-weight", "gap",
        "grid", "grid-area", "grid-auto-columns", "grid-auto-flow", "grid-auto-rows", "grid-column", "grid-column-end",
        "grid-column-start", "grid-row", "grid-row-end", "grid-row-start", "grid-template", "grid-template-areas",
        "grid-template-columns", "grid-template-rows", "height", "inline-size", "inset", "justify-content", "justify-items",
        "justify-self", "left", "line-height", "list-style", "list-style-image", "list-style-type", "margin", "margin-bottom", "margin-left",
        "margin-right", "margin-top", "mask", "mask-image", "mask-size", "mask-position", "mask-repeat", "mask-origin", "mask-clip",
        "-webkit-mask", "-webkit-mask-image", "-webkit-mask-size", "-webkit-mask-position", "-webkit-mask-repeat", "max-height", "max-width", "min-height", "min-width", "opacity",
        "overflow", "overflow-x", "overflow-y", "padding", "padding-bottom", "padding-left", "padding-right", "padding-top",
        "place-content", "place-items", "place-self", "position", "right", "row-gap", "stroke", "stroke-opacity",
        "stroke-width", "text-align", "text-decoration", "text-decoration-line", "text-transform", "text-wrap", "top",
        "transform", "transform-origin", "vertical-align", "visibility", "white-space", "width", "z-index", "pointer-events",
        // CSS Transforms 1 and 2, and the Compatibility Standard's -webkit- forms
        "translate", "rotate", "scale", "perspective", "perspective-origin", "transform-style", "backface-visibility", "transform-box",
        "-webkit-transform", "-webkit-transform-origin", "-webkit-perspective", "-webkit-perspective-origin", "-webkit-transform-style",
        "-webkit-backface-visibility",
        // CSS Logical Properties 1
        "margin-inline", "margin-inline-start", "margin-inline-end", "margin-block", "margin-block-start", "margin-block-end",
        "padding-inline", "padding-inline-start", "padding-inline-end", "padding-block", "padding-block-start", "padding-block-end",
        "inset-inline", "inset-inline-start", "inset-inline-end", "inset-block", "inset-block-start", "inset-block-end",
        "border-inline", "border-inline-start", "border-inline-end", "border-block", "border-block-start", "border-block-end",
        "min-inline-size", "max-inline-size", "min-block-size", "max-block-size",
        "border-start-start-radius", "border-start-end-radius", "border-end-start-radius", "border-end-end-radius",
        // CSS Backgrounds 3, and the -webkit- aliases of border-radius (the Compatibility Standard)
        "border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius",
        "-webkit-border-radius", "-webkit-border-top-left-radius", "-webkit-border-top-right-radius",
        "-webkit-border-bottom-right-radius", "-webkit-border-bottom-left-radius",
        // the Compatibility Standard's -webkit-box mappings, and CSS Overflow 4's legacy line clamp
        "-webkit-box-orient", "-webkit-box-align", "-webkit-box-pack", "-webkit-box-flex", "-webkit-line-clamp",
        "filter", "-webkit-filter", "backdrop-filter",
        // and the others this engine applies
        "animation-delay", "animation-direction", "animation-duration", "animation-fill-mode", "animation-iteration-count",
        "animation-play-state", "animation-timing-function", "transition", "transition-delay", "transition-duration",
        "transition-property", "transition-timing-function", "aspect-ratio", "border-spacing", "border-collapse", "box-shadow",
        "text-shadow", "container", "container-type", "container-name", "grid-gap", "grid-row-gap", "grid-column-gap",
        "letter-spacing", "word-spacing", "text-indent", "text-overflow", "overflow-wrap", "word-wrap", "word-break",
        "object-fit", "object-position", "outline", "outline-color", "outline-offset", "outline-style", "outline-width",
        "list-style-position", "order", "cursor"};
    bool isKnown = false;
    for (const char* k : known) isKnown = isKnown || prop == k;
    if (!isKnown) return false;
    if (contains(value, "var(")) return true;
    if (in(value, {"inherit", "initial", "unset", "revert", "revert-layer"})) return true;
    return value_valid(prop, value);
}
bool supports_condition(std::string_view v);
bool supports_in_parens(std::string_view v) {
    v = trim(v);
    std::string l = lower(v);
    if (istarts(l, "selector(") && l.back() == ')') {
        Selector sel;
        if (!parse_selector(trim(v.substr(9, v.size() - 10)), sel)) return false;
        for (auto& part : sel.parts)
            if (part.never) return false;
        return true;
    }
    if (v.size() < 2 || v[0] != '(' || v.back() != ')') return false;  // font-tech(), font-format() and the unknown
    std::string_view inner = trim(v.substr(1, v.size() - 2));
    if (!inner.empty() && (inner[0] == '(' || istarts(lower(inner), "not ") || istarts(lower(inner), "selector(")))
        return supports_condition(inner);
    return supports_declaration(inner);
}
// not <in-parens> | <in-parens> [and <in-parens>]* | <in-parens> [or <in-parens>]*
bool supports_condition(std::string_view v) {
    v = trim(v);
    if (istarts(lower(v), "not ") || istarts(lower(v), "not(")) return !supports_in_parens(v.substr(3));
    std::vector<std::string_view> terms;
    std::vector<std::string> ops;
    size_t i = 0, start = 0;
    int depth = 0;
    while (i < v.size()) {
        char c = v[i];
        if (c == '(') ++depth;
        else if (c == ')') --depth;
        else if (depth == 0 && isws(c)) {
            size_t j = i;
            while (j < v.size() && isws(v[j])) ++j;
            size_t k = j;
            while (k < v.size() && isalpha((unsigned char)v[k])) ++k;
            std::string word = lower(v.substr(j, k - j));
            if ((word == "and" || word == "or") && k < v.size() && (isws(v[k]) || v[k] == '(')) {
                terms.push_back(v.substr(start, i - start));
                ops.push_back(word);
                start = i = k;
                continue;
            }
        }
        ++i;
    }
    terms.push_back(v.substr(start));
    for (size_t k = 1; k < ops.size(); ++k)
        if (ops[k] != ops[0]) return false;  // and and or may not be mixed without parentheses
    bool any = ops.empty() || ops[0] == "and";
    for (auto& t : terms) {
        bool r = supports_in_parens(t);
        if (ops.empty() || ops[0] == "and") any = any && r;
        else any = any || r;
    }
    return any;
}

// The index of a layer in the sheet's list, which it joins the first time it is named
int sheet_layer(Sheet& sh, const std::string& name) {
    if (name.empty()) return -1;
    for (size_t i = 0; i < sh.layers.size(); ++i)
        if (sh.layers[i] == name) return (int)i;
    sh.layers.push_back(name);
    return (int)sh.layers.size() - 1;
}
// @layer's name inside the layer `outer`: dotted names are relative to it, and a block without a name is a layer
// of its own that no other rule can name
std::string layer_name(const std::string& outer, std::string_view name) {
    static int anonymous = 0;
    std::string n(trim(name));
    if (n.empty()) n = "\x01" + std::to_string(++anonymous);
    return outer.empty() ? n : outer + "." + n;
}
bool parse_url_token(std::string_view t, std::string& out);
int parse_media(std::string_view prelude, Sheet& sh);
// @import url [layer | layer(name)]? [supports(...)]? <media-query-list>? (CSS Cascade 5, 2)
void parse_import(std::string_view v, Sheet& sh) {
    auto T = tokens(v);
    if (T.empty()) return;
    SheetImport im;
    if (T[0].size() >= 2 && (T[0][0] == '"' || T[0][0] == '\'')) im.url = T[0].substr(1, T[0].size() - 2);
    else if (!parse_url_token(T[0], im.url)) return;
    size_t i = 1;
    if (i < T.size() && (lower(T[i]) == "layer" || istarts(lower(T[i]), "layer("))) {
        std::string l = T[i];
        im.layer = sheet_layer(sh, layer_name({}, l.size() > 6 ? std::string_view(l).substr(6, l.size() - 7) : std::string_view()));
        ++i;
    }
    if (i < T.size() && istarts(lower(T[i]), "supports(")) {
        std::string c = T[i].substr(9, T[i].size() - 10);
        if (!supports_condition(c.find(':') != std::string::npos && c[0] != '(' ? "(" + c + ")" : c)) return;
        ++i;
    }
    std::string mediaText;
    for (; i < T.size(); ++i) mediaText += T[i] + " ";
    if (!trim(mediaText).empty()) im.media = parse_media(mediaText, sh);
    sh.imports.push_back(std::move(im));
}

// @font-face (CSS Fonts 4, 4.1-4.5): font-family and src; the rest is left to the font files themselves
void parse_font_face(std::string_view body, Sheet& sh) {
    FontFace face;
    for (auto& d : parse_decls(body)) {
        if (d.prop == "font-family") {
            std::string f(trim(d.val));
            if (f.size() >= 2 && (f[0] == '"' || f[0] == '\'')) f = f.substr(1, f.size() - 2);
            face.family = f;
        } else if (d.prop == "unicode-range") {
            face.unicodeRange = lower(trim(d.val));
        } else if (d.prop == "src") {
            for (auto part : split_top(d.val, ',')) {
                std::string spaced;  // url(a)format(b) is two tokens
                for (size_t k = 0; k < part.size(); ++k) {
                    spaced += part[k];
                    if (part[k] == ')' && k + 1 < part.size() && !isws(part[k + 1])) spaced += ' ';
                }
                auto T = tokens(trim(spaced));
                if (T.empty()) continue;
                std::string url, format;
                if (istarts(lower(T[0]), "local(")) {
                    std::string n = T[0].substr(6, T[0].size() - 7);
                    if (n.size() >= 2 && (n[0] == '"' || n[0] == '\'')) n = n.substr(1, n.size() - 2);
                    face.src.push_back({"local:" + n, ""});
                    continue;
                }
                if (!parse_url_token(T[0], url)) continue;
                for (size_t k = 1; k < T.size(); ++k)
                    if (istarts(lower(T[k]), "format(")) {
                        format = lower(T[k].substr(7, T[k].size() - 8));
                        if (format.size() >= 2 && (format[0] == '"' || format[0] == '\'')) format = format.substr(1, format.size() - 2);
                        format = format.substr(0, format.find(' '));  // "woff2 supports variations": the format is the first word
                    }
                face.src.push_back({url, format});
            }
        }
    }
    if (!face.family.empty() && !face.src.empty()) sh.fontFaces.push_back(std::move(face));
}

// @keyframes (CSS Animations 1, 3.1): the opacity, transform and timing function of each keyframe selector
void parse_keyframes(std::string_view prelude, std::string_view body, Sheet& sh) {
    std::string name(trim(prelude));
    if (name.size() >= 2 && (name[0] == '"' || name[0] == '\'')) name = name.substr(1, name.size() - 2);
    if (name.empty()) return;
    auto kf = std::make_shared<Keyframes>();
    size_t i = 0;
    while (i < body.size()) {
        size_t open = body.find('{', i);
        if (open == npos) break;
        size_t close = block_end(body, open);
        if (close == npos) close = body.size();
        std::string_view selectors = trim(body.substr(i, open - i));
        auto decls = parse_decls(body.substr(open + 1, close - open - 1));
        i = close + 1;
        for (auto sel : split_top(selectors, ',')) {
            std::string l = lower(trim(sel));
            float offset;
            std::string_view u;
            if (l == "from") offset = 0;
            else if (l == "to") offset = 1;
            else if (parse_num(l, offset, u) && u == "%") offset /= 100;
            else continue;
            if (offset < 0 || offset > 1) continue;
            Keyframe* f = nullptr;  // keyframes of the same offset merge, the later winning
            for (auto& k : kf->frames)
                if (k.offset == offset) f = &k;
            if (!f) {
                kf->frames.push_back(Keyframe{});
                f = &kf->frames.back();
                f->offset = offset;
            }
            for (auto& d : decls) {
                std::string v = lower(trim(d.val));
                if (d.prop == "opacity") {
                    float n;
                    std::string_view unit;
                    if (parse_num(v, n, unit)) f->opacity = std::clamp(unit == "%" ? n / 100 : n, 0.f, 1.f), f->hasOpacity = true;
                } else if (d.prop == "transform" || d.prop == "-webkit-transform") {
                    TransformList list;
                    if (v == "none") f->transform = nullptr, f->hasTransform = true;
                    else if (parse_transform(v, 16, list)) f->transform = std::make_shared<const TransformList>(std::move(list)), f->hasTransform = true;
                } else if (d.prop == "animation-timing-function") {
                    f->hasTiming = parse_timing(v, f->timing);
                } else if (!d.important && !istarts(d.prop, "animation")) {  // (!important and animation-* are ignored there)
                    std::erase_if(f->others, [&](const auto& o) { return o.first == d.prop; });
                    f->others.push_back({d.prop, std::string(trim(d.val))});
                }
            }
        }
    }
    std::stable_sort(kf->frames.begin(), kf->frames.end(), [](const Keyframe& a, const Keyframe& b) { return a.offset < b.offset; });
    for (auto& f : kf->frames) {
        kf->opacity = kf->opacity || f.hasOpacity;
        kf->transform = kf->transform || f.hasTransform;
        kf->others = kf->others || !f.others.empty();
    }
    sh.keyframes.push_back({name, std::move(kf)});
}

// ---- CSS Nesting 1: a rule inside a rule. The nested selector is taken relative to the parent: & stands for the
// parent's elements, and a selector without & is a descendant of them. & becomes :is(parent) unless the parent's
// text can stand in for it unchanged: a single compound selector, or a single selector at the start.
std::string nest_selector(std::string_view parent, std::string_view child) {
    auto parents = split_top(parent, ',');
    std::string list = std::string(trim(parent));
    bool single = parents.size() == 1;
    bool compound = single;
    int depth = 0;
    for (char c : list) {
        if (c == '(' || c == '[') ++depth;
        else if (c == ')' || c == ']') --depth;
        else if (depth == 0 && (isws(c) || c == '>' || c == '+' || c == '~')) compound = false;
    }
    std::string out;
    for (auto part : split_top(child, ',')) {
        std::string_view p = trim(part);
        std::string one;
        if (p.find('&') == npos) {
            one = (single ? list : ":is(" + list + ")") + " " + std::string(p);
        } else {
            for (size_t i = 0; i < p.size(); ++i) {
                if (p[i] != '&') {
                    one += p[i];
                    continue;
                }
                bool leading = trim(std::string_view(one)).empty();
                one += single && (compound || leading) ? list : ":is(" + list + ")";
            }
        }
        if (!out.empty()) out += ", ";
        out += one;
    }
    return out;
}

void parse_block(std::string_view s, int media, Sheet& sh, int depth, const std::string& layer = {});
// A style rule, with the rules nested in it (CSS Nesting 1, section 2)
thread_local std::shared_ptr<const ContainerQuery> t_container;  // the @container conditions of what is being parsed
// "@container name (width > 400px)": the name, when one comes before the condition, and the condition
std::shared_ptr<const ContainerQuery> container_query(std::string_view prelude) {
    auto q = std::make_shared<ContainerQuery>();
    std::string_view p = trim(prelude);
    size_t i = 0;
    while (i < p.size() && p[i] != '(' && !isws(p[i])) ++i;
    std::string first = lower(p.substr(0, i));
    if (!first.empty() && first != "not" && first != "style" && first != "scroll-state") {
        q->name = std::string(p.substr(0, i));
        p = trim(p.substr(i));
    }
    q->condition = std::string(p);
    q->outer = t_container;
    return q;
}
// @scope's prelude: [(<scope-start>)]? [to (<scope-end>)]?, each a selector list; null when it does not parse
thread_local std::shared_ptr<const ScopeRule> t_scope;  // the @scope of what is being parsed
std::shared_ptr<const ScopeRule> parse_scope(std::string_view prelude) {
    auto sc = std::make_shared<ScopeRule>();
    sc->outer = t_scope;
    std::string_view rest = trim(prelude);
    auto list = [&](std::vector<Selector>& out) {  // a parenthesized selector list at the start of rest
        if (rest.empty() || rest[0] != '(') return false;
        size_t close = 0;  // (the parenthesis that closes it)
        for (int depth = 0; close < rest.size(); ++close) {
            if (rest[close] == '(') ++depth;
            else if (rest[close] == ')' && --depth == 0) break;
        }
        if (close >= rest.size()) return false;
        for (auto part : split_top(rest.substr(1, close - 1), ',')) {
            Selector x;
            if (!parse_selector(trim(part), x)) return false;
            out.push_back(std::move(x));
        }
        rest = trim(rest.substr(close + 1));
        return !out.empty();
    };
    if (!rest.empty() && rest[0] == '(' && !list(sc->start)) return nullptr;
    if (!rest.empty()) {
        if (rest.size() < 2 || lower(rest.substr(0, 2)) != "to") return nullptr;
        rest = trim(rest.substr(2));
        if (!list(sc->end) || !rest.empty()) return nullptr;
    }
    return sc;
}
struct ScopeParse {  // (while an @scope's block is parsed)
    std::shared_ptr<const ScopeRule> saved = t_scope;
    explicit ScopeParse(std::shared_ptr<const ScopeRule> sc) { t_scope = std::move(sc); }
    ~ScopeParse() { t_scope = saved; }
};
// A selector list at the top of an @scope block: one that starts with a combinator is relative to :scope, and & is
// :where(:scope) (2.5.2)
std::string scoped_selectors(std::string_view list) {
    std::string out;
    for (auto part : split_top(list, ',')) {
        std::string s(trim(part));
        if (!s.empty() && (s[0] == '>' || s[0] == '+' || s[0] == '~')) s = ":scope " + s;
        std::string replaced;
        for (char ch : s) replaced += ch == '&' ? std::string(":where(:scope)") : std::string(1, ch);
        out += (out.empty() ? "" : ", ") + replaced;
    }
    return out;
}
struct ContainerScope {
    std::shared_ptr<const ContainerQuery> saved = t_container;
    explicit ContainerScope(std::string_view prelude) { t_container = container_query(prelude); }
    ~ContainerScope() { t_container = saved; }
};
void parse_style_rule(std::string_view selText, std::string_view body, int media, Sheet& sh, int depth, const std::string& layer) {
    std::vector<Selector> selectors;
    for (auto part : split_top(selText, ',')) {
        Selector x;
        if (!parse_selector(trim(part), x)) return;  // an ordinary selector list is not forgiving
        selectors.push_back(std::move(x));
    }
    std::string decls;
    std::vector<std::pair<std::string_view, std::string_view>> nested;
    size_t i = 0, start = 0;
    int paren = 0;
    char q = 0;
    while (i < body.size()) {
        char c = body[i];
        if (q) {
            if (c == '\\') ++i;
            else if (c == q) q = 0;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') q = c;
        else if (c == '(') ++paren;
        else if (c == ')') --paren;
        else if (paren <= 0 && c == ';') {
            decls.append(body.substr(start, i - start + 1));
            start = i + 1;
        } else if (paren <= 0 && c == '{') {
            size_t end = block_end(body, i);
            if (end == npos) end = body.size();
            nested.push_back({trim(body.substr(start, i - start)), body.substr(i + 1, std::min(end, body.size()) - i - 1)});
            i = end + 1;
            start = std::min(i, body.size());
            continue;
        }
        ++i;
    }
    if (start < body.size()) decls.append(body.substr(start));
    auto d = std::make_shared<std::vector<Decl>>(parse_decls(decls));
    if (!d->empty())
        for (auto& x : selectors) sh.rules.push_back({std::move(x), d, media, sheet_layer(sh, layer), t_container, t_scope});
    if (depth >= 8) return;
    for (auto& [prelude, inner] : nested) {
        if (prelude.empty()) continue;
        if (prelude[0] == '@') {  // conditional group rules inside a style rule hold declarations for it (2.3)
            size_t j = 1;
            std::string kw = lower(read_ident(prelude, j));
            std::string_view rest = trim(prelude.substr(j));
            if (kw == "media") parse_style_rule(selText, inner, parse_media(rest, sh), sh, depth + 1, layer);
            else if (kw == "supports") {
                if (supports_condition(rest)) parse_style_rule(selText, inner, media, sh, depth + 1, layer);
            } else if (kw == "layer")
                parse_style_rule(selText, inner, media, sh, depth + 1, layer_name(layer, rest));
            else if (kw == "container") {
                ContainerScope scope(rest);
                parse_style_rule(selText, inner, media, sh, depth + 1, layer);
            } else if (kw == "scope") {
                if (auto sc = parse_scope(rest)) {
                    ScopeParse scoped(std::move(sc));
                    parse_style_rule(selText, inner, media, sh, depth + 1, layer);
                }
            }
            continue;
        }
        parse_style_rule(nest_selector(selText, prelude), inner, media, sh, depth + 1, layer);
    }
}

void parse_block(std::string_view s, int media, Sheet& sh, int depth, const std::string& layer) {
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (isws(s[i]) || s[i] == ';')) ++i;
        if (i >= s.size()) break;
        if (s[i] == '@') {
            size_t j = i + 1;
            std::string kw = lower(read_ident(s, j));
            size_t brace = npos;
            {
                int pd = 0;
                char q = 0;
                for (size_t k = j; k < s.size(); ++k) {
                    char c = s[k];
                    if (q) {
                        if (c == q) q = 0;
                        continue;
                    }
                    if (c == '"' || c == '\'') q = c;
                    else if (c == '(') ++pd;
                    else if (c == ')') --pd;
                    else if (pd <= 0 && (c == '{' || c == ';')) {
                        brace = k;
                        break;
                    }
                }
            }
            if (brace == npos) brace = s.size();  // a statement at the very end may leave out its semicolon
            if (brace == s.size() || s[brace] == ';') {
                std::string_view statement = trim(s.substr(j, brace - j));
                if (kw == "layer")  // @layer a, b; puts the layers in order before their rules come
                    for (auto name : split_top(statement, ',')) sheet_layer(sh, layer_name(layer, name));
                else if (kw == "import" && sh.rules.empty() && depth == 0)
                    parse_import(statement, sh);
                i = brace + 1;
                continue;
            }
            size_t end = block_end(s, brace);
            if (end == npos) end = s.size();
            std::string_view prelude = trim(s.substr(j, brace - j));
            std::string_view inner = s.substr(brace + 1, end - brace - 1);
            if (depth < 8) {
                if (kw == "media")
                    parse_block(inner, parse_media(prelude, sh), sh, depth + 1, layer);
                else if (kw == "supports") {
                    if (supports_condition(prelude)) parse_block(inner, media, sh, depth + 1, layer);
                } else if (kw == "layer")
                    parse_block(inner, media, sh, depth + 1, layer_name(layer, prelude));
                else if (kw == "container") {
                    ContainerScope scope(prelude);
                    parse_block(inner, media, sh, depth + 1, layer);
                } else if (kw == "scope") {
                    if (auto sc = parse_scope(prelude)) {  // (one that does not parse is dropped, with its rules)
                        ScopeParse scoped(std::move(sc));
                        parse_block(inner, media, sh, depth + 1, layer);
                    }
                }
                else if (kw == "font-face")
                    parse_font_face(inner, sh);
                else if (kw == "property")
                    parse_property_rule(prelude, inner, sh);
                else if (kw == "keyframes" || kw == "-webkit-keyframes")
                    parse_keyframes(prelude, inner, sh);
            }
            i = end + 1;
            continue;
        }
        size_t brace = s.find('{', i);
        if (brace == npos) break;
        size_t end = block_end(s, brace);
        if (end == npos) end = s.size();
        std::string_view selText = trim(s.substr(i, brace - i));
        std::string scopedText;
        if (t_scope) selText = scopedText = scoped_selectors(selText);
        parse_style_rule(selText, s.substr(brace + 1, std::min(end, s.size()) - brace - 1), media, sh, depth, layer);
        i = end + 1;
    }
}

}  // namespace

// ---- the radii a box's corners are drawn with (CSS Backgrounds 3, 5.5)
CornerRadii used_radii(const Radii& r, float refW, float refH, float w, float h) {
    CornerRadii c;
    for (int i = 0; i < 4; ++i) {
        c.x[i] = std::max(0.f, r.x[i].resolve(refW));
        c.y[i] = std::max(0.f, r.y[i].resolve(refH));
    }
    // (5.5) f = min(L / S) over the sides, S the two radii along a side and L its length: when f < 1, every radius
    // is multiplied by f
    float f = 1;
    auto side = [&](float a, float b, float length) {
        if (a + b > length) f = std::min(f, std::max(0.f, length) / (a + b));
    };
    side(c.x[0], c.x[1], w);
    side(c.y[1], c.y[2], h);
    side(c.x[2], c.x[3], w);
    side(c.y[3], c.y[0], h);
    for (int i = 0; i < 4; ++i) {
        c.x[i] *= f, c.y[i] *= f;
        if (c.x[i] <= 0 || c.y[i] <= 0) c.x[i] = c.y[i] = 0;  // (either one zero: the corner is square, 5.1)
    }
    return c;
}
CornerRadii used_radii(const Radii& r, float w, float h) { return used_radii(r, w, h, w, h); }
CornerRadii moved_radii(const CornerRadii& r, float t, float rt, float b, float l) {
    CornerRadii c;
    const float dx[4] = {l, rt, rt, l}, dy[4] = {t, t, b, b};
    for (int i = 0; i < 4; ++i) {
        if (r.x[i] <= 0 || r.y[i] <= 0) continue;
        c.x[i] = std::max(0.f, r.x[i] - dx[i]);
        c.y[i] = std::max(0.f, r.y[i] - dy[i]);
        if (c.x[i] <= 0 || c.y[i] <= 0) c.x[i] = c.y[i] = 0;
    }
    return c;
}


std::vector<Decl> parse_decls(std::string_view body) {
    std::vector<Decl> out;
    for (auto part : split_top(body, ';')) {
        size_t c = part.find(':');
        if (c == npos) continue;
        std::string_view name = trim(part.substr(0, c));
        if (name.empty() || name.find('{') != npos || name.find('}') != npos) continue;
        Decl d;
        d.prop = (name.size() > 2 && name[0] == '-' && name[1] == '-') ? std::string(name) : lower(name);
        std::string_view v = trim(part.substr(c + 1));
        size_t bang = v.rfind('!');
        if (bang != npos && ieq(trim(v.substr(bang + 1)), "important")) {
            d.important = true;
            v = trim(v.substr(0, bang));
        }
        d.val = std::string(v);
        out.push_back(std::move(d));
    }
    return out;
}

// ============================================================================
// Backgrounds (CSS Backgrounds 3, section 2) and gradients (CSS Images 3, section 3)
// ============================================================================
namespace {

std::string_view strip_fn(std::string_view t, std::string_view name) {  // the arguments of name(...), or empty
    if (t.size() < name.size() + 2 || t.substr(0, name.size()) != name || t[name.size()] != '(' || t.back() != ')') return {};
    return t.substr(name.size() + 1, t.size() - name.size() - 2);
}
// url(x), url("x") or url('x'): the URL as written
bool parse_url_token(std::string_view raw, std::string& out) {
    std::string_view t = trim(raw);
    if (t.size() < 5 || lower(t.substr(0, 4)) != "url(" || t.back() != ')') return false;
    std::string_view in = trim(t.substr(4, t.size() - 5));
    if (in.size() >= 2 && (in[0] == '"' || in[0] == '\'') && in.back() == in[0]) in = in.substr(1, in.size() - 2);
    out = std::string(in);
    return true;
}
// angular: the positions are angles or percentages of a turn (a conic gradient's), kept as percentages
// Whether a colour is written in a legacy sRGB form: hex, a name, rgb(), hsl() or hwb() (CSS Color 4, 13.3)
bool legacy_color(const std::string& t) {
    size_t open = t.find('(');
    if (open == std::string::npos) return true;
    std::string fn = lower(t.substr(0, open));
    return fn == "rgb" || fn == "rgba" || fn == "hsl" || fn == "hsla" || fn == "hwb";
}
// A gradient's colour stops and transition hints from args[first] on (CSS Images 4, 3.5.1); without a space of its
// own, the gradient mixes in sRGB when every colour is a legacy one, else in Oklab (3.5.2, CSS Color 4, 13.3)
bool parse_stops(const std::vector<std::string_view>& args, size_t first, float fs, BgImage& g, bool angular = false) {
    std::vector<GradientStop>& out = g.stops;
    bool legacy = true;
    auto position = [&](const std::string& t, Len& l) {
        if (!angular) return parse_len(t, fs, l, false);
        double rad;
        float v;
        std::string_view u;
        if (parse_num(t, v, u) && u == "%") {
            l = {Len::Pct, v};
            return true;
        }
        if (!parse_angle(t, rad)) return false;
        l = {Len::Pct, (float)(rad * 50 / 3.14159265358979323846)};
        return true;
    };
    for (size_t i = first; i < args.size(); ++i) {
        auto T = tokens(trim(args[i]));
        if (T.empty() || T.size() > 3) return false;
        Color c;
        if (!parse_color(T[0], c)) {
            GradientStop hint;  // a transition hint: one position, between two colour stops
            hint.hint = true;
            if (T.size() != 1 || !position(T[0], hint.pos) || out.empty() || out.back().hint) return false;
            out.push_back(hint);
            continue;
        }
        legacy = legacy && legacy_color(T[0]);
        GradientStop st;
        st.c = c;
        if (T.size() >= 2 && !position(T[1], st.pos)) return false;
        out.push_back(st);
        if (T.size() == 3) {  // a stop with two positions is two stops of the same colour
            GradientStop second = st;
            if (!position(T[2], second.pos)) return false;
            out.push_back(second);
        }
    }
    if (out.empty() || out.back().hint) return false;
    MixSpace fallback = legacy ? MixSpace::Srgb : MixSpace::Oklab;
    if (!g.spaceWritten) g.space = fallback;
    else if (g.space == fallback && g.hue == HueMethod::Shorter) g.spaceWritten = false;  // (it goes unsaid, as in Chrome)
    return true;
}
// A gradient's <color-interpolation-method> (CSS Images 4, 3.1-3.3), taken out of the tokens of its first argument:
// it comes before or after what else is there, not in the middle
bool take_interpolation(std::vector<std::string>& T, BgImage& g) {
    for (size_t i = 0; i < T.size(); ++i) {
        if (T[i] != "in") continue;
        size_t end = i;
        if (!parse_interpolation(T, end, g.space, g.hue) || (i != 0 && end != T.size())) return false;
        T.erase(T.begin() + (std::ptrdiff_t)i, T.begin() + (std::ptrdiff_t)end);
        g.spaceWritten = true;
        return std::find(T.begin(), T.end(), "in") == T.end();
    }
    return true;
}
// <position> for background-position and gradient centres (CSS Values 4, 9.2): keywords, lengths, percentages, and
// edge offsets such as "right 10px bottom 20%"
bool parse_position(const std::vector<std::string>& T, float fs, Len& x, Len& y) {
    auto kw = [](const std::string& t, bool& horizontal, float& pct) {
        if (t == "left") { horizontal = true; pct = 0; return true; }
        if (t == "right") { horizontal = true; pct = 100; return true; }
        if (t == "top") { horizontal = false; pct = 0; return true; }
        if (t == "bottom") { horizontal = false; pct = 100; return true; }
        if (t == "center") { horizontal = true; pct = 50; return true; }
        return false;
    };
    Len a, b;
    x = Len{Len::Pct, 50};
    y = Len{Len::Pct, 50};
    if (T.empty() || T.size() > 4) return false;
    if (T.size() <= 2) {
        bool h1 = true, h2 = false;
        float p1 = 0, p2 = 50;
        bool k1 = kw(T[0], h1, p1), k2 = T.size() == 2 && kw(T[1], h2, p2);
        if (!k1 && !parse_len(T[0], fs, a, false)) return false;
        if (T.size() == 2 && !k2 && !parse_len(T[1], fs, b, false)) return false;
        if (T.size() == 1) {
            if (!k1) { x = a; return true; }
            if (T[0] == "top" || T[0] == "bottom") y = Len{Len::Pct, p1};
            else x = Len{Len::Pct, p1};
            return true;
        }
        if (k1 && !h1 && T[0] != "center") {  // "top left": the vertical keyword first
            y = Len{Len::Pct, p1};
            if (k2) x = Len{Len::Pct, p2};
            else return false;
            return true;
        }
        x = k1 ? Len{Len::Pct, p1} : a;
        if (k2) {
            if (h2 && T[1] != "center") {  // "center left"
                y = x;
                x = Len{Len::Pct, p2};
            } else y = Len{Len::Pct, p2};
        } else y = b;
        return true;
    }
    // three or four values: keyword [offset] keyword [offset]
    size_t i = 0;
    bool given[2] = {};  // (each axis once)
    for (int axis = 0; axis < 2 && i < T.size(); ++axis) {
        bool h;
        float p;
        if (!kw(T[i], h, p)) return false;
        std::string word = T[i++];
        Len off{Len::Px, 0};
        bool hasOff = i < T.size() && parse_len(T[i], fs, off, false);
        if (hasOff) ++i;
        Len v{Len::Pct, p};
        if (word == "center") {  // (no offset; the axis the other keyword leaves, at 50%)
            if (hasOff) return false;
            continue;
        }
        bool fromEnd = word == "right" || word == "bottom";
        if (hasOff && !fromEnd) v = off;  // an offset from the left or top edge is the position
        else if (hasOff) {  // one from the right or bottom edge counts back from 100%
            if (off.u == Len::Pct) v.v = 100 - off.v;
            else v.off = -off.v;
        }
        bool vertical = word == "top" || word == "bottom";
        if (given[vertical]) return false;
        given[vertical] = true;
        (vertical ? y : x) = v;
    }
    return i == T.size();
}
bool parse_gradient(std::string_view raw, float fs, BgImage& g) {
    g = BgImage{};
    std::string lv = lower(trim(raw));
    std::string_view args;
    std::string_view t = lv;
    g.repeating = false;
    if (t.substr(0, 10) == "repeating-") {
        g.repeating = true;
        t = t.substr(10);
    }
    if (!(args = strip_fn(t, "linear-gradient")).empty() || t == "linear-gradient()") {
        g.k = BgImage::Linear;
        auto parts = split_top(args, ',');
        size_t first = 0;
        auto T = tokens(trim(parts[0]));
        if (!take_interpolation(T, g)) return false;
        double rad;
        if (!T.empty() && T[0] == "to") {  // to [left | right] || [top | bottom]
            if (T.size() < 2 || T.size() > 3) return false;
            uint8_t across = 0, down = 0;
            for (size_t i = 1; i < T.size(); ++i) {
                bool horizontal = T[i] == "left" || T[i] == "right";
                if (!horizontal && T[i] != "top" && T[i] != "bottom") return false;
                uint8_t& side = horizontal ? across : down;
                if (side) return false;
                side = T[i] == "top" ? 1 : T[i] == "right" ? 2 : T[i] == "bottom" ? 4 : 8;
            }
            g.toCorner = across | down;  // (a side keeps its name for serialization; its angle is the one used)
            g.angle = g.toCorner == 1 ? 0.f : g.toCorner == 2 ? 90.f : g.toCorner == 8 ? 270.f : 180.f;
            first = 1;
        } else if (T.size() == 1 && parse_angle(T[0], rad)) {
            g.angle = (float)(rad * 180.0 / 3.14159265358979323846);
            first = 1;
        } else if (g.spaceWritten) {
            if (!T.empty()) return false;
            first = 1;
        }
        return parse_stops(parts, first, fs, g);
    }
    if (!(args = strip_fn(t, "radial-gradient")).empty()) {
        g.k = BgImage::Radial;
        auto parts = split_top(args, ',');
        auto T = tokens(trim(parts[0]));
        size_t first = 0;
        Color probe;
        if (!take_interpolation(T, g)) return false;
        if (g.spaceWritten || (!T.empty() && !parse_color(T[0], probe))) {
            first = 1;
            size_t at = T.size();
            for (size_t i = 0; i < T.size(); ++i)
                if (T[i] == "at") at = i;
            std::vector<Len> sizes;
            for (size_t i = 0; i < at; ++i) {
                const std::string& w = T[i];
                if (w == "circle") g.circle = true;
                else if (w == "ellipse") g.circle = false;
                else if (w == "closest-side") g.extent = 1;
                else if (w == "closest-corner") g.extent = 2;
                else if (w == "farthest-side") g.extent = 3;
                else if (w == "farthest-corner") g.extent = 0;
                else {
                    Len l;
                    if (!parse_len(w, fs, l, false)) return false;
                    sizes.push_back(l);
                }
            }
            if (sizes.size() == 1) { g.extent = 4; g.rx = g.ry = sizes[0]; g.circle = true; }
            else if (sizes.size() == 2) { g.extent = 4; g.rx = sizes[0]; g.ry = sizes[1]; }
            else if (sizes.size() > 2) return false;
            if (at < T.size()) {
                std::vector<std::string> pos(T.begin() + at + 1, T.end());
                if (!parse_position(pos, fs, g.cx, g.cy)) return false;
            }
        }
        return parse_stops(parts, first, fs, g);
    }
    if (!(args = strip_fn(t, "conic-gradient")).empty()) {
        // CSS Images 4, 3.3: conic-gradient([from <angle>]? [at <position>]?, <angular-color-stop-list>)
        g.k = BgImage::Conic;
        g.angle = 0;
        auto parts = split_top(args, ',');
        auto T = tokens(lower(trim(parts[0])));
        size_t first = 0;
        if (!take_interpolation(T, g)) return false;
        if (g.spaceWritten || (!T.empty() && (T[0] == "from" || T[0] == "at"))) {
            first = 1;
            size_t i = 0;
            if (!T.empty() && T[0] == "from") {
                double rad;
                if (T.size() < 2 || !parse_angle(T[1], rad)) return false;
                g.angle = (float)(rad * 180 / 3.14159265358979323846);
                i = 2;
            }
            if (i < T.size()) {
                if (T[i] != "at") return false;
                if (!parse_position(std::vector<std::string>(T.begin() + i + 1, T.end()), fs, g.cx, g.cy)) return false;
            }
        }
        return parse_stops(parts, first, fs, g, true);
    }
    return false;
}
// One background image: none, url(), or a gradient
bool parse_bg_image(std::string_view raw, float fs, BgImage& out) {
    std::string_view t = trim(raw);
    std::string lv = lower(t);
    if (lv == "none") { out.k = BgImage::None; return true; }
    if (parse_url_token(t, out.url)) { out.k = BgImage::Url; return true; }
    if (lv.find("gradient(") != std::string::npos) return parse_gradient(t, fs, out);
    if (lv.rfind("image-set(", 0) == 0 || lv.rfind("-webkit-image-set(", 0) == 0) {  // CSS Images 4, 2.4: the first image
        size_t a = t.find('('), b = t.rfind(')');
        auto opts = split_top(t.substr(a + 1, b - a - 1), ',');
        auto T = tokens(trim(opts[0]));
        if (T.empty()) return false;
        std::string first = T[0];
        if (!first.empty() && (first[0] == '"' || first[0] == '\'')) { out.k = BgImage::Url; out.url = first.substr(1, first.size() - 2); return true; }
        return parse_bg_image(first, fs, out);
    }
    return false;
}
bool parse_bg_repeat(const std::vector<std::string>& T, uint16_t& out) {
    auto one = [](const std::string& t) -> int { return t == "repeat" ? 0 : t == "no-repeat" ? 1 : t == "space" ? 2 : t == "round" ? 3 : -1; };
    if (T.size() == 1) {
        if (T[0] == "repeat-x") { out = 0 | (1 << 8); return true; }
        if (T[0] == "repeat-y") { out = 1 | (0 << 8); return true; }
        int r = one(T[0]);
        if (r < 0) return false;
        out = (uint16_t)(r | (r << 8));
        return true;
    }
    if (T.size() == 2) {
        int a = one(T[0]), b = one(T[1]);
        if (a < 0 || b < 0) return false;
        out = (uint16_t)(a | (b << 8));
        return true;
    }
    return false;
}
bool parse_bg_size(const std::vector<std::string>& T, float fs, BgSize& out) {
    if (T.size() == 1 && (T[0] == "cover" || T[0] == "contain")) { out.mode = T[0] == "cover" ? 1 : 2; return true; }
    if (T.empty() || T.size() > 2) return false;
    out.mode = 0;
    if (!parse_len(T[0], fs, out.w, true)) return false;
    out.h = Len{};
    if (T.size() == 2 && !parse_len(T[1], fs, out.h, true)) return false;
    return true;
}
int box_keyword(const std::string& t) { return t == "border-box" ? 0 : t == "padding-box" ? 1 : t == "content-box" ? 2 : t == "text" ? 3 : -1; }
// The `background` shorthand (CSS Backgrounds 3, 3.10): comma-separated layers, the colour in the last one only
bool parse_background(std::string_view raw, float fs, Background& bg, Color& color, bool& hasColor) {
    auto layers = split_top(raw, ',');
    for (size_t li = 0; li < layers.size(); ++li) {
        BgImage img;
        BgPos pos;
        BgSize size;
        uint16_t repeat = 0;
        int origin = -1, clip = -1;
        auto T = tokens(trim(layers[li]));
        std::vector<std::string> lowerT;
        for (auto& t : T) lowerT.push_back(lower(t));
        size_t i = 0;
        bool haveImage = false, havePos = false, haveRepeat = false;
        while (i < T.size()) {
            const std::string& w = lowerT[i];
            Color c;
            if (!haveImage && parse_bg_image(T[i], fs, img)) { haveImage = true; ++i; continue; }
            if (li + 1 == layers.size() && parse_color(w, c)) { color = c; hasColor = true; ++i; continue; }
            if (!haveRepeat) {
                uint16_t r;
                if (i + 1 < T.size() && parse_bg_repeat({lowerT[i], lowerT[i + 1]}, r)) { repeat = r; haveRepeat = true; i += 2; continue; }
                if (parse_bg_repeat({w}, r)) { repeat = r; haveRepeat = true; ++i; continue; }
            }
            int bk = box_keyword(w);
            if (bk >= 0) {
                if (origin < 0) origin = clip = bk;
                else clip = bk;
                ++i;
                continue;
            }
            if (w == "scroll" || w == "fixed" || w == "local") { ++i; continue; }  // background-attachment: not kept
            if (!havePos) {  // <position> [ / <size> ]
                size_t j = i;
                std::vector<std::string> posT;
                while (j < T.size() && lowerT[j] != "/" && posT.size() < 4) {
                    Len probe;
                    bool h;
                    const std::string& x = lowerT[j];
                    bool isKw = x == "left" || x == "right" || x == "top" || x == "bottom" || x == "center";
                    if (!isKw && !parse_len(x, fs, probe, false)) break;
                    (void)h;
                    posT.push_back(x);
                    ++j;
                }
                if (!posT.empty()) {
                    // take the longest prefix that is a position
                    size_t n = posT.size();
                    while (n > 0 && !parse_position(std::vector<std::string>(posT.begin(), posT.begin() + n), fs, pos.x, pos.y)) --n;
                    if (n == 0) return false;
                    i += n;
                    havePos = true;
                    if (i < T.size() && lowerT[i] == "/") {
                        ++i;
                        std::vector<std::string> sizeT;
                        while (i < T.size() && sizeT.size() < 2) {
                            Len probe;
                            const std::string& x = lowerT[i];
                            if (x != "auto" && x != "cover" && x != "contain" && !parse_len(x, fs, probe, false)) break;
                            sizeT.push_back(x);
                            ++i;
                            if (x == "cover" || x == "contain") break;
                        }
                        if (!parse_bg_size(sizeT, fs, size)) return false;
                    }
                    continue;
                }
            }
            return false;
        }
        bg.images.push_back(img);
        bg.pos.push_back(pos);
        bg.size.push_back(size);
        bg.repeat.push_back(repeat);
        bg.origin.push_back((uint8_t)(origin < 0 ? 1 : origin));
        bg.clip.push_back((uint8_t)(clip < 0 ? 0 : clip));
    }
    return true;
}
// A background longhand: its comma-separated values into the list of the Background it changes
bool apply_bg_longhand(std::string_view prop, std::string_view raw, float fs, Background& bg) {
    auto items = split_top(raw, ',');
    if (prop == "background-image") {
        bg.images.clear();
        for (auto v : items) {
            BgImage img;
            if (!parse_bg_image(v, fs, img)) return false;
            bg.images.push_back(img);
        }
        return true;
    }
    if (prop == "background-position" || prop == "background-position-x" || prop == "background-position-y") {
        std::vector<BgPos> out;
        for (size_t k = 0; k < items.size(); ++k) {
            auto v = items[k];
            BgPos p = k < bg.pos.size() ? bg.pos[k] : BgPos{};
            std::vector<std::string> T;
            for (auto& t : tokens(trim(v))) T.push_back(lower(t));
            Len x, y;
            if (prop == "background-position") {
                if (!parse_position(T, fs, x, y)) return false;
                p.x = x;
                p.y = y;
            } else {
                if (T.empty() || !parse_position(T, fs, x, y)) return false;
                bool vertical = prop == "background-position-y";
                if (vertical) p.y = T[0] == "top" || T[0] == "bottom" || T[0] == "center" ? y : x;
                else p.x = x;
            }
            out.push_back(p);
        }
        bg.pos = std::move(out);
        return true;
    }
    if (prop == "background-size") {
        std::vector<BgSize> out;
        for (auto v : items) {
            std::vector<std::string> T;
            for (auto& t : tokens(trim(v))) T.push_back(lower(t));
            BgSize s;
            if (!parse_bg_size(T, fs, s)) return false;
            out.push_back(s);
        }
        bg.size = std::move(out);
        return true;
    }
    if (prop == "background-repeat") {
        std::vector<uint16_t> out;
        for (auto v : items) {
            std::vector<std::string> T;
            for (auto& t : tokens(trim(v))) T.push_back(lower(t));
            uint16_t r;
            if (!parse_bg_repeat(T, r)) return false;
            out.push_back(r);
        }
        bg.repeat = std::move(out);
        return true;
    }
    if (prop == "background-origin" || prop == "background-clip") {
        std::vector<uint8_t> out;
        for (auto v : items) {
            int k = box_keyword(lower(trim(v)));
            if (k < 0 || (k == 3 && prop == "background-origin")) return false;
            out.push_back((uint8_t)k);
        }
        (prop == "background-origin" ? bg.origin : bg.clip) = std::move(out);
        return true;
    }
    return true;  // background-attachment, -blend-mode: not kept
}

// Makes the URLs in a style sheet's declarations absolute: they are relative to the sheet (CSS Values 4, 4.5.1)
void absolutize_urls(std::string& val, const std::string& base) {
    std::string out;
    size_t i = 0;
    while (true) {
        size_t at = val.find("url(", i);
        if (at == std::string::npos) break;
        size_t close = val.find(')', at);
        if (close == std::string::npos) break;
        std::string inner(trim(std::string_view(val).substr(at + 4, close - at - 4)));
        char q = 0;
        if (inner.size() >= 2 && (inner[0] == '"' || inner[0] == '\'') && inner.back() == inner[0]) {
            q = inner[0];
            inner = inner.substr(1, inner.size() - 2);
        }
        out += val.substr(i, at - i);
        if (inner.rfind("data:", 0) == 0 || inner.empty() || inner[0] == '#') out += val.substr(at, close + 1 - at);
        else out += "url(\"" + resolve_url(base, inner) + "\")";
        (void)q;
        i = close + 1;
    }
    if (i == 0) return;
    out += val.substr(i);
    val = std::move(out);
}

}  // namespace

uint64_t next_sheet_serial() {
    static std::atomic<uint64_t> next{1};
    return next++;
}

Sheet parse_sheet(std::string_view css, const std::string& base) {
    Sheet sh;
    std::string clean = strip_comments(css);
    parse_block(clean, -1, sh, 0);
    if (!base.empty()) {
        for (auto& r : sh.rules)
            for (auto& d : *r.decls)
                if (d.val.find("url(") != std::string::npos) absolutize_urls(d.val, base);
        for (auto& im : sh.imports) im.url = resolve_url(base, im.url);
        for (auto& face : sh.fontFaces)
            for (auto& [url, format] : face.src)
                if (!istarts(url, "local:")) url = resolve_url(base, url);
    }
    return sh;
}

// ============================================================================
// Cascade
// ============================================================================
namespace {

bool match_nth(int a, int b, int n) {
    if (a == 0) return n == b;
    int d = n - b;
    return d / a >= 0 && d % a == 0;
}

// What the element is to the scope of the rule being matched: 0 an element of that tree (or any element, for a
// rule of the document), 1 the tree's host, 2 a child of the host that a slot may hold.
int g_scopeRole = 0;
bool match_at(const Selector& s, int idx, const Node* e, int budget = 0);
// The form-associated elements that can be disabled (HTML 4.10.18.5)
bool form_control(const Node* e) {
    return in(e->name, {"button", "input", "select", "textarea", "optgroup", "option", "fieldset"}) || form_associated_custom(e);
}
bool text_input(const Node* e) {
    const std::string* t = e->attr("type");
    std::string type = t ? lower(*t) : "text";
    return in(type, {"text", "search", "url", "tel", "email", "password", "number", "date", "month", "week", "time", "datetime-local", ""});
}
// :has() (Selectors 4, 4.5): an element matches one of the relative selectors, anchored at e. Only elements after e
// in tree order can: its descendants, or for '+' and '~' its later siblings and what they hold.
const Node* g_hasAnchor = nullptr;
// where styling notes the :has() matches it tries (StyleEngine::hasTried_); null outside styling
std::unordered_map<const Node*, std::vector<StyleEngine::HasTried>>* g_hasLog = nullptr;
bool has_relative_now(const Pseudo& p, const Node* e);
bool has_relative(const Pseudo& p, const Node* e) {
    bool found = has_relative_now(p, e);
    if (g_hasLog) {
        auto& tried = (*g_hasLog)[e];
        auto same = std::find_if(tried.begin(), tried.end(), [&](const StyleEngine::HasTried& t) {
            return t.has == &p && t.scope == g_selectorScope && t.role == g_scopeRole;
        });
        if (same != tried.end()) same->matched = found;
        else tried.push_back({&p, g_selectorScope, g_scopeRole, found});
    }
    return found;
}
bool has_relative_now(const Pseudo& p, const Node* e) {
    const Node* saved = g_hasAnchor;
    g_hasAnchor = e;
    bool found = false;
    for (const Selector& one : *p.list) {
        std::vector<const Node*> todo;
        auto push_kids = [&](const Node* n) {
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) todo.push_back(it->get());
        };
        if (one.combs[0] == '+' || one.combs[0] == '~') {
            if (!e->parent) continue;
            auto& sibs = e->parent->kids;
            for (auto it = sibs.rbegin(); it != sibs.rend() && it->get() != e; ++it) todo.push_back(it->get());
        } else
            push_kids(e);
        while (!todo.empty() && !found) {
            const Node* n = todo.back();
            todo.pop_back();
            if (n->type != Node::T::Element) continue;
            found = match_at(one, (int)one.parts.size() - 1, n);
            push_kids(n);
        }
        if (found) break;
    }
    g_hasAnchor = saved;
    return found;
}

bool match_compound(const Compound& c, const Node* e) {
    bool isHost = g_selectorScope && e == g_selectorScope->parent;
    bool isSlotted = g_scopeRole == 2 && g_selectorScope && e->parent == g_selectorScope->parent;
    if (isHost || isSlotted) {  // only :host and ::slotted() reach outside the tree
        bool reaches = false;
        for (auto& p : c.pseudos)
            if (p.k == (isHost ? Pseudo::Host : Pseudo::Slotted)) reaches = true;
        if (!reaches) return false;
    }
    if (c.never) return false;
    if (!c.tag.empty() && c.tag != e->name) return false;
    if (!c.id.empty() && c.id != e->id) return false;
    for (auto& cl : c.classes) {
        bool f = false;
        for (auto& x : e->classes)
            if (x == cl) {
                f = true;
                break;
            }
        if (!f) return false;
    }
    for (auto& a : c.attrs) {
        const std::string* v = e->attr(a.name);
        if (!v) return false;
        std::string_view sv = *v, val = a.val;
        std::string foldedValue, foldedPattern;
        if (a.caseFlag == 'i' || (!a.caseFlag && e->ns == 0 && a.name == "type")) {
            foldedValue = lower(sv);
            foldedPattern = lower(val);
            sv = foldedValue;
            val = foldedPattern;
        }
        switch (a.op) {
            case 0: break;
            case '=':
                if (sv != val) return false;
                break;
            case '~': {
                bool f = false;
                size_t i = 0;
                while (i < sv.size()) {
                    while (i < sv.size() && isws(sv[i])) ++i;
                    size_t j = i;
                    while (j < sv.size() && !isws(sv[j])) ++j;
                    if (sv.substr(i, j - i) == val) f = true;
                    i = j;
                }
                if (!f) return false;
                break;
            }
            case '|':
                if (!(sv == val || (sv.size() > val.size() && sv.substr(0, val.size()) == val && sv[val.size()] == '-'))) return false;
                break;
            case '^':
                if (val.empty() || sv.substr(0, val.size()) != val) return false;
                break;
            case '$':
                if (val.empty() || sv.size() < val.size() || sv.substr(sv.size() - val.size()) != val) return false;
                break;
            case '*':
                if (val.empty() || sv.find(val) == npos) return false;
                break;
        }
    }
    for (auto& p : c.pseudos) {
        switch (p.k) {  // (what a change of children may change is noted: Node::kidsPlacesMatter, emptinessMatters)
            case Pseudo::FirstChild:
            case Pseudo::LastChild:
            case Pseudo::OnlyChild:
            case Pseudo::NthChild:
            case Pseudo::NthLastChild:
            case Pseudo::FirstOfType:
            case Pseudo::LastOfType:
            case Pseudo::NthOfType:
            case Pseudo::NthLastOfType:
            case Pseudo::OnlyOfType:
                if (e->parent) e->parent->kidsPlacesMatter = true;
                break;
            default:
                break;
        }
        switch (p.k) {
            case Pseudo::FirstChild:
                if (e->elemIndex != 0) return false;
                break;
            case Pseudo::LastChild:
                if (e->elemIndex + 1 != e->elemCount) return false;
                break;
            case Pseudo::OnlyChild:
                if (e->elemCount != 1) return false;
                break;
            case Pseudo::Root:
                if (!e->parent || e->parent->type != Node::T::Document) return false;
                break;
            case Pseudo::Link:
                if (!((e->name == "a" || e->name == "area") && e->attr("href"))) return false;
                break;
            case Pseudo::Empty: {
                bool empty = is_empty_element(e);
                if (g_hasLog) {  // (while styling: whether it was :empty then)
                    e->emptinessMatters = true;
                    e->emptyWhenStyled = empty;
                }
                if (!empty) return false;
                break;
            }
            case Pseudo::NthChild:
                if (!match_nth(p.a, p.b, (int)e->elemIndex + 1)) return false;
                break;
            case Pseudo::NthLastChild:
                if (!match_nth(p.a, p.b, (int)(e->elemCount - e->elemIndex))) return false;
                break;
            case Pseudo::FirstOfType:
            case Pseudo::LastOfType: {
                if (!e->parent) return false;
                const Node* first = nullptr;
                const Node* last = nullptr;
                for (auto& k : e->parent->kids)
                    if (k->type == Node::T::Element && k->name == e->name) {
                        if (!first) first = k.get();
                        last = k.get();
                    }
                if ((p.k == Pseudo::FirstOfType ? first : last) != e) return false;
                break;
            }
            case Pseudo::Not:
                for (auto& one : *p.list)
                    if (match_at(one, (int)one.parts.size() - 1, e)) return false;
                break;
            case Pseudo::Is: {
                bool any = false;
                for (auto& one : *p.list)
                    if (match_at(one, (int)one.parts.size() - 1, e)) {
                        any = true;
                        break;
                    }
                if (!any) return false;
                break;
            }
            case Pseudo::Has:
                if (!has_relative(p, e)) return false;
                break;
            case Pseudo::HasAnchor:
                if (e != g_hasAnchor) return false;
                break;
            case Pseudo::NthOfType:
            case Pseudo::NthLastOfType:
            case Pseudo::OnlyOfType: {
                if (!e->parent) return false;
                int before = 0, after = 0;
                bool seen = false;
                for (auto& k : e->parent->kids) {
                    if (k.get() == e) { seen = true; continue; }
                    if (k->type == Node::T::Element && k->name == e->name) (seen ? after : before)++;
                }
                if (p.k == Pseudo::OnlyOfType ? before + after != 0
                                              : !match_nth(p.a, p.b, p.k == Pseudo::NthOfType ? before + 1 : after + 1)) return false;
                break;
            }
            case Pseudo::Hover:  // the element, or one inside it, is under the pointer or pressed
            case Pseudo::Active:
            case Pseudo::FocusWithin: {
                auto& chain = p.k == Pseudo::Hover ? g_userState.hover : p.k == Pseudo::Active ? g_userState.active : g_userState.focus;
                if (std::find(chain.begin(), chain.end(), e) == chain.end()) return false;
                break;
            }
            case Pseudo::Focus:
            case Pseudo::FocusVisible:
                if (g_userState.focus.empty() || g_userState.focus[0] != e || (p.k == Pseudo::FocusVisible && !g_userState.focusVisible)) return false;
                break;
            case Pseudo::Checked: {
                bool on = false;
                if (e->ns == 0 && e->name == "input") on = (input_type(e) == "checkbox" || input_type(e) == "radio") && control_checked(e);
                else if (e->ns == 0 && e->name == "option") on = option_selected(e);
                if (!on) return false;
                break;
            }
            case Pseudo::Disabled:
            case Pseudo::Enabled: {
                if (!form_control(e)) return false;
                if (actually_disabled(e) != (p.k == Pseudo::Disabled)) return false;
                break;
            }
            case Pseudo::Required:
            case Pseudo::Optional: {
                if (!(e->name == "input" || e->name == "select" || e->name == "textarea")) return false;
                if ((e->attr("required") != nullptr) != (p.k == Pseudo::Required)) return false;
                break;
            }
            case Pseudo::ReadOnly:
            case Pseudo::ReadWrite: {
                bool editable = (e->name == "textarea" || (e->name == "input" && text_input(e))) && !e->attr("readonly") && !actually_disabled(e);
                if (!editable) {
                    const std::string* ce = e->attr("contenteditable");
                    editable = ce && (ce->empty() || lower(*ce) == "true" || lower(*ce) == "plaintext-only");
                }
                if (editable != (p.k == Pseudo::ReadWrite)) return false;
                break;
            }
            case Pseudo::PlaceholderShown: {
                if (!((e->name == "input" && text_input(e)) || e->name == "textarea") || !e->attr("placeholder")) return false;
                bool empty = control_value(e).empty();
                if (!empty) return false;
                break;
            }
            case Pseudo::Target:
                if (!g_userState.target || g_userState.target != e) return false;
                break;
            case Pseudo::Fullscreen:
                if (!g_userState.fullscreen || g_userState.fullscreen != e) return false;
                break;
            case Pseudo::Valid:
            case Pseudo::Invalid: {  // a control by its validity; a form or fieldset by its controls' (Selectors 4, 13.3.3)
                bool invalid = false;
                if (e->ns == 0 && (e->name == "form" || e->name == "fieldset")) {
                    std::vector<const Node*> st;
                    if (e->name == "fieldset") {
                        for (auto& k : e->kids) st.push_back(k.get());
                        while (!st.empty() && !invalid) {
                            const Node* n = st.back();
                            st.pop_back();
                            invalid = validation_candidate(n) && control_validity(n);
                            for (auto& k : n->kids) st.push_back(k.get());
                        }
                    } else {
                        const Node* root = e;
                        while (root->parent) root = root->parent;
                        st.push_back(root);
                        while (!st.empty() && !invalid) {
                            const Node* n = st.back();
                            st.pop_back();
                            invalid = validation_candidate(n) && control_validity(n) && form_owner(const_cast<Node*>(n)) == e;
                            for (auto& k : n->kids) st.push_back(k.get());
                        }
                    }
                } else {
                    if (!validation_candidate(e)) return false;
                    invalid = control_validity(e) != 0;
                }
                if (invalid != (p.k == Pseudo::Invalid)) return false;
                break;
            }
            case Pseudo::Playing:
            case Pseudo::Paused:
            case Pseudo::Seeking:
            case Pseudo::Buffering:
            case Pseudo::Stalled:
            case Pseudo::Muted: {  // a media element's states (HTML 4.16.3); before its scripts report, as it starts
                if (!e->is("audio") && !e->is("video")) return false;
                uint8_t ms = e->mediaState ? e->mediaState : MS_Paused | (e->attr("muted") ? MS_Muted : 0);
                static const uint8_t bits[] = {MS_Playing, MS_Paused, MS_Seeking, MS_Buffering, MS_Stalled, MS_Muted};
                if (!(ms & bits[(int)p.k - (int)Pseudo::Playing])) return false;
                break;
            }
            case Pseudo::UserValid:
            case Pseudo::UserInvalid:  // a control as :valid or :invalid, once the user has interacted with it
                if (!e->userValidity || !validation_candidate(e)) return false;
                if ((control_validity(e) != 0) != (p.k == Pseudo::UserInvalid)) return false;
                break;
            case Pseudo::InRange:
            case Pseudo::OutOfRange: {
                if (!has_range_limits(e) || !validation_candidate(e)) return false;
                bool out = control_validity(e) & (V_RangeUnderflow | V_RangeOverflow);
                if (out != (p.k == Pseudo::OutOfRange)) return false;
                break;
            }
            case Pseudo::Indeterminate:
                if (e->ns != 0 || !control_indeterminate(e)) return false;
                break;
            case Pseudo::Dir:
                if ((p.arg != "ltr" && p.arg != "rtl") || rtl_directionality(e) != (p.arg == "rtl")) return false;
                break;
            case Pseudo::State:
                if (!e->custom || std::find(e->custom->states.begin(), e->custom->states.end(), p.arg) == e->custom->states.end()) return false;
                break;
            case Pseudo::Scope:
                if (g_queryScope ? e != g_queryScope : !(e->parent && e->parent->type == Node::T::Document)) return false;
                break;
            case Pseudo::Modal:  // a modal dialog, or the fullscreen element (Selectors 4, 9.5)
                if (!(e->overlay & TL_Modal) && g_userState.fullscreen != e) return false;
                break;
            case Pseudo::PopoverOpen:
                if (!(e->overlay & TL_PopoverOpen)) return false;
                break;
            case Pseudo::Open:  // a details or dialog element that is open (Selectors 4, 13.1)
                if (e->ns != 0 || (e->name != "details" && e->name != "dialog") || !e->attr("open")) return false;
                break;
            case Pseudo::Lang: {  // the nearest lang attribute, matched as a language range prefix (Selectors 4, 7.2)
                std::string lang;
                for (const Node* n = e; n; n = n->parent)
                    if (const std::string* a = n->type == Node::T::Element ? n->attr("lang") : nullptr) {
                        lang = lower(*a);
                        break;
                    }
                if (!(lang == p.arg || (lang.size() > p.arg.size() && lang.compare(0, p.arg.size(), p.arg) == 0 && lang[p.arg.size()] == '-')))
                    return false;
                break;
            }
            case Pseudo::Never:
                return false;
            case Pseudo::Host:
            case Pseudo::Slotted: {
                if (!g_selectorScope || (p.k == Pseudo::Host ? e != g_selectorScope->parent : e->parent != g_selectorScope->parent)) return false;
                if (p.inner) {  // the argument is about the element as its own tree sees it
                    const Node* scope = g_selectorScope;
                    g_selectorScope = nullptr;
                    bool ok = match_compound(*p.inner, e);
                    g_selectorScope = scope;
                    if (!ok) return false;
                }
                break;
            }
            case Pseudo::Defined:  // every built-in element, and a custom one once it has been upgraded (HTML 4.16.4)
                if (e->ceState != 1 && e->name.find('-') != std::string::npos) return false;
                break;
        }
    }
    return true;
}

// The parent a selector sees: a tree ends at its shadow root, above which only the scope's own host shows.
const Node* selector_parent(const Node* e) {
    if (g_selectorScope && e == g_selectorScope->parent) return nullptr;
    const Node* par = e->parent;
    if (par && par->isShadowRoot()) return par == g_selectorScope ? par->parent : nullptr;
    return par;
}
// @scope (CSS Cascading 6, 2.5.1): whether e is not at or below a scoping limit of `root`: an element from e up to
// the root that an end selector matches, with :scope the root
bool scope_contains(const ScopeRule& sc, const Node* root, const Node* e) {
    const Node* saved = g_queryScope;
    g_queryScope = root;
    bool limited = false;
    for (const Node* x = e; x && x != root && !limited; x = x->parent)
        if (x->type == Node::T::Element)
            for (const Selector& s : sc.end)
                if (match_at(s, (int)s.parts.size() - 1, x)) {
                    limited = true;
                    break;
                }
    g_queryScope = saved;
    return !limited;
}
// Each scoping root of `sc` that e is in scope of, nearest first, until `then` says yes: an inclusive ancestor of e
// that a start selector matches (with none, `implicit`, or the root of the tree when that is null), itself in scope
// of the @scope around sc, with e not past one of its limits
bool in_scope(const ScopeRule& sc, const Node* e, const Node* implicit, const std::function<bool(const Node*)>& then) {
    for (const Node* r = e; r; r = r->parent) {
        bool treeRoot = r->type == Node::T::Document || r->isShadowRoot();
        bool isRoot = false;
        if (sc.start.empty()) isRoot = implicit ? r == implicit : treeRoot;
        else if (r->type == Node::T::Element)
            for (const Selector& s : sc.start) isRoot = isRoot || match_at(s, (int)s.parts.size() - 1, r);
        if (isRoot && (!sc.outer || in_scope(*sc.outer, r, implicit, [](const Node*) { return true; })) && scope_contains(sc, r, e) && then(r))
            return true;
        if (treeRoot) break;
    }
    return false;
}
// A rule of an @scope: its selector matched with :scope as a scoping root that the element is in scope of. `hops`
// gets the generations from e up to the nearest such root, its scope proximity (CSS Cascading 6, 6.1.2).
bool scoped_rule_matches(const Rule& r, const Node* e, const Node* owner, int& hops) {
    const Node* implicit = owner && owner->parent && owner->parent->type == Node::T::Element ? owner->parent : nullptr;
    return in_scope(*r.scope, e, implicit, [&](const Node* root) {
        const Node* saved = g_queryScope;
        g_queryScope = root;
        bool hit = match_at(r.sel, (int)r.sel.parts.size() - 1, e);
        g_queryScope = saved;
        if (hit) {
            hops = 0;
            for (const Node* x = e; x != root; x = x->parent) ++hops;
        }
        return hit;
    });
}

bool match_at(const Selector& s, int idx, const Node* e, int budget) {
    if (!match_compound(s.parts[idx], e)) return false;
    if (idx == 0) return true;
    char comb = s.combs[idx - 1];
    const Node* par = selector_parent(e);
    if (comb == '>') return par && par->type == Node::T::Element && match_at(s, idx - 1, par);
    if (comb == ' ') {
        for (const Node* p = par; p && p->type == Node::T::Element; p = selector_parent(p))
            if (match_at(s, idx - 1, p)) return true;
        return false;
    }
    par = e->parent;  // siblings are those of the real tree
    if (!par) return false;
    par->kidsPlacesMatter = true;
    if (comb == '+') {
        const Node* prev = nullptr;
        for (auto& k : par->kids) {
            if (k.get() == e) break;
            if (k->type == Node::T::Element) prev = k.get();
        }
        return prev && match_at(s, idx - 1, prev);
    }
    if (comb == '~') {
        for (auto& k : par->kids) {
            if (k.get() == e) break;
            if (k->type == Node::T::Element && match_at(s, idx - 1, k.get())) return true;
        }
    }
    return false;
}


namespace {
// Substitutes the var() functions of v into out (CSS Variables 1, 3). A custom property that is not set is the
// guaranteed-invalid value, and so is one in a cycle of references (2.3), its fallbacks notwithstanding: a var() of
// one takes its own fallback, and without one the whole value is invalid (false). `cycle` names the property a
// reference found the cycle at, while the failure goes back up to it.
bool subst_into(std::string_view v, const Style& s, std::vector<std::string>& chain, std::string& cycle, std::string& out) {
    size_t i = 0;
    while (i < v.size()) {
        size_t p = v.find("var(", i);
        if (p == npos) {
            out.append(v.substr(i));
            break;
        }
        out.append(v.substr(i, p - i));
        size_t j = p + 4, k = j;
        int d = 1;
        for (; k < v.size(); ++k) {
            if (v[k] == '(') ++d;
            if (v[k] == ')' && --d == 0) break;
        }
        std::string_view inner = v.substr(j, k - j);
        size_t comma = inner.find(',');
        std::string name(trim(inner.substr(0, comma)));
        i = k < v.size() ? k + 1 : k;
        if (std::find(chain.begin(), chain.end(), name) != chain.end()) {
            cycle = name;
            return false;
        }
        const std::string* found = s.vars ? s.vars->find(name) : nullptr;
        if (!found && g_properties)  // (a registered property nothing set has its initial value)
            if (auto r = g_properties->find(name); r != g_properties->end() && !r->second.initial.empty()) found = &r->second.initial;
        std::string value;
        bool valid = false;
        if (found && chain.size() < 32) {
            chain.push_back(name);
            valid = subst_into(*found, s, chain, cycle, value);
            chain.pop_back();
            if (!valid && !cycle.empty()) {
                if (cycle != name) return false;  // this one is in the cycle as well
                cycle.clear();                    // the cycle closes here: the reference to it takes its fallback
            }
        }
        if (!valid) {
            if (comma == npos) return false;
            value.clear();
            if (!subst_into(trim(inner.substr(comma + 1)), s, chain, cycle, value)) return false;
        }
        out += value;
    }
    return true;
}
}  // namespace

// The value with its var() functions substituted, or "" when that makes it invalid at computed-value time
std::string subst_vars(std::string_view v, const Style& s, int) {
    std::vector<std::string> chain;
    std::string cycle, out;
    return subst_into(v, s, chain, cycle, out) ? out : std::string();
}

bool inherited_prop(std::string_view p) {
    return p == "color" || p == "fill" || p == "stroke" || istarts(p, "fill-") || istarts(p, "stroke-") || istarts(p, "font") || p == "line-height" || p == "text-align" || p == "white-space" ||
           istarts(p, "list-style") || p == "text-transform" || p == "visibility" || istarts(p, "text-decoration") ||
           p == "letter-spacing" || p == "word-spacing" || p == "text-indent" || p == "overflow-wrap" || p == "word-wrap" ||
           p == "word-break" || p == "border-spacing" || p == "-webkit-border-horizontal-spacing" || p == "-webkit-border-vertical-spacing";
}

void copy_prop(Style& d, const Style& s, std::string_view p) {
    if (p == "color") d.color = s.color;
    else if (istarts(p, "background")) {
        if (p == "background" || p == "background-color") d.bg = s.bg;
        if (p != "background-color") d.bgImages = s.bgImages;
    }
    else if (p == "font-size") {
        d.fontSize = s.fontSize;
        d.fontKw = s.fontKw;
    }
    else if (p == "font-weight") d.weight = s.weight;
    else if (p == "font-style") d.italic = s.italic;
    else if (p == "font-family") d.family = s.family;
    else if (p == "font") {
        d.fontSize = s.fontSize;
        d.fontKw = s.fontKw;
        d.weight = s.weight;
        d.italic = s.italic;
        d.family = s.family;
        d.lhPx = s.lhPx;
        d.lhFactor = s.lhFactor;
    } else if (p == "line-height") {
        d.lhPx = s.lhPx;
        d.lhFactor = s.lhFactor;
    } else if (p == "text-align") d.textAlign = s.textAlign;
    else if (p == "display") d.display = s.display;
    else if (p == "visibility") d.hidden = s.hidden, d.invisible = s.invisible;
    else if (p == "pointer-events") d.noPointer = s.noPointer;
    else if (p == "white-space") d.whiteSpace = s.whiteSpace;
    else if (istarts(p, "text-decoration")) {
        d.underline = s.underline;
        d.strike = s.strike;
    } else if (istarts(p, "list-style")) d.listStyle = s.listStyle, d.listImage = s.listImage;
    else if (p == "text-transform") d.textTransform = s.textTransform;
    else if (p == "letter-spacing") d.letterSpacing = s.letterSpacing;
    else if (p == "border-spacing") std::copy(s.borderSpacing, s.borderSpacing + 2, d.borderSpacing);
    else if (p == "-webkit-border-horizontal-spacing" || p == "-webkit-border-vertical-spacing") d.borderSpacing[p[15] == 'v'] = s.borderSpacing[p[15] == 'v'];
    else if (p == "word-spacing") d.wordSpacing = s.wordSpacing;
    else if (p == "text-indent") d.textIndent = s.textIndent;
    else if (p == "overflow-wrap" || p == "word-wrap") d.overflowWrap = s.overflowWrap;
    else if (p == "word-break") d.wordBreak = s.wordBreak;
    else if (p == "text-overflow") d.textOverflow = s.textOverflow;
    else if (p == "aspect-ratio") d.aspectRatio = s.aspectRatio;
    else if (p == "object-fit") d.objectFit = s.objectFit;
    else if (p == "object-position") std::copy(s.objectPos, s.objectPos + 2, d.objectPos);
    else if (p == "vertical-align") {
        d.vAlign = s.vAlign;
        d.vAlignLen = s.vAlignLen;
    }
    else if (p == "box-sizing") d.borderBox = s.borderBox;
    else if (istarts(p, "margin")) std::copy(s.margin, s.margin + 4, d.margin);
    else if (istarts(p, "padding")) std::copy(s.padding, s.padding + 4, d.padding);
    else if (int corner = radius_corner(p); corner == -1) d.radii = s.radii;
    else if (corner >= 0) {
        Radii r = d.radii ? *d.radii : Radii{};
        static const Radii square;
        const Radii& from = s.radii ? *s.radii : square;
        r.x[corner] = from.x[corner];
        r.y[corner] = from.y[corner];
        d.radii = kept_radii(r);
    } else if (istarts(p, "border")) {  // the sides and parts it names: border, border-top, border-width, border-top-color ...
        static const char* const sides[] = {"top", "right", "bottom", "left"};
        std::string_view part = p.substr(6);
        int only = -1;
        for (int i = 0; i < 4 && only < 0; ++i)
            if (part.size() > strlen(sides[i]) && part[0] == '-' && part.substr(1, strlen(sides[i])) == sides[i] &&
                (part.size() == 1 + strlen(sides[i]) || part[1 + strlen(sides[i])] == '-'))
                only = i, part.remove_prefix(1 + strlen(sides[i]));
        for (int i = 0; i < 4; ++i) {
            if (only >= 0 && i != only) continue;
            if (part.empty() || part == "-width") d.border[i] = s.border[i];
            if (part.empty() || part == "-style") d.borderStyle[i] = s.borderStyle[i];
            if (part.empty() || part == "-color") d.borderColor[i] = s.borderColor[i];
        }
    } else if (p == "width") d.width = s.width, d.widthKw = s.widthKw;
    else if (p == "height") d.height = s.height, d.heightKw = s.heightKw;
    else if (p == "min-width") d.minWidth = s.minWidth;
    else if (p == "max-width") d.maxWidth = s.maxWidth;
    else if (p == "min-height") d.minHeight = s.minHeight;
    else if (p == "max-height") d.maxHeight = s.maxHeight;
    else if (p == "position") d.position = s.position;
    else if (p == "transform") d.transform = s.transform;
    else if (p == "fill") d.fill = s.fill;
    else if (p == "stroke") d.stroke = s.stroke;
    else if (p == "stroke-width") d.strokeWidth = s.strokeWidth;
    else if (p == "fill-rule") d.fillEvenOdd = s.fillEvenOdd;
    else if (p == "fill-opacity") d.fillOpacity = s.fillOpacity;
    else if (p == "stroke-opacity") d.strokeOpacity = s.strokeOpacity;
    else if (p == "transform-origin") std::copy(s.transformOrigin, s.transformOrigin + 2, d.transformOrigin), d.transformOriginZ = s.transformOriginZ;
    else if (p == "translate") d.translate = s.translate;
    else if (p == "rotate") d.rotate = s.rotate;
    else if (p == "scale") d.scale = s.scale;
    else if (p == "perspective") d.perspective = s.perspective;
    else if (p == "perspective-origin") std::copy(s.perspectiveOrigin, s.perspectiveOrigin + 2, d.perspectiveOrigin);
    else if (p == "transform-style") d.preserve3d = s.preserve3d;
    else if (p == "backface-visibility") d.backfaceHidden = s.backfaceHidden;
    else if (p == "top" || p == "right" || p == "bottom" || p == "left" || p == "inset") std::copy(s.inset, s.inset + 4, d.inset);
    else if (p == "z-index") {
        d.zIndex = s.zIndex;
        d.zAuto = s.zAuto;
    } else if (istarts(p, "overflow")) d.overflow = s.overflow;
    else if (p == "float") d.floatSide = s.floatSide;
    else if (p == "clear") d.clear = s.clear;
    else if (p == "flex") {
        d.flexGrow = s.flexGrow;
        d.flexShrink = s.flexShrink;
        d.flexBasis = s.flexBasis;
    } else if (p == "flex-direction") d.flexDir = s.flexDir;
    else if (p == "order") d.order = s.order;
    else if (p == "flex-wrap") d.flexWrap = s.flexWrap;
    else if (p == "justify-content") {
        d.justify = s.justify;
        d.justifyNormal = s.justifyNormal;
    } else if (p == "align-content") {
        d.alignContent = s.alignContent;
        d.alignContentNormal = s.alignContentNormal;
    } else if (p == "align-items") d.alignItems = s.alignItems;
    else if (p == "align-self") d.alignSelf = s.alignSelf;
    else if (p == "justify-items") d.justifyItems = s.justifyItems;
    else if (p == "justify-self") d.justifySelf = s.justifySelf;
    else if (p == "clip-path") d.clipPath = s.clipPath;
    else if (p == "filter") d.filter = s.filter;
    else if (p == "backdrop-filter") d.backdropFilter = s.backdropFilter;
    else if (istarts(p, "animation")) {
        d.animLists = s.animLists;
        d.animated = s.animated;
    } else if (istarts(p, "transition")) d.transitionLists = s.transitionLists;
    else if (p == "box-shadow") d.boxShadow = s.boxShadow;
    else if (p == "text-shadow") d.textShadow = s.textShadow;
    else if (istarts(p, "outline")) {
        d.outlineStyle = s.outlineStyle;
        d.outlineWidth = s.outlineWidth;
        d.outlineOffset = s.outlineOffset;
        d.outlineColor = s.outlineColor;
    }
    else if (istarts(p, "grid-row") || istarts(p, "grid-column") || p == "grid-area") {
        std::copy(s.gridRow, s.gridRow + 2, d.gridRow);
        std::copy(s.gridCol, s.gridCol + 2, d.gridCol);
    } else if (istarts(p, "grid")) d.grid = s.grid;
    else if (p == "gap" || p == "row-gap" || p == "column-gap") {
        d.gapRow = s.gapRow;
        d.gapCol = s.gapCol;
        d.columnGapNormal = s.columnGapNormal;
        d.rowGapNormal = s.rowGapNormal;
    } else if (istarts(p, "column") || p == "columns") {
        d.columnCount = s.columnCount;
        d.columnWidth = s.columnWidth;
        d.columnRuleWidth = s.columnRuleWidth;
        d.columnRuleStyle = s.columnRuleStyle;
        d.columnRuleColor = s.columnRuleColor;
        d.columnFillAuto = s.columnFillAuto;
        d.columnSpanAll = s.columnSpanAll;
    }
}

void inherit(Style& s, const Style& p) {
    s.alpha = p.alpha;
    s.fill = p.fill;
    s.stroke = p.stroke;
    s.strokeWidth = p.strokeWidth;
    s.fillEvenOdd = p.fillEvenOdd;
    s.fillOpacity = p.fillOpacity;
    s.strokeOpacity = p.strokeOpacity;
    s.color = p.color;
    s.textShadow = p.textShadow;
    s.fontSize = p.fontSize;
    s.fontKw = p.fontKw;
    s.weight = p.weight;
    s.italic = p.italic;
    s.family = p.family;
    s.lhPx = p.lhPx;
    s.lhFactor = p.lhFactor;
    s.textAlign = p.textAlign;
    s.rtl = p.rtl;
    s.writingMode = p.writingMode;
    s.centerBlocks = p.centerBlocks;
    s.underline = p.underline;
    s.strike = p.strike;
    s.whiteSpace = p.whiteSpace;
    s.listStyle = p.listStyle;
    s.listImage = p.listImage;
    s.textTransform = p.textTransform;
    s.letterSpacing = p.letterSpacing;
    s.wordSpacing = p.wordSpacing;
    std::copy(p.borderSpacing, p.borderSpacing + 2, s.borderSpacing);
    s.textIndent = p.textIndent;
    s.overflowWrap = p.overflowWrap;
    s.wordBreak = p.wordBreak;
    s.hidden = p.hidden;
    s.invisible = p.invisible;
    s.noPointer = p.noPointer;
    s.vars = p.vars;
    s.inheritedKw = p.inheritedKw;
    s.selColor = p.selColor;
    s.selBg = p.selBg;
    s.selStyled = p.selStyled;
    s.highlights = p.highlights;
}


namespace {
// The keyword properties kept for scripts, whether they are inherited, and their initial values
struct KeptKeyword {
    const char* name;
    bool inherited;
    const char* initial;
};
const KeptKeyword kKeptKeywords[] = {
    {"font-family", true, ""}, {"cursor", true, "auto"}, {"direction", true, "ltr"}, {"writing-mode", true, "horizontal-tb"},
    {"list-style-position", true, "outside"}, {"border-collapse", true, "separate"}, {"user-select", false, "auto"},
    {"table-layout", false, "auto"}, {"isolation", false, "auto"}, {"mix-blend-mode", false, "normal"},
    {"overflow-x", false, "visible"}, {"overflow-y", false, "visible"},
    {"container-type", false, "normal"}, {"container-name", false, "none"}, {"unicode-bidi", false, "normal"},
    {"text-anchor", true, "start"}, {"dominant-baseline", true, "auto"}, {"transform-box", false, "view-box"}};
const KeptKeyword* kept_keyword(std::string_view prop) {
    for (const KeptKeyword& k : kKeptKeywords)
        if (prop == k.name) return &k;
    return nullptr;
}
void set_keyword(Style& s, const KeptKeyword& k, const std::string* value) {  // null: back to the initial value
    set_kept(k.inherited ? s.inheritedKw : s.ownKw, k.name, value);
}
// A font-family list as getComputedStyle serializes it: names separated by ", ", strings in double quotes
std::string family_list(std::string_view v) {
    std::string out;
    size_t i = 0;
    while (i < v.size()) {
        size_t start = i;
        char quote = 0;
        for (; i < v.size(); ++i) {
            if (quote) {
                if (v[i] == quote) quote = 0;
            } else if (v[i] == '"' || v[i] == '\'') quote = v[i];
            else if (v[i] == ',') break;
        }
        std::string_view item = trim(v.substr(start, i - start));
        ++i;
        if (item.empty()) continue;
        if (!out.empty()) out += ", ";
        if (item.front() == '"' || item.front() == '\'') {
            std::string_view name = item.substr(1, item.size() >= 2 && item.back() == item.front() ? item.size() - 2 : item.size() - 1);
            bool ident = !name.empty() && !isdigit_(name[0]) && name[0] != '-';
            for (char c : name) ident = ident && (isalnum_(c) || c == '-' || c == '_' || (unsigned char)c >= 0x80);
            static const char* const generic[] = {"serif", "sans-serif", "monospace", "cursive", "fantasy", "system-ui", "inherit", "initial", "unset", "default"};
            for (const char* g : generic) ident = ident && lower(std::string(name)) != g;
            if (ident) out += name;
            else {
                out += '"';
                out += name;
                out += '"';
            }
        } else {
            bool space = false;
            for (char c : item) {
                if (isws(c)) space = true;
                else {
                    if (space && !out.empty() && out.back() != ' ') out += ' ';
                    space = false;
                    out += c;
                }
            }
        }
    }
    return out;
}
}  // namespace


bool parse_display(const std::string& v, Display& d) {
    if (v == "none") d = Display::None;
    // (with the Compatibility Standard's -webkit- forms)
    else if (in(v, {"flex", "block flex", "-webkit-box", "-webkit-flex"})) d = Display::Flex;
    else if (in(v, {"inline-flex", "inline flex", "-webkit-inline-box", "-webkit-inline-flex"})) d = Display::InlineFlex;
    else if (v == "grid" || v == "block grid") d = Display::Grid;
    else if (v == "inline-grid" || v == "inline grid") d = Display::InlineGrid;
    else if (in(v, {"block", "flow", "flow-root", "block flow", "table-caption", "block flow-root"}))
        d = Display::Block;
    else if (v == "contents") d = Display::Contents;
    else if (in(v, {"inline", "inline flow", "ruby", "ruby-text"})) d = Display::Inline;
    else if (in(v, {"inline-block", "inline flow-root"})) d = Display::InlineBlock;
    else if (v == "list-item" || v == "block list-item") d = Display::ListItem;
    else if (v == "table" || v == "inline-table") d = Display::Table;
    else if (in(v, {"table-row-group", "table-header-group", "table-footer-group"})) d = Display::RowGroup;
    else if (v == "table-row") d = Display::Row;
    else if (v == "table-cell") d = Display::Cell;
    else if (v == "table-column" || v == "table-column-group") d = Display::None;
    else return false;
    return true;
}

bool font_size(const std::string& v, float pfs, float& out) {
    static const std::pair<const char*, float> kw[] = {{"xx-small", 9.f},  {"x-small", 10.f},  {"small", 13.f},     {"medium", 16.f},
                                                       {"large", 18.f},    {"x-large", 24.f},  {"xx-large", 32.f},  {"xxx-large", 48.f}};
    for (auto& k : kw)
        if (v == k.first) {
            out = k.second;
            return true;
        }
    if (v == "smaller") {
        out = pfs / 1.2f;
        return true;
    }
    if (v == "larger") {
        out = pfs * 1.2f;
        return true;
    }
    Len l;
    if (!parse_len(v, pfs, l, false)) return false;
    if (l.u == Len::Px) out = l.v;
    else if (l.u == Len::Pct) out = pfs * l.v / 100.f + l.off;
    else return false;
    if (out < 0) return false;
    out = std::min(out, 1000.f);
    return true;
}

// font-size, keeping how the size relates to the absolute-size keywords: a keyword sets the factor, em, % and the
// relative keywords scale the parent's, and anything else (a length, calc()) ends it
bool apply_font_size(Style& s, const Style& parent, const std::string& v) {
    float px;
    if (!font_size(v, parent.fontSize, px)) return false;
    s.fontSize = px;
    bool keyword = !v.empty() && isalpha_(v[0]) && v != "smaller" && v != "larger";
    bool em = v.size() > 2 && v.compare(v.size() - 2, 2, "em") == 0 && v.compare(v.size() - 3, 3, "rem") != 0;
    bool relative = v == "smaller" || v == "larger" || (v.find('(') == std::string::npos && (v.back() == '%' || em));
    if (keyword) s.fontKw = px / 16.f;
    else if (relative && parent.fontSize > 0) s.fontKw = parent.fontKw * px / parent.fontSize;
    else s.fontKw = 0;
    return true;
}
// Once font-family is known: a keyword-derived size is the factor of this family's medium
void resolve_keyword_font_size(Style& s) {
    if (s.fontKw <= 0) return;
    const std::string* family = style_keyword(s, "font-family");
    s.fontSize = s.fontKw * (family && *family == "monospace" ? 13.f : 16.f);
}

void apply_line_height(Style& s, const std::string& lv) {
    if (lv == "normal") {
        s.lhPx = -1;
        s.lhFactor = 1.2f;
        return;
    }
    float v;
    std::string_view u;
    if (parse_num(lv, v, u) && u.empty()) {
        s.lhPx = -1;
        s.lhFactor = std::max(0.f, v);
        return;
    }
    Len l;
    if (parse_len(lv, s.fontSize, l, false)) {
        if (l.u == Len::Px) s.lhPx = std::max(0.f, l.v);
        else if (l.u == Len::Pct) s.lhPx = s.fontSize * l.v / 100.f;
    }
}

std::wstring resolve_family(std::string_view list) {
    if (StyleEngine::fontResolver) return StyleEngine::fontResolver(list);
    return L"Times New Roman";
}

// The one overflow value layout uses, from the two axes: what scrolls, then what hides, then what clips
uint8_t overflow_of(const Style& s) {
    uint8_t o = 0;
    for (const char* axis : {"overflow-x", "overflow-y"}) {
        const std::string& v = *style_keyword(s, axis);
        uint8_t a = v == "auto" || v == "scroll" || v == "overlay" ? 2 : v == "hidden" ? 1 : v == "clip" ? 3 : 0;
        auto rank = [](uint8_t x) { return x == 2 ? 3 : x == 1 ? 2 : x == 3 ? 1 : 0; };
        if (rank(a) > rank(o)) o = a;
    }
    return o;
}

// mask and its longhands (CSS Masking 1, 7), and their -webkit- forms: background layers in all but their origin,
// the border box. mask-mode and mask-composite keep their initial values: the alpha of each layer, added.
void apply_mask(Style& s, std::string_view prop, const std::string& val, float fs) {
    std::string_view name = prop.substr(prop[0] == '-' ? 8 : 0);  // without "-webkit-"
    auto bg = std::make_shared<Background>();
    if (name == "mask") {
        std::string layers;  // the layers without the mask-mode and mask-composite keywords: background ones
        for (std::string_view layer : split_top(val, ',')) {
            std::string kept;
            for (const std::string& t : tokens(layer))
                if (!in(lower(t), {"alpha", "luminance", "match-source", "add", "subtract", "intersect", "exclude", "no-clip"}))
                    kept += (kept.empty() ? "" : " ") + t;
            layers += (layers.empty() ? "" : ", ") + kept;
        }
        Color color;
        bool hasColor = false;
        if (!parse_background(layers, fs, *bg, color, hasColor) || hasColor) return;
    } else if (name == "mask-image" || name == "mask-size" || name == "mask-position" || name == "mask-position-x" ||
               name == "mask-position-y" || name == "mask-repeat" || name == "mask-origin" || name == "mask-clip") {
        if (s.mask) *bg = *s.mask;
        std::string value = val;
        if (name == "mask-origin" || name == "mask-clip") {  // the SVG boxes are the border box for an HTML element
            for (const char* svgBox : {"fill-box", "stroke-box", "view-box"})
                for (size_t at; (at = value.find(svgBox)) != std::string::npos;) value.replace(at, std::string_view(svgBox).size(), "border-box");
        }
        if (!apply_bg_longhand("background-" + std::string(name.substr(5)), trim(value), fs, *bg)) return;
    } else {
        return;
    }
    if (bg->origin.empty()) bg->origin.push_back(0);
    s.mask = std::move(bg);
}

// The font shorthand sets font-family too, which scripts read back as the list it was given
void set_family_list(Style& s, std::string_view families) {
    std::string list = family_list(families);
    set_keyword(s, *kept_keyword("font-family"), &list);
}
bool font_shorthand(Style& s, const Style& parent, const std::string& val) {
    std::string lv = lower(trim(val));
    if (in(lv, {"caption", "icon", "menu", "message-box", "small-caption", "status-bar"})) {
        s.family = resolve_family("system-ui");
        set_family_list(s, "system-ui");
        s.fontSize = 13.33f;
        return true;
    }
    auto T = tokens(val);
    bool italic = false;
    uint16_t w = 400;
    size_t i = 0;
    bool ok = false;
    for (; i < T.size(); ++i) {
        std::string t = lower(T[i]);
        if (t == "italic" || t == "oblique") {
            italic = true;
            continue;
        }
        if (t == "normal" || t == "small-caps" || contains(t, "condensed") || contains(t, "expanded")) continue;
        if (t == "bold" || t == "bolder") {
            w = 700;
            continue;
        }
        if (t == "lighter") {
            w = 300;
            continue;
        }
        if (t.size() == 3 && isdigit_(t[0]) && t[1] == '0' && t[2] == '0') {
            w = (uint16_t)atoi(t.c_str());
            continue;
        }
        std::string sz = t, lh;
        size_t sl = t.find('/');
        if (sl != std::string::npos) {
            sz = t.substr(0, sl);
            lh = t.substr(sl + 1);
            if (lh.empty() && i + 1 < T.size()) lh = lower(T[++i]);
        } else if (i + 1 < T.size() && T[i + 1][0] == '/') {
            lh = lower(T[++i].substr(1));
            if (lh.empty() && i + 1 < T.size()) lh = lower(T[++i]);
        }
        if (!apply_font_size(s, parent, sz)) return false;
        s.italic = italic;
        s.weight = w;
        s.lhPx = -1;
        s.lhFactor = 1.2f;
        if (!lh.empty()) apply_line_height(s, lh);
        ++i;
        ok = true;
        break;
    }
    if (!ok) return false;
    std::string fam;
    for (; i < T.size(); ++i) {
        if (!fam.empty()) fam += ' ';
        fam += T[i];
    }
    if (fam.empty()) return false;
    s.family = resolve_family(fam);
    set_family_list(s, fam);
    return true;
}


void set4(Len* arr, const std::vector<std::string>& t, float fs, bool allowAuto) {
    size_t n = t.size();
    if (n < 1 || n > 4) return;
    Len v[4];
    for (size_t i = 0; i < n; ++i)
        if (!parse_len(t[i], fs, v[i], allowAuto)) return;
    arr[0] = v[0];
    arr[1] = n > 1 ? v[1] : v[0];
    arr[2] = n > 2 ? v[2] : v[0];
    arr[3] = n > 3 ? v[3] : arr[1];
}

bool parse_bw(std::string_view s, float fs, float& w) {
    if (s == "thin") w = 1;
    else if (s == "medium") w = 3;
    else if (s == "thick") w = 5;
    else {
        Len x;
        if (!parse_len(s, fs, x, false) || x.u != Len::Px) return false;
        w = std::max(0.f, x.v);
    }
    return true;
}

int parse_bs(std::string_view s) {  // a border's line style (LineStyle), or -1
    for (int i = LS_None; i <= LS_Hidden; ++i)
        if (s == kLineStyles[i]) return i;
    return -1;
}

bool parse_color_cc(std::string_view t, Color& c) {
    if (t == "currentcolor") {
        c = {0, 0, 0, -1};
        return true;
    }
    return parse_color(t, c);
}

void border_side(Style& s, int side, const std::vector<std::string>& T) {
    float w = 3;
    int st = 0;
    Color c{0, 0, 0, -1};
    for (auto& t : T) {
        int b = parse_bs(t);
        if (b >= 0) {
            st = b;
            continue;
        }
        float bw;
        if (parse_bw(t, s.fontSize, bw)) {
            w = bw;
            continue;
        }
        Color cc;
        if (parse_color_cc(t, cc)) c = cc;
    }
    s.border[side] = w;
    s.borderStyle[side] = (uint8_t)st;
    s.borderColor[side] = c;
}

int side_of(std::string_view s) {
    if (s == "top" || s == "block-start") return 0;
    if (s == "right" || s == "inline-end") return 1;
    if (s == "bottom" || s == "block-end") return 2;
    if (s == "left" || s == "inline-start") return 3;
    return -1;
}

int list_kw(std::string_view t) {
    if (t == "disc") return 0;
    if (t == "circle") return 1;
    if (t == "square") return 2;
    if (t == "decimal") return 3;
    if (t == "decimal-leading-zero") return 9;
    if (t == "lower-greek") return 10;
    if (t == "none") return 4;
    if (t == "lower-alpha" || t == "lower-latin") return 5;
    if (t == "upper-alpha" || t == "upper-latin") return 6;
    if (t == "lower-roman") return 7;
    if (t == "upper-roman") return 8;
    if (t == "disclosure-open") return 11;
    if (t == "disclosure-closed") return 12;
    return -1;
}

// ---- CSS Grid 1, section 7: track lists, areas and placement
// The component values of a track list, with each [line names] kept as one token
std::vector<std::string> grid_tokens(std::string_view v) {
    std::vector<std::string> out;
    for (auto& t : tokens(v)) {
        if (!out.empty() && out.back()[0] == '[' && out.back().back() != ']') out.back() += " " + t;
        else out.push_back(t);
    }
    return out;
}
bool parse_breadth(std::string_view t, float fs, GridBreadth& b) {
    std::string l = lower(t);
    float n;
    std::string_view u;
    if (l == "auto") b.k = GridBreadth::Auto;
    else if (l == "min-content") b.k = GridBreadth::MinContent;
    else if (l == "max-content") b.k = GridBreadth::MaxContent;
    else if (parse_num(l, n, u) && u == "fr" && n >= 0) {
        b.k = GridBreadth::Fr;
        b.fr = n;
    } else if (parse_len(l, fs, b.len, false) && b.len.definite() && b.len.v >= 0) b.k = GridBreadth::Length;
    else return false;
    return true;
}
bool parse_track(std::string_view t, float fs, GridTrack& tr) {
    std::string l = lower(t);
    if (istarts(l, "minmax(") && l.back() == ')') {
        auto args = split_top(std::string_view(l).substr(7, l.size() - 8), ',');
        return args.size() == 2 && parse_breadth(trim(args[0]), fs, tr.min) && tr.min.k != GridBreadth::Fr &&
               parse_breadth(trim(args[1]), fs, tr.max);
    }
    if (istarts(l, "fit-content(") && l.back() == ')') {
        tr.min.k = GridBreadth::Auto;
        tr.max.k = GridBreadth::MaxContent;
        return parse_len(std::string_view(l).substr(12, l.size() - 13), fs, tr.fitContent, false) && tr.fitContent.definite();
    }
    if (!parse_breadth(l, fs, tr.max)) return false;
    tr.min = tr.max;
    if (tr.max.k == GridBreadth::Fr) tr.min = GridBreadth{};  // a flexible track has an automatic minimum
    return true;
}
std::vector<std::string> line_names(std::string_view t) {  // "[a b]"
    std::vector<std::string> out;
    for (auto& n : tokens(t.substr(1, t.size() - 2))) out.push_back(n);
    return out;
}
// <fixed-size> (CSS Grid 1, 7.2.2): a length or percentage, or minmax() with one at either end
bool fixed_size(const GridTrack& t) {
    return t.min.k == GridBreadth::Length || t.max.k == GridBreadth::Length;
}
// grid-template-columns / -rows (7.2): "none" or a track list with names, repeat(n, ...) and one repeat(auto-fill
// or auto-fit, ...) of fixed tracks
bool parse_track_list(std::string_view v, float fs, GridTrackList& out, bool allowRepeat = true) {
    out = GridTrackList{};
    if (lower(trim(v)) == "none") return true;
    auto toks = grid_tokens(v);
    if (allowRepeat && !toks.empty() && lower(toks[0]) == "subgrid") {  // subgrid <line-name-list>? (CSS Grid 2, 7.2)
        out.subgrid = true;
        out.names.clear();
        for (size_t i = 1; i < toks.size(); ++i) {
            const std::string& t = toks[i];
            std::string l = lower(t);
            if (t[0] == '[' && t.back() == ']') {
                out.names.push_back(line_names(t));
            } else if (istarts(l, "repeat(") && l.back() == ')') {  // repeat(<integer> | auto-fill, <line-names>+)
                std::string inner = t.substr(7, t.size() - 8);
                size_t comma = inner.find(',');
                if (comma == std::string::npos) return false;
                std::string count = lower(trim(std::string_view(inner).substr(0, comma)));
                std::vector<std::vector<std::string>> sets;
                for (auto& s : grid_tokens(std::string_view(inner).substr(comma + 1))) {
                    if (s[0] != '[' || s.back() != ']') return false;
                    sets.push_back(line_names(s));
                }
                if (sets.empty()) return false;
                if (count == "auto-fill") {
                    if (out.autoAt >= 0) return false;
                    out.autoAt = (int)out.names.size();
                    out.autoNames = sets;
                    continue;
                }
                int n = atoi(count.c_str());
                if (n < 1 || n > 10000 || count.find_first_not_of("0123456789", count[0] == '+') != std::string::npos) return false;
                for (int k = 0; k < n; ++k) out.names.insert(out.names.end(), sets.begin(), sets.end());
            } else {
                return false;
            }
        }
        return true;
    }
    bool names = false, flexible = false;  // (whether the last token was line names; whether a track is not fixed)
    for (auto& t : toks) {
        std::string l = lower(t);
        bool wereNames = std::exchange(names, false);
        if (t[0] == '[') {
            if (t.back() != ']' || wereNames) return false;  // (one set of names between two tracks)
            for (auto& n : line_names(t)) out.names.back().push_back(n);
            names = true;
        } else if (istarts(l, "repeat(") && l.back() == ')') {
            if (!allowRepeat) return false;
            std::string inner = t.substr(7, t.size() - 8);
            size_t comma = inner.find(',');
            if (comma == std::string::npos) return false;
            std::string count = lower(trim(std::string_view(inner).substr(0, comma)));
            GridTrackList sub;
            if (!parse_track_list(std::string_view(inner).substr(comma + 1), fs, sub, false) || sub.tracks.empty()) return false;
            if (count == "auto-fill" || count == "auto-fit") {
                if (out.autoAt >= 0 || flexible || !std::all_of(sub.tracks.begin(), sub.tracks.end(), fixed_size)) return false;
                out.autoAt = (int)out.tracks.size();
                out.autoFit = count == "auto-fit";
                out.autoTracks = sub.tracks;
                out.autoNames = sub.names;
                out.names.push_back({});  // the line after the group
                continue;
            }
            int n = atoi(count.c_str());
            if (n < 1 || n > 10000 || count.find_first_not_of("0123456789", count[0] == '+') != std::string::npos) return false;
            flexible = flexible || !std::all_of(sub.tracks.begin(), sub.tracks.end(), fixed_size);
            for (int k = 0; k < n; ++k) {
                for (auto& nm : sub.names[0]) out.names.back().push_back(nm);
                for (size_t i = 0; i < sub.tracks.size(); ++i) {
                    out.tracks.push_back(sub.tracks[i]);
                    out.names.push_back(sub.names[i + 1]);
                }
            }
        } else {
            GridTrack tr;
            if (!parse_track(t, fs, tr)) return false;
            flexible = flexible || !fixed_size(tr);
            out.tracks.push_back(tr);
            out.names.push_back({});
        }
    }
    // with an automatic repeat, every track is of a fixed size
    return (!out.tracks.empty() || out.autoAt >= 0) && !(flexible && out.autoAt >= 0);
}
bool parse_auto_tracks(std::string_view v, float fs, std::vector<GridTrack>& out) {  // grid-auto-columns / -rows
    std::vector<GridTrack> r;
    for (auto& t : tokens(v)) {
        GridTrack tr;
        if (!parse_track(t, fs, tr)) return false;
        r.push_back(tr);
    }
    if (r.empty()) return false;
    out = std::move(r);
    return true;
}
// grid-template-areas (7.3): each string a row, each name a cell, "." an empty cell; every name a rectangle
bool parse_areas(std::string_view v, GridTemplate& g) {
    g.areas.clear();
    g.areaRows = g.areaCols = 0;
    if (lower(trim(v)) == "none") return true;
    std::vector<std::vector<std::string>> rows;
    for (auto& t : tokens(v)) {
        if (t.size() < 2 || (t[0] != '"' && t[0] != '\'')) return false;
        std::vector<std::string> cells;
        std::string inner = t.substr(1, t.size() - 2);
        size_t i = 0;
        while (i < inner.size()) {
            if (isws(inner[i])) { ++i; continue; }
            size_t st = i;
            if (inner[i] == '.') {
                while (i < inner.size() && inner[i] == '.') ++i;
                cells.push_back("");
            } else {
                while (i < inner.size() && !isws(inner[i]) && inner[i] != '.') ++i;
                cells.push_back(inner.substr(st, i - st));
            }
        }
        if (!rows.empty() && cells.size() != rows[0].size()) return false;
        if (cells.empty()) return false;
        rows.push_back(std::move(cells));
    }
    std::vector<GridArea> areas;
    for (int r = 0; r < (int)rows.size(); ++r)
        for (int c = 0; c < (int)rows[r].size(); ++c) {
            const std::string& n = rows[r][c];
            if (n.empty()) continue;
            auto it = std::find_if(areas.begin(), areas.end(), [&](const GridArea& a) { return a.name == n; });
            if (it == areas.end()) areas.push_back({n, r, c, r + 1, c + 1});
            else {
                it->row1 = std::max(it->row1, r + 1);
                it->col0 = std::min(it->col0, c);
                it->col1 = std::max(it->col1, c + 1);
            }
        }
    for (auto& a : areas)  // a name that does not fill its rectangle makes the declaration invalid
        for (int r = a.row0; r < a.row1; ++r)
            for (int c = a.col0; c < a.col1; ++c)
                if (rows[r][c] != a.name) return false;
    g.areas = std::move(areas);
    g.areaRows = (int)rows.size();
    g.areaCols = rows.empty() ? 0 : (int)rows[0].size();
    return true;
}
// grid-template (7.4): none, <rows> / <columns>, or rows of area strings, each with its height
bool parse_grid_template(std::string_view v, float fs, GridTemplate& g) {
    g.cols = g.rows = GridTrackList{};
    g.areas.clear();
    g.areaRows = g.areaCols = 0;
    if (lower(trim(v)) == "none") return true;
    auto parts = split_top(v, '/');
    if (parts.size() > 2) return false;
    if (v.find('"') == std::string_view::npos && v.find('\'') == std::string_view::npos)
        return parts.size() == 2 && parse_track_list(parts[0], fs, g.rows) && parse_track_list(parts[1], fs, g.cols);
    std::string strings;
    GridTrackList rows;
    bool pendingRow = false;
    for (auto& t : grid_tokens(parts[0])) {
        if (t[0] == '"' || t[0] == '\'') {
            if (pendingRow) {
                rows.tracks.push_back(GridTrack{});
                rows.names.push_back({});
            }
            strings += t + " ";
            pendingRow = true;
        } else if (t[0] == '[') {
            for (auto& n : line_names(t)) rows.names.back().push_back(n);
        } else {
            GridTrack tr;
            if (!pendingRow || !parse_track(t, fs, tr)) return false;
            rows.tracks.push_back(tr);
            rows.names.push_back({});
            pendingRow = false;
        }
    }
    if (pendingRow) {
        rows.tracks.push_back(GridTrack{});
        rows.names.push_back({});
    }
    if (!parse_areas(strings, g)) return false;
    g.rows = std::move(rows);
    return parts.size() == 1 || parse_track_list(parts[1], fs, g.cols, false);
}
// grid (7.8): a grid-template, or auto-flow on one side with the auto tracks of the other axis
bool parse_grid(std::string_view v, float fs, GridTemplate& g) {
    g = GridTemplate{};
    std::string l = lower(v);
    if (l.find("auto-flow") == std::string::npos) return parse_grid_template(v, fs, g);
    auto parts = split_top(v, '/');
    if (parts.size() != 2) return false;
    for (int side = 0; side < 2; ++side) {
        std::string p = lower(trim(parts[side]));
        if (p.find("auto-flow") == std::string::npos) continue;
        g.flowColumn = side == 1;
        std::string rest;
        for (auto& t : tokens(parts[side])) {
            std::string tl = lower(t);
            if (tl == "auto-flow") continue;
            if (tl == "dense") g.dense = true;
            else rest += t + " ";
        }
        if (!trim(rest).empty() && !parse_auto_tracks(rest, fs, side == 0 ? g.autoRows : g.autoCols)) return false;
        return parse_track_list(parts[1 - side], fs, side == 0 ? g.cols : g.rows);
    }
    return false;
}
// <grid-line> (8.3): auto | <custom-ident> | <integer> && <custom-ident>? | span && [<integer> || <custom-ident>],
// the integer not 0 (and above 0 after span), the name not span or auto
bool parse_grid_line(std::string_view v, GridLine& out) {
    out = GridLine{};
    auto T = tokens(v);
    if (T.size() == 1 && lower(T[0]) == "auto") return true;
    if (T.empty() || T.size() > 3) return false;
    // span comes first or last: the integer and the name of a group stay next to each other
    bool span = lower(T.front()) == "span" || lower(T.back()) == "span";
    if (span) T.erase(lower(T.front()) == "span" ? T.begin() : T.end() - 1);
    if (T.empty() || T.size() > 2) return false;
    for (auto& t : T) {
        float n;
        std::string_view unit;
        std::string ident;
        if (parse_num(t, n, unit) && unit.empty() && t.find_first_of(".eE") == npos) {
            if (out.line || n == 0 || (span && n < 0)) return false;
            out.line = (int)n;
        } else if (out.name.empty() && !in(lower(t), {"span", "auto"}) && type_compute(SyntaxPart{"custom-ident"}, t, 16, ident)) {
            out.name = t;
        } else {
            return false;
        }
    }
    if (span) {
        out.span = out.line ? out.line : 1;
        out.line = 0;
    }
    return true;
}
// what an omitted end of grid-row, grid-column or grid-area becomes (8.4): the same name, or auto
GridLine grid_line_default(const GridLine& from) {
    GridLine g;
    if (from.line == 0 && from.span == 0 && !from.name.empty()) g.name = from.name;
    return g;
}
uint8_t self_alignment(const std::string& v) {  // 0 stretch (normal), 1 start, 2 center, 3 end
    std::string t = istarts(v, "safe ") || istarts(v, "unsafe ") ? v.substr(v.find(' ') + 1) : v;
    if (in(t, {"start", "flex-start", "self-start", "left", "baseline", "first baseline", "last baseline"})) return 1;
    if (t == "center") return 2;
    if (in(t, {"end", "flex-end", "self-end", "right"})) return 3;
    return 0;
}
uint8_t content_distribution(const std::string& v) {  // as Style::justify
    std::string t = istarts(v, "safe ") || istarts(v, "unsafe ") ? v.substr(v.find(' ') + 1) : v;
    return t == "center" ? 1 : (t == "flex-end" || t == "end" || t == "right") ? 2 : t == "space-between" ? 3 : t == "space-around" ? 4
                                                                                 : t == "space-evenly" ? 5 : 0;
}

// box-shadow and text-shadow: none, or shadows of two to four lengths, a colour, and for a box inset
bool parse_shadows(std::string_view v, float fs, bool box, std::shared_ptr<const Shadows>& out) {
    std::string l = lower(trim(v));
    if (l == "none") {
        out = nullptr;
        return true;
    }
    auto list = std::make_shared<Shadows>();
    for (auto part : split_top(l, ',')) {
        Shadow sh;
        std::vector<float> lens;
        for (auto& t : tokens(part)) {
            Len len;
            Color c;
            if (box && t == "inset") sh.inset = true;
            else if (parse_len(t, fs, len, false) && len.u == Len::Px) lens.push_back(len.v);
            else if (t == "currentcolor") sh.currentColor = true;
            else if (parse_color(t, c)) {
                sh.c = c;
                sh.currentColor = false;
            } else
                return false;
        }
        if (lens.size() < 2 || lens.size() > (box ? 4u : 3u)) return false;
        sh.dx = lens[0];
        sh.dy = lens[1];
        sh.blur = lens.size() > 2 ? std::max(0.f, lens[2]) : 0;
        sh.spread = lens.size() > 3 ? lens[3] : 0;
        list->push_back(sh);
    }
    out = std::move(list);
    return true;
}

}  // namespace

Color color_filtered(const std::array<float, 20>& m, const Color& c) {
    float v[4] = {c.r, c.g, c.b, c.a}, o[4];
    for (int i = 0; i < 4; ++i) o[i] = std::clamp(m[i * 5] * v[0] + m[i * 5 + 1] * v[1] + m[i * 5 + 2] * v[2] + m[i * 5 + 3] * v[3] + m[i * 5 + 4], 0.f, 1.f);
    return {o[0], o[1], o[2], o[3]};
}

namespace {

// The matrix of a colour function (Filter Effects 1, 12) with its amount: a number, or for hue-rotate() radians
std::array<float, 20> color_filter_matrix(const std::string& fn, float a) {
    std::array<float, 20> f{1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    auto rgb = [&](std::initializer_list<float> nine) {
        auto it = nine.begin();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) f[r * 5 + c] = *it++;
    };
    if (fn == "grayscale") {
        float k = 1 - a;
        rgb({0.2126f + 0.7874f * k, 0.7152f - 0.7152f * k, 0.0722f - 0.0722f * k, 0.2126f - 0.2126f * k, 0.7152f + 0.2848f * k,
             0.0722f - 0.0722f * k, 0.2126f - 0.2126f * k, 0.7152f - 0.7152f * k, 0.0722f + 0.9278f * k});
    } else if (fn == "sepia") {
        float k = 1 - a;
        rgb({0.393f + 0.607f * k, 0.769f - 0.769f * k, 0.189f - 0.189f * k, 0.349f - 0.349f * k, 0.686f + 0.314f * k,
             0.168f - 0.168f * k, 0.272f - 0.272f * k, 0.534f - 0.534f * k, 0.131f + 0.869f * k});
    } else if (fn == "saturate") {
        rgb({0.213f + 0.787f * a, 0.715f - 0.715f * a, 0.072f - 0.072f * a, 0.213f - 0.213f * a, 0.715f + 0.285f * a,
             0.072f - 0.072f * a, 0.213f - 0.213f * a, 0.715f - 0.715f * a, 0.072f + 0.928f * a});
    } else if (fn == "hue-rotate") {
        float c = std::cos(a), s = std::sin(a);
        rgb({0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f,
             0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f,
             0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f});
    } else if (fn == "invert") {
        for (int r = 0; r < 3; ++r) f[r * 5 + r] = 1 - 2 * a, f[r * 5 + 4] = a;
    } else if (fn == "brightness") {
        for (int r = 0; r < 3; ++r) f[r * 5 + r] = a;
    } else if (fn == "contrast") {
        for (int r = 0; r < 3; ++r) f[r * 5 + r] = a, f[r * 5 + 4] = 0.5f - 0.5f * a;
    } else if (fn == "opacity") {
        f[18] = a;
    }
    return f;
}

// A length argument of blur() or drop-shadow() that may not be negative: a negative one is invalid, while a math
// function's result is clamped (CSS Values 4, 10.12)
bool filter_radius(std::string_view arg, float fs, float& out) {
    Len len;
    if (!parse_len(arg, fs, len, false) || len.u != Len::Px) return false;
    if (len.v < 0 && arg.find('(') == std::string_view::npos) return false;
    out = std::max(len.v, 0.f);
    return true;
}

// <filter-value-list> (Filter Effects 1, 5 and 12): the functions, with or without white space between them, each
// kept with its arguments as computed. False when any of them is malformed, which makes the declaration invalid.
bool parse_filter(std::string_view v, float fs, std::shared_ptr<const FilterOps>& out) {
    std::string_view rest = trim(v);
    if (lower(rest) == "none") {
        out = nullptr;
        return true;
    }
    FilterOps list;
    for (size_t i = 0;;) {
        while (i < rest.size() && isws(rest[i])) ++i;
        if (i == rest.size()) break;
        size_t open = rest.find('(', i);
        if (open == npos || open == i) return false;
        std::string fn = lower(rest.substr(i, open - i));
        if (fn.find_first_not_of("abcdefghijklmnopqrstuvwxyz-") != std::string::npos) return false;
        size_t close = open + 1;  // the closing parenthesis, past nested ones and quoted strings
        char q = 0;
        for (int depth = 1; close < rest.size(); ++close) {
            char ch = rest[close];
            if (q) q = ch == q ? 0 : q;
            else if (ch == '"' || ch == '\'') q = ch;
            else if (ch == '(') ++depth;
            else if (ch == ')' && --depth == 0) break;
        }
        // (the end of the input closes a function left open: CSS Syntax 3, 5.4.9)
        std::string_view raw = trim(rest.substr(open + 1, std::min(close, rest.size()) - open - 1));
        std::string arg = lower(raw);
        i = std::min(close + 1, rest.size());
        FilterOp op;
        if (fn == "url") {  // a reference to an SVG <filter>, as written (a style sheet's are made absolute)
            if (raw.size() >= 2 && (raw[0] == '"' || raw[0] == '\'') && raw.back() == raw[0]) raw = raw.substr(1, raw.size() - 2);
            else if (raw.find_first_of(" \t\n\"'()") != std::string_view::npos) return false;
            op.kind = FilterOp::Kind::Url;
            op.name = std::string(raw);
        } else if (fn == "blur") {  // blur(<length>?): a standard deviation, 0 when left out
            op.kind = FilterOp::Kind::Blur;
            if (!arg.empty() && !filter_radius(arg, fs, op.blur)) return false;
        } else if (fn == "drop-shadow") {  // drop-shadow([<color>? && <length>{2,3}])
            op.kind = FilterOp::Kind::Drop;
            std::vector<std::string> parts = tokens(arg);
            auto colour = [&](const std::string& part) {
                Color c{0, 0, 0, -1};
                if (part != "currentcolor" && !parse_color(part, c)) return false;
                op.c = c;
                return true;
            };
            if (!parts.empty() && colour(parts[0])) parts.erase(parts.begin());  // the colour first, or last
            else if (!parts.empty() && colour(parts.back())) parts.pop_back();
            Len dx, dy;
            if (parts.size() < 2 || parts.size() > 3 || !parse_len(parts[0], fs, dx, false) || dx.u != Len::Px ||
                !parse_len(parts[1], fs, dy, false) || dy.u != Len::Px || (parts.size() == 3 && !filter_radius(parts[2], fs, op.blur)))
                return false;
            op.dx = dx.v;
            op.dy = dy.v;
        } else {  // a colour function: hue-rotate(<angle>?), the others <number> | <percentage>, not negative
            static const char* const colourFunctions[] = {"grayscale", "sepia", "saturate", "hue-rotate", "invert", "opacity", "brightness", "contrast"};
            if (std::find_if(std::begin(colourFunctions), std::end(colourFunctions), [&](const char* k) { return fn == k; }) == std::end(colourFunctions))
                return false;
            op.name = fn;
            float a = fn == "hue-rotate" ? 0.f : 1.f;
            if (fn == "hue-rotate" && !arg.empty()) {
                double rad;
                if (!parse_angle(arg, rad)) return false;
                a = (float)rad;
                op.amount = (float)(rad * 180 / 3.14159265358979323846);
            } else if (!arg.empty()) {
                std::string_view u;
                if (!parse_num(arg, a, u) || (!u.empty() && u != "%") || a < 0) return false;
                if (u == "%") a /= 100;
            }
            // (amounts past 100% are clamped where they mean nothing more)
            if (fn == "grayscale" || fn == "sepia" || fn == "invert" || fn == "opacity") a = std::min(a, 1.f);
            if (fn != "hue-rotate") op.amount = a;
            else if (arg.empty()) op.amount = 0;
            op.m = color_filter_matrix(fn, a);
        }
        list.push_back(std::move(op));
    }
    if (list.empty()) return false;
    out = std::make_shared<const FilterOps>(std::move(list));
    return true;
}

// clip-path (CSS Masking 1, 3.1): none, a url() to an SVG clipPath (which layout finds), or a basic shape and a
// reference box in either order
bool parse_clip_path(std::string_view v, float fs, std::shared_ptr<const ClipShape>& out) {
    std::string l = lower(trim(v));
    out = nullptr;
    if (l == "none") return true;
    if (istarts(l, "url(") && l.back() == ')') {
        auto shape = std::make_shared<ClipShape>();
        shape->k = ClipShape::Url;
        std::string_view raw = trim(trim(v).substr(4, trim(v).size() - 5));
        if (raw.size() >= 2 && (raw[0] == '"' || raw[0] == '\'') && raw.back() == raw[0]) raw = raw.substr(1, raw.size() - 2);
        shape->ref = std::string(raw);
        out = std::move(shape);
        return true;
    }
    auto shape = std::make_shared<ClipShape>();
    bool any = false, boxGiven = false;  // (each at most once)
    for (auto& t : tokens(l)) {
        auto box = std::find(std::begin(kGeometryBoxes), std::end(kGeometryBoxes), t);
        if (box != std::end(kGeometryBoxes)) {
            if (boxGiven) return false;
            boxGiven = true;
            shape->box = (uint8_t)(box - std::begin(kGeometryBoxes));
            continue;
        }
        size_t open = t.find('(');
        if (open == std::string::npos || t.back() != ')' || any) return false;
        std::string fn = t.substr(0, open), args = t.substr(open + 1, t.size() - open - 2);
        any = true;
        if (fn == "inset") {  // inset(<length-percentage>{1,4} [round <border-radius>]?)
            shape->k = ClipShape::Inset;
            std::vector<std::string> T = tokens(args), lens;
            size_t i = 0;
            for (; i < T.size() && T[i] != "round"; ++i) lens.push_back(T[i]);
            if (lens.empty() || lens.size() > 4) return false;
            Len L[4];
            for (size_t k = 0; k < lens.size(); ++k)
                if (!parse_len(lens[k], fs, L[k], false)) return false;
            shape->len[0] = L[0];
            shape->len[1] = lens.size() > 1 ? L[1] : L[0];
            shape->len[2] = lens.size() > 2 ? L[2] : L[0];
            shape->len[3] = lens.size() > 3 ? L[3] : shape->len[1];
            if (i < T.size()) {  // round <border-radius>
                std::string radii;
                for (size_t k = i + 1; k < T.size(); ++k) radii += T[k] + " ";
                Radii r;
                if (!parse_border_radius(radii, fs, r, false)) return false;
                shape->round = kept_radii(r);
            }
        } else if (fn == "circle" || fn == "ellipse") {  // circle(<radius>? [at <position>]?)
            shape->k = fn == "circle" ? ClipShape::Circle : ClipShape::Ellipse;
            std::vector<std::string> T = tokens(args);
            size_t i = 0;
            int nRadii = fn == "circle" ? 1 : 2;
            for (int r = 0; r < nRadii; ++r) {
                if (i >= T.size() || T[i] == "at") {
                    shape->radiusKw[r] = 1;
                    continue;
                }
                if (T[i] == "closest-side") shape->radiusKw[r] = 1;
                else if (T[i] == "farthest-side") shape->radiusKw[r] = 2;
                else if (T[i][0] == '-' || !parse_len(T[i], fs, shape->len[r], false)) return false;  // (not negative)
                ++i;
            }
            if (i < T.size()) {  // at <position>, of one, two or four values (CSS Values 4, 9.1)
                size_t n = T.size() - i - 1;
                if (T[i] != "at" || n == 0 || n == 3 || !parse_position(std::vector<std::string>(T.begin() + i + 1, T.end()), fs, shape->cx, shape->cy))
                    return false;
                shape->at = true;
            }
        } else if (fn == "polygon") {  // polygon(<fill-rule>?, [<x> <y>]#)
            shape->k = ClipShape::Polygon;
            auto parts = split_top(args, ',');
            for (size_t k = 0; k < parts.size(); ++k) {
                std::string part = lower(trim(parts[k]));
                if (k == 0 && (part == "evenodd" || part == "nonzero")) {
                    shape->evenOdd = part == "evenodd";
                    continue;
                }
                auto T = tokens(part);
                std::pair<Len, Len> pt;
                if (T.size() != 2 || !parse_len(T[0], fs, pt.first, false) || !parse_len(T[1], fs, pt.second, false)) return false;
                shape->points.push_back(pt);
            }
            if (shape->points.size() < 3) return false;
        } else
            return false;
    }
    if (!any) {  // a reference box alone clips to that box
        shape->k = ClipShape::Inset;
        shape->boxOnly = true;
    }
    out = std::move(shape);
    return true;
}

}  // namespace

// The side (0 top, 1 right, 2 bottom, 3 left) a box's inline or block start or end is on, by its writing mode and
// direction (CSS Writing Modes 4, 6.4)
int physical_side(const Style& s, bool inlineAxis, bool end) {
    int start;
    switch (s.writingMode) {
        case 0: start = inlineAxis ? (s.rtl ? 1 : 3) : 0; break;   // horizontal-tb
        case 1:                                                     // vertical-rl
        case 3: start = inlineAxis ? (s.rtl ? 2 : 0) : 1; break;   // sideways-rl
        case 2: start = inlineAxis ? (s.rtl ? 2 : 0) : 3; break;   // vertical-lr
        default: start = inlineAxis ? (s.rtl ? 0 : 2) : 3; break;  // sideways-lr
    }
    return end ? (start + 2) % 4 : start;
}

// The physical property a flow-relative longhand maps to for this box (CSS Logical 1, 4 to 7), "" for one that is not
std::string css_physical_property(const Style& s, std::string_view prop) {
    static const char* const sides[] = {"top", "right", "bottom", "left"};
    if (prop.find("inline") == npos && prop.find("block") == npos && prop.find("start") == npos && prop.find("end") == npos) return "";
    bool vertical = s.writingMode != 0;
    // sizes: the inline size is the width in horizontal writing, the height in vertical writing
    for (const char* pre : {"", "min-", "max-", "contain-intrinsic-"})
        for (int axis = 0; axis < 2; ++axis)
            if (prop == std::string(pre) + (axis == 0 ? "inline-size" : "block-size"))
                return std::string(pre) + ((axis == 0) == vertical ? "height" : "width");
    for (const char* base : {"overflow", "overscroll-behavior"})
        for (int axis = 0; axis < 2; ++axis)
            if (prop == std::string(base) + (axis == 0 ? "-inline" : "-block")) return std::string(base) + ((axis == 0) == vertical ? "-y" : "-x");
    // a corner: border-<block side>-<inline side>-radius, corner-<block side>-<inline side>-shape (CSS Borders 4, 5.4)
    for (const char* kind : {"border-", "corner-"})
        for (int b = 0; b < 2; ++b)
            for (int i = 0; i < 2; ++i)
                if (prop == kind + std::string(b ? "end" : "start") + "-" + (i ? "end" : "start") + (kind[0] == 'b' ? "-radius" : "-shape")) {
                    int bs = physical_side(s, false, b), is = physical_side(s, true, i);
                    int y = bs % 2 == 0 ? bs : is, x = bs % 2 == 0 ? is : bs;
                    return kind + std::string(sides[y]) + "-" + sides[x] + (kind[0] == 'b' ? "-radius" : "-shape");
                }
    // margin, padding, inset, scroll-margin, scroll-padding and border, with a side: <base>-<axis>-<start|end><rest>
    for (int axis = 0; axis < 2; ++axis) {
        std::string_view name = axis == 0 ? "-inline-" : "-block-";
        size_t at = prop.find(name);
        if (at == npos) continue;
        std::string_view base = prop.substr(0, at), rest = prop.substr(at + name.size());
        if (!in(base, {"margin", "padding", "inset", "border", "scroll-margin", "scroll-padding"})) return "";
        bool end = istarts(rest, "end");
        if (!end && !istarts(rest, "start")) return "";
        std::string_view suffix = rest.substr(end ? 3 : 5);  // "", "-width", "-style", "-color"
        const char* side = sides[physical_side(s, axis == 0, end)];
        return base == "inset" ? std::string(side) : std::string(base) + "-" + side + std::string(suffix);
    }
    return "";
}

namespace {
// CSS Logical Properties 1: a flow-relative property is applied as the physical one it maps to by the box's writing
// mode and direction, which the cascade works out before it (2). Returns false for a property that is not one of them.
void apply(Style& s, const Style& parent, std::string_view prop, std::string_view raw);
bool apply_logical(Style& s, const Style& parent, std::string_view prop, std::string_view raw) {
    std::string physical = css_physical_property(s, prop);
    if (!physical.empty()) {
        apply(s, parent, physical, raw);
        return true;
    }
    // margin, padding, inset, scroll-margin, scroll-padding and border along an axis (-inline, -block): one value for
    // both sides, or two (start end); a border shorthand goes to both sides as it is
    std::string p(prop), subst;
    for (int axis = 0; axis < 2; ++axis) {
        const char* name = axis == 0 ? "-inline" : "-block";
        size_t at = p.find(name);
        if (at == npos) continue;
        std::string base = p.substr(0, at), suffix = p.substr(at + strlen(name));  // "", "-width", "-style", "-color"
        if (!in(base, {"margin", "padding", "inset", "border", "scroll-margin", "scroll-padding"}) || (!suffix.empty() && base != "border")) return false;
        static const char* const sides[] = {"top", "right", "bottom", "left"};
        auto physicalOf = [&](bool end) {
            const char* side = sides[physical_side(s, axis == 0, end)];
            return base == "inset" ? std::string(side) : base + "-" + side + suffix;
        };
        if (raw.find("var(") != npos) raw = subst = subst_vars(raw, s, 0);  // the values to split are those the variables give
        auto T = tokens(raw);
        bool two = T.size() == 2 && !(base == "border" && suffix.empty());
        apply(s, parent, physicalOf(false), two ? std::string_view(T[0]) : raw);
        apply(s, parent, physicalOf(true), two ? std::string_view(T[1]) : raw);
        return true;
    }
    return false;
}

// The property a legacy name is an alias of (the Compatibility Standard's -webkit- aliases of the transform
// properties, background-clip and background-origin): declarations of it are of that property, and serialize so
std::string_view aliased_property(std::string_view prop) {
    for (const char* alias : {"-webkit-transform", "-webkit-transform-origin", "-webkit-perspective", "-webkit-perspective-origin",
                              "-webkit-transform-style", "-webkit-backface-visibility", "-webkit-background-clip", "-webkit-background-origin"})
        if (prop == alias) return prop.substr(8);
    return prop;
}

void apply(Style& s, const Style& parent, std::string_view prop, std::string_view raw) {
    if (apply_logical(s, parent, prop, raw)) return;
    prop = aliased_property(prop);
    std::string val = raw.find("var(") != npos ? subst_vars(raw, s, 0) : std::string(raw);
    // a value that var() made invalid is unset (CSS Variables 1, 3.1)
    if (trim(val).empty() && raw.find("var(") != npos) val = "unset";
    std::string lv = lower(trim(val));
    if (lv.empty()) return;
    bool cssWide = in(lv, {"inherit", "initial", "unset", "revert", "revert-layer"});
    if (!cssWide && !value_valid(prop, lv)) return;  // (a declaration with an illegal value is ignored: CSS 2, 4.2)
    if (const KeptValue* k = kept_value(prop)) keep_value(s, parent, *k, cssWide ? lv : std::string(trim(val)));
    else if (std::vector<std::pair<const KeptValue*, std::string>> kept; kept_longhands(prop, cssWide ? lv : std::string(trim(val)), kept))
        for (auto& [k, v] : kept) keep_value(s, parent, *k, v);
    if (in(prop, {"white-space", "white-space-collapse", "text-wrap", "text-wrap-mode"})) {
        // (CSS Text 4, 3: the engine's one value for white-space-collapse and text-wrap-mode, kept above. It has no
        // state for preserve-breaks without wrapping, nor for preserve-spaces or discard: they are laid out as pre-line,
        // pre-wrap and normal.)
        const std::string& collapse = *style_keyword(s, "white-space-collapse");
        bool nowrap = *style_keyword(s, "text-wrap-mode") == "nowrap";
        s.whiteSpace = collapse == "collapse" || collapse == "discard" ? (nowrap ? 2 : 0) : collapse == "preserve-breaks" ? 4 : nowrap ? 1 : 3;
    }
    if (const KeptKeyword* k = kept_keyword(prop == "-webkit-user-select" ? std::string_view("user-select") : prop)) {
        bool global = lv == "inherit" || lv == "initial" || lv == "unset" || lv == "revert" || lv == "revert-layer";
        if (lv == "inherit" || (global && lv != "initial" && k->inherited)) {
            const auto& from = k->inherited ? parent.inheritedKw : parent.ownKw;
            auto it = from ? from->find(k->name) : decltype(from->end()){};
            set_keyword(s, *k, from && it != from->end() ? &it->second : nullptr);
        } else if (global)
            set_keyword(s, *k, nullptr);
        else {
            std::string v = k->name == std::string_view("font-family") ? family_list(val) : lv;
            if (v == "overlay" && (k->name == std::string_view("overflow-x") || k->name == std::string_view("overflow-y"))) v = "auto";
            set_keyword(s, *k, &v);
        }
        if (k->name == std::string_view("overflow-x") || k->name == std::string_view("overflow-y")) s.overflow = overflow_of(s);
        if (k->name == std::string_view("direction")) s.rtl = *style_keyword(s, "direction") == "rtl";
        if (k->name == std::string_view("writing-mode")) {  // (the SVG 1.1 values: lr, lr-tb, rl, rl-tb horizontal; tb, tb-rl vertical-rl)
            const std::string& v = *style_keyword(s, "writing-mode");
            s.writingMode = v == "vertical-rl" || v == "tb" || v == "tb-rl" ? 1 : v == "vertical-lr" ? 2 : v == "sideways-rl" ? 3 : v == "sideways-lr" ? 4 : 0;
        }
        if (k->name == std::string_view("unicode-bidi")) {
            static const char* const kinds[] = {"normal", "embed", "isolate", "bidi-override", "isolate-override", "plaintext"};
            const std::string& v = *style_keyword(s, "unicode-bidi");
            s.unicodeBidi = 0;
            for (uint8_t i = 0; i < 6; ++i)
                if (v == kinds[i]) s.unicodeBidi = i;
        }
        if (prop != "font-family") return;
    }
    if (lv == "inherit") {
        copy_prop(s, parent, prop);
        return;
    }
    if (lv == "initial" || lv == "unset" || lv == "revert" || lv == "revert-layer") {
        static const Style init;
        if (lv != "initial" && inherited_prop(prop))
            copy_prop(s, parent, prop);
        else
            copy_prop(s, init, prop);
        return;
    }
    const float fs = s.fontSize;
    auto T = tokens(lv);

    if (prop == "content") {
        s.content = std::string(trim(val));
    } else if (prop == "box-shadow" || prop == "-webkit-box-shadow" || prop == "text-shadow") {
        std::shared_ptr<const Shadows> list;
        if (parse_shadows(val, fs, prop != "text-shadow", list)) (prop == "text-shadow" ? s.textShadow : s.boxShadow) = std::move(list);
    } else if (prop == "outline" || prop == "outline-style" || prop == "outline-width" || prop == "outline-color") {
        // CSS UI 4, 4.1-4.4: the shorthand takes the three in any order
        for (auto& t : tokens(lv)) {
            Len len;
            Color c;
            if (prop != "outline-width" && prop != "outline-color" &&
                in(t, {"none", "hidden", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset", "auto"}))
                s.outlineStyle = t == "auto" ? LS_Auto : t == "hidden" ? LS_None : (uint8_t)parse_bs(t);
            else if (prop != "outline-style" && prop != "outline-color" && (t == "thin" || t == "medium" || t == "thick"))
                s.outlineWidth = t == "thin" ? 1.f : t == "medium" ? 3.f : 5.f;
            else if (prop != "outline-style" && prop != "outline-color" && parse_len(t, fs, len, false) && len.u == Len::Px)
                s.outlineWidth = std::max(0.f, len.v);
            else if (prop != "outline-style" && prop != "outline-width" && (t == "currentcolor" || t == "invert" || t == "auto"))
                s.outlineColor = Color{0, 0, 0, -1};
            else if (prop != "outline-style" && prop != "outline-width" && parse_color(t, c))
                s.outlineColor = c;
        }
    } else if (prop == "outline-offset") {
        Len len;
        if (parse_len(lv, fs, len, false) && len.u == Len::Px) s.outlineOffset = len.v;
    } else if (prop == "filter" || prop == "-webkit-filter") {
        std::shared_ptr<const FilterOps> ops;
        if (parse_filter(val, fs, ops)) s.filter = std::move(ops);
    } else if (prop == "backdrop-filter") {  // (no -webkit- form: the Compatibility Standard has none)
        std::shared_ptr<const FilterOps> ops;
        if (parse_filter(val, fs, ops)) s.backdropFilter = std::move(ops);
    } else if (prop == "clip-path" || prop == "-webkit-clip-path") {
        std::shared_ptr<const ClipShape> shape;
        if (parse_clip_path(val, fs, shape)) s.clipPath = std::move(shape);
    } else if (prop == "counter-reset") {
        s.counterReset = std::string(trim(val));
    } else if (prop == "counter-increment") {
        s.counterIncrement = std::string(trim(val));
    } else if (prop == "counter-set") {
        s.counterSet = std::string(trim(val));
    } else if (prop == "display") {
        Display d;
        if (parse_display(lv, d)) {
            s.display = d;
            s.flowRoot = lv == "flow-root" || lv == "block flow-root";
            s.legacyBox = lv == "-webkit-box" || lv == "-webkit-inline-box";
        }
    } else if (prop == "color") {
        Color c;
        if (lv == "currentcolor") s.color = parent.color;
        else if (parse_color(lv, c)) s.color = c;
    } else if (prop == "background-color") {
        Color c;
        if (lv == "currentcolor") s.bg = s.color;
        else if (parse_color(lv, c)) s.bg = c;
    } else if (prop == "background") {
        auto bg = std::make_shared<Background>();
        Color c{};
        bool hasColor = false;
        if (parse_background(trim(val), fs, *bg, c, hasColor)) {
            s.bg = hasColor ? c : Color{};
            s.bgImages = std::move(bg);  // (with no image too: its clip clips the colour, and its lists are computed values)
        }
    } else if (istarts(prop, "background-")) {
        auto bg = s.bgImages ? std::make_shared<Background>(*s.bgImages) : std::make_shared<Background>();
        if (apply_bg_longhand(prop, trim(val), fs, *bg)) s.bgImages = std::move(bg);  // the longhands may come before the image
    } else if (prop == "font-size") {
        apply_font_size(s, parent, lv);
    } else if (prop == "font-weight") {
        if (lv == "normal") s.weight = 400;
        else if (lv == "bold") s.weight = 700;
        else if (lv == "bolder") s.weight = parent.weight < 350 ? 400 : parent.weight < 550 ? 700 : 900;
        else if (lv == "lighter") s.weight = parent.weight < 550 ? 100 : parent.weight < 750 ? 400 : 700;
        else {
            int w = atoi(lv.c_str());
            if (w > 0) s.weight = (uint16_t)std::clamp(w, 1, 999);
        }
    } else if (prop == "font-style") {
        s.italic = lv == "italic" || istarts(lv, "oblique");
    } else if (prop == "font-family") {
        s.family = resolve_family(val);
    } else if (prop == "font") {
        font_shorthand(s, parent, val);
    } else if (prop == "line-height") {
        apply_line_height(s, lv);
    } else if (prop == "text-align") {
        if (lv == "start") s.textAlign = 0;
        else if (lv == "left" || lv == "-webkit-left") s.textAlign = 3;
        else if (lv == "justify") s.textAlign = 4;
        else if (lv == "end") s.textAlign = 5;
        else if (lv == "right" || lv == "-webkit-right") s.textAlign = 1;
        else if (lv == "center") s.textAlign = 2;
        else if (lv == "-webkit-center" || lv == "-moz-center") {
            s.textAlign = 2;
            s.centerBlocks = true;
        }
        if (lv != "-webkit-center" && lv != "-moz-center") s.centerBlocks = false;
    } else if (prop == "text-decoration" || prop == "text-decoration-line") {
        if (contains(lv, "none")) s.underline = s.strike = false;
        if (contains(lv, "underline")) s.underline = true;
        if (contains(lv, "line-through")) s.strike = true;
    } else if (prop == "-webkit-border-horizontal-spacing" || prop == "-webkit-border-vertical-spacing") {  // (border-spacing's longhands)
        Len len;
        if (parse_len(lv, fs, len, false) && len.u == Len::Px) s.borderSpacing[prop[15] == 'v'] = len.v;
    } else if (prop == "list-style-image") {  // url() or none
        std::string url;
        if (lv == "none") s.listImage.clear();
        else if (parse_url_token(std::string(trim(val)), url)) s.listImage = url;
    } else if (prop == "list-style-type" || prop == "list-style") {
        for (auto& t : T) {
            int ls = list_kw(t);
            if (ls >= 0) s.listStyle = (uint8_t)ls;
            if (prop == "list-style" && (t == "inside" || t == "outside")) set_keyword(s, *kept_keyword("list-style-position"), &t);
        }
        if (prop == "list-style") {  // (its image: a url() among its parts, else none)
            s.listImage.clear();
            size_t at = lower(val).find("url(");
            if (at != std::string::npos) {
                size_t end = val.find(')', at);
                std::string url;
                if (end != std::string::npos && parse_url_token(val.substr(at, end - at + 1), url)) s.listImage = url;
            }
        }
    } else if (prop == "container") {  // container: <container-name> [ / <container-type> ]
        std::string name = lv, type = "normal";
        size_t slash = lv.find('/');
        if (slash != std::string::npos) {
            name = std::string(trim(lv.substr(0, slash)));
            type = lower(trim(lv.substr(slash + 1)));
        }
        set_keyword(s, *kept_keyword("container-name"), &name);
        set_keyword(s, *kept_keyword("container-type"), &type);
    } else if (prop == "border-spacing") {  // one length for both directions, or across then down; no negatives
        std::vector<std::string> parts;
        for (size_t i = 0; i < lv.size();) {
            while (i < lv.size() && isws(lv[i])) ++i;
            size_t st = i;
            while (i < lv.size() && !isws(lv[i])) ++i;
            if (i > st) parts.push_back(lv.substr(st, i - st));
        }
        if (parts.empty() || parts.size() > 2) return;
        float v[2];
        for (size_t k = 0; k < parts.size(); ++k) {
            Len len;
            if (!parse_len(parts[k], fs, len, false) || len.u != Len::Px || len.v < 0) return;
            v[k] = len.v;
        }
        s.borderSpacing[0] = v[0];
        s.borderSpacing[1] = parts.size() == 2 ? v[1] : v[0];
    } else if (prop == "letter-spacing" || prop == "word-spacing") {
        Len len;
        float px = 0;
        if (lv != "normal") {
            if (!parse_len(lv, fs, len, false) || (len.u != Len::Px && len.u != Len::Pct)) return;
            px = len.u == Len::Pct ? len.v * fs / 100 + len.off : len.v;  // (letter-spacing's percentage is of the font size)
        }
        (prop == "letter-spacing" ? s.letterSpacing : s.wordSpacing) = px;
    } else if (prop == "text-indent") {
        Len len;
        for (auto& t : T)  // (hanging and each-line are taken, not applied)
            if (t != "hanging" && t != "each-line" && parse_len(t, fs, len, false)) s.textIndent = len;
    } else if (prop == "overflow-wrap" || prop == "word-wrap") {
        s.overflowWrap = lv == "break-word" ? 1 : lv == "anywhere" ? 2 : 0;
    } else if (prop == "word-break") {
        // break-word is a legacy value (CSS Text 3, 5.2): normal, with overflow-wrap: anywhere
        s.wordBreak = lv == "break-all" ? 1 : lv == "keep-all" ? 2 : lv == "break-word" ? 3 : 0;
    } else if (prop == "text-overflow") {
        s.textOverflow = T.size() == 1 && T[0] == "ellipsis" ? 1 : T.size() == 2 && T[1] == "ellipsis" ? 1 : 0;
    } else if (prop == "aspect-ratio") {  // auto | <ratio> | auto && <ratio>; the ratio applies to boxes that have none
        s.aspectRatio = 0;
        std::string r;
        for (auto& t : T)
            if (t != "auto") r += t;
        size_t slash = r.find('/');
        double a = atof(r.c_str()), b = slash == std::string::npos ? 1 : atof(r.c_str() + slash + 1);
        if (!r.empty() && a > 0 && b > 0) s.aspectRatio = (float)(a / b);
    } else if (prop == "object-fit") {
        s.objectFit = lv == "contain" ? 1 : lv == "cover" ? 2 : lv == "none" ? 3 : lv == "scale-down" ? 4 : 0;
    } else if (prop == "object-position") {
        Len x, y;
        if (parse_position(T, fs, x, y)) {
            s.objectPos[0] = x;
            s.objectPos[1] = y;
        }
    } else if (prop == "text-transform") {
        s.textTransform = lv == "uppercase" ? 1 : lv == "lowercase" ? 2 : lv == "capitalize" ? 3 : 0;
    } else if (prop == "vertical-align") {
        static const char* const keywords[] = {"baseline", "top", "middle", "bottom", "sub", "super", "text-top", "text-bottom"};
        Len len;
        bool found = false;
        for (uint8_t k = 0; k < std::size(keywords) && !found; ++k)
            if (lv == keywords[k]) {
                s.vAlign = k;
                found = true;
            }
        if (!found && parse_len(lv, fs, len, false)) {
            s.vAlign = 8;
            s.vAlignLen = len;
        }
    } else if (prop == "visibility") {
        s.hidden = s.invisible = lv == "hidden" || lv == "collapse";
    } else if (prop == "pointer-events") {
        s.noPointer = lv == "none";
    } else if (prop == "box-sizing") {
        s.borderBox = lv == "border-box";
    } else if (prop == "margin") {
        set4(s.margin, T, fs, true);
    } else if (prop == "padding") {
        set4(s.padding, T, fs, false);
    } else if (istarts(prop, "margin-") || istarts(prop, "padding-")) {
        bool m = prop[0] == 'm';
        Len* arr = m ? s.margin : s.padding;
        std::string_view side = prop.substr(m ? 7 : 8);
        Len l;
        if (side == "inline" || side == "block") {
            Len v[2];
            if (T.empty() || T.size() > 2) return;
            for (size_t i = 0; i < T.size(); ++i)
                if (!parse_len(T[i], fs, v[i], m)) return;
            if (T.size() == 1) v[1] = v[0];
            if (side == "inline") {
                arr[3] = v[0];
                arr[1] = v[1];
            } else {
                arr[0] = v[0];
                arr[2] = v[1];
            }
            return;
        }
        int i = side_of(side);
        if (i >= 0 && parse_len(lv, fs, l, m)) arr[i] = l;
    } else if (prop == "width" || prop == "inline-size" || prop == "height" || prop == "block-size") {
        bool w = prop == "width" || prop == "inline-size";
        if (parse_len(lv, fs, w ? s.width : s.height, true)) {
            std::string k = lower(trim(lv));
            (w ? s.widthKw : s.heightKw) = k == "min-content" ? 1 : k == "max-content" ? 2 : k == "fit-content" ? 3 : 0;
        }
    } else if (prop == "min-width" || prop == "min-height") {
        Len l;
        if (parse_len(lv, fs, l, true)) (prop == "min-width" ? s.minWidth : s.minHeight) = l;
    } else if (prop == "max-width" || prop == "max-height") {
        Len l;
        if (parse_len(lv, fs, l, false)) (prop == "max-width" ? s.maxWidth : s.maxHeight) = l;
    } else if (prop == "position") {
        s.position = lv == "relative" ? 1 : lv == "absolute" ? 2 : lv == "fixed" ? 3 : (lv == "sticky" || lv == "-webkit-sticky") ? 4 : 0;
    } else if (prop == "top" || prop == "right" || prop == "bottom" || prop == "left") {
        Len l;
        if (parse_len(lv, fs, l, true)) s.inset[side_of(prop)] = l;
    } else if (prop == "inset") {
        set4(s.inset, T, fs, true);
    } else if (prop == "z-index") {
        if (lv == "auto") {
            s.zAuto = true;
            s.zIndex = 0;
        } else {
            s.zAuto = false;
            s.zIndex = std::clamp(atoi(lv.c_str()), -30000, 30000);
        }
    } else if (prop == "overflow") {  // overflow-x, then overflow-y, which is the same when not given
        if (T.empty() || T.size() > 2) return;
        for (auto& t : T)
            if (t == "overlay") t = "auto";  // (a legacy alias: CSS Overflow 3, 3.1)
        set_keyword(s, *kept_keyword("overflow-x"), &T[0]);
        set_keyword(s, *kept_keyword("overflow-y"), &T[T.size() - 1]);
        s.overflow = overflow_of(s);
    } else if (prop == "float") {
        // (inline-start is the side the line starts on: left, or right when the direction is rtl)
        bool left = lv == "left" || lv == (s.rtl ? "inline-end" : "inline-start"), right = lv == "right" || lv == (s.rtl ? "inline-start" : "inline-end");
        s.floatSide = left ? 1 : right ? 2 : 0;
    } else if (prop == "clear") {
        bool left = lv == "left" || lv == (s.rtl ? "inline-end" : "inline-start"), right = lv == "right" || lv == (s.rtl ? "inline-start" : "inline-end");
        s.clear = left ? 1 : right ? 2 : lv == "both" ? 3 : 0;
    } else if (prop == "fill" || prop == "stroke") {
        // <paint> (SVG 2, section 13.2). A paint server (url()) is not drawn yet: its fallback colour is used, or none.
        Paint& paint = prop == "fill" ? s.fill : s.stroke;
        std::string v = lv;
        if (istarts(v, "url(")) {
            size_t close = v.find(')');
            v = close == npos ? std::string() : std::string(trim(std::string_view(v).substr(close + 1)));
            if (v.empty()) v = "none";
        }
        Color c;
        if (v == "none") paint = {Paint::None, {}};
        else if (v == "currentcolor") paint = {Paint::Current, {}};
        else if (v == "context-fill" || v == "context-stroke") paint = {Paint::None, {}};
        else if (parse_color(v, c)) paint = {Paint::Rgb, c};
    } else if (prop == "stroke-width") {
        Len l;
        float v;
        std::string_view u;
        if (parse_num(lv, v, u) && u.empty() && v >= 0) s.strokeWidth = {Len::Px, v};
        else if (parse_len(lv, fs, l, false) && (l.u == Len::Px || l.u == Len::Pct) && l.v >= 0) s.strokeWidth = l;
    } else if (prop == "fill-rule") {
        if (lv == "evenodd" || lv == "nonzero") s.fillEvenOdd = lv == "evenodd";
    } else if (prop == "fill-opacity" || prop == "stroke-opacity") {
        float v;
        std::string_view u;
        if (parse_num(lv, v, u) && (u.empty() || u == "%")) (prop == "fill-opacity" ? s.fillOpacity : s.strokeOpacity) = std::clamp(u == "%" ? v / 100 : v, 0.f, 1.f);
    } else if (prop == "transform") {
        TransformList list;
        if (lv == "none") s.transform.reset();
        else if (parse_transform(lv, fs, list)) s.transform = std::make_shared<const TransformList>(std::move(list));
    } else if (prop == "translate" || prop == "rotate" || prop == "scale") {  // (CSS Transforms 2, 5)
        auto& slot = prop == "translate" ? s.translate : prop == "rotate" ? s.rotate : s.scale;
        TransformFn f;
        if (lv == "none") slot.reset();
        else if (parse_individual_transform(prop, T, fs, f)) slot = std::make_shared<const TransformFn>(f);
    } else if (prop == "transform-origin") {
        Len x, y;
        float z;
        if (parse_transform_origin(T, fs, x, y, z)) s.transformOrigin[0] = x, s.transformOrigin[1] = y, s.transformOriginZ = z;
    } else if (prop == "perspective") {
        float depth;
        if (lv == "none") s.perspective = -1;
        else if (length_arg(lv, fs, depth)) s.perspective = std::max(depth, 0.f);
    } else if (prop == "perspective-origin") {
        Len x, y;
        if (parse_position(T, fs, x, y)) s.perspectiveOrigin[0] = x, s.perspectiveOrigin[1] = y;
    } else if (prop == "transform-style") {
        s.preserve3d = lv == "preserve-3d";
    } else if (prop == "backface-visibility") {
        s.backfaceHidden = lv == "hidden";
    } else if (prop == "opacity") {
        float v;
        std::string_view u;
        if (parse_num(lv, v, u)) {
            s.opacity = std::clamp(u == "%" ? v / 100.f : v, 0.f, 1.f);
            s.opacity0 = s.opacity <= 0.01f;
        }
    } else if (istarts(prop, "animation")) {
        auto lists = s.animLists ? std::make_shared<AnimLists>(*s.animLists) : std::make_shared<AnimLists>();
        std::vector<std::string> items;
        for (auto part : split_top(val, ',')) items.emplace_back(trim(part));
        if (prop == "animation") {  // each item: a name, times (duration, then delay), a timing function and keywords
            *lists = AnimLists{};
            for (auto& item : items) {
                std::string name = "none", dur = "0s", delay = "0s", count = "1", dir = "normal", fill = "none", state = "running", timing = "ease";
                int times = 0;
                for (auto& t : tokens(item)) {
                    std::string l = lower(t);
                    float n;
                    std::string_view u;
                    Timing tf;
                    if (parse_num(l, n, u) && (u == "s" || u == "ms")) (times++ == 0 ? dur : delay) = l;
                    else if (parse_timing(l, tf)) timing = l;
                    else if (l == "infinite" || (parse_num(l, n, u) && u.empty())) count = l;
                    else if (in(l, {"normal", "reverse", "alternate", "alternate-reverse"})) dir = l;
                    else if (in(l, {"forwards", "backwards", "both"})) fill = l;
                    else if (l == "running" || l == "paused") state = l;
                    else name = t;
                }
                lists->names.push_back(name);
                lists->durations.push_back(dur);
                lists->delays.push_back(delay);
                lists->iterations.push_back(count);
                lists->directions.push_back(dir);
                lists->fills.push_back(fill);
                lists->states.push_back(state);
                lists->timings.push_back(timing);
            }
        } else if (prop == "animation-name") lists->names = items;
        else if (prop == "animation-duration") lists->durations = items;
        else if (prop == "animation-delay") lists->delays = items;
        else if (prop == "animation-iteration-count") lists->iterations = items;
        else if (prop == "animation-direction") lists->directions = items;
        else if (prop == "animation-fill-mode") lists->fills = items;
        else if (prop == "animation-play-state") lists->states = items;
        else if (prop == "animation-timing-function") lists->timings = items;
        s.animLists = std::move(lists);
        s.animated = false;
        for (auto& n : s.animLists->names) s.animated = s.animated || lower(n) != "none";
    } else if (istarts(prop, "transition")) {
        auto lists = s.transitionLists ? std::make_shared<TransitionLists>(*s.transitionLists) : std::make_shared<TransitionLists>();
        std::vector<std::string> items;
        for (auto part : split_top(lv, ',')) items.emplace_back(trim(part));
        if (prop == "transition") {
            *lists = TransitionLists{};
            for (auto& item : items) {
                std::string property = "all", dur = "0s", delay = "0s", timing = "ease";
                int times = 0;
                for (auto& t : tokens(item)) {
                    float n;
                    std::string_view u;
                    Timing tf;
                    if (parse_num(t, n, u) && (u == "s" || u == "ms")) (times++ == 0 ? dur : delay) = t;
                    else if (parse_timing(t, tf)) timing = t;
                    else if (t != "allow-discrete" && t != "normal") property = t;
                }
                lists->properties.push_back(property);
                lists->durations.push_back(dur);
                lists->delays.push_back(delay);
                lists->timings.push_back(timing);
            }
        } else if (prop == "transition-property") lists->properties = items;
        else if (prop == "transition-duration") lists->durations = items;
        else if (prop == "transition-delay") lists->delays = items;
        else if (prop == "transition-timing-function") lists->timings = items;
        s.transitionLists = std::move(lists);
    } else if (prop == "mask" || prop == "-webkit-mask" || istarts(prop, "mask-") || istarts(prop, "-webkit-mask-")) {
        apply_mask(s, prop, val, fs);
    } else if (prop == "clip" || prop == "clip-path") {
        // The "visually hidden" idiom: clip: rect(0 0 0 0) / clip-path: inset(50%).
        std::string z;
        for (char ch : lv)
            if (!isws(ch) && ch != ',') z += ch;
        if (z == "rect(0000)" || z == "rect(0px0px0px0px)" || z == "rect(1px1px1px1px)" || z == "rect(0,0,0,0)" || z == "inset(50%)" ||
            z == "inset(100%)")
            s.hidden = true;
    } else if (int corner = radius_corner(prop); corner != -2) {
        Radii r = s.radii ? *s.radii : Radii{};
        if (corner == -1 ? parse_border_radius(lv, fs, r, prop[0] == '-') : parse_corner_radius(lv, fs, r.x[corner], r.y[corner])) s.radii = kept_radii(r);
    } else if (prop == "flex-direction") {
        s.flexDir = lv == "row-reverse" ? 1 : lv == "column" ? 2 : lv == "column-reverse" ? 3 : 0;
    } else if (prop == "-webkit-box-orient") {  // the Compatibility Standard's mappings of -webkit-box-* (3.4.4)
        if (lv == "horizontal" || lv == "inline-axis") s.flexDir = 0;
        else if (lv == "vertical" || lv == "block-axis") s.flexDir = 2;
    } else if (prop == "-webkit-box-align") {
        if (lv == "start" || lv == "baseline") s.alignItems = 1;
        else if (lv == "center") s.alignItems = 2;
        else if (lv == "end") s.alignItems = 3;
        else if (lv == "stretch") s.alignItems = 0;
    } else if (prop == "-webkit-box-pack") {
        if (lv == "start") s.justify = 0;
        else if (lv == "center") s.justify = 1;
        else if (lv == "end") s.justify = 2;
        else if (lv == "justify") s.justify = 3;
    } else if (prop == "-webkit-line-clamp") {  // CSS Overflow 4, 4.2 (legacy): none or a positive integer
        float v;
        std::string_view u;
        if (lv == "none") s.lineClamp = 0;
        else if (parse_num(lv, v, u) && u.empty() && v >= 1 && v == std::floor(v)) s.lineClamp = (uint16_t)std::min(v, 65535.f);
    } else if (prop == "flex-wrap") {
        s.flexWrap = istarts(lv, "wrap");
    } else if (prop == "flex-flow") {
        for (auto& t : T) {
            if (t == "row") s.flexDir = 0;
            else if (t == "row-reverse") s.flexDir = 1;
            else if (t == "column") s.flexDir = 2;
            else if (t == "column-reverse") s.flexDir = 3;
            else if (t == "wrap" || t == "wrap-reverse") s.flexWrap = true;
            else if (t == "nowrap") s.flexWrap = false;
        }
    } else if (prop == "justify-content" || prop == "align-content" || prop == "place-content") {
        // place-content is <align-content> <justify-content>?, the second the same as the first when left out
        std::string align = lv, justify = lv;
        if (prop == "place-content") {
            auto halves = tokens(lv);
            if (halves.empty()) return;
            align = halves[0];
            justify = halves.size() > 1 ? halves[1] : halves[0];
        }
        if (prop != "justify-content") {
            s.alignContent = content_distribution(align);
            s.alignContentNormal = align == "normal" || align == "stretch";
        }
        if (prop != "align-content") {
            s.justify = content_distribution(justify);
            s.justifyNormal = justify == "normal" || justify == "stretch";
        }
    } else if (prop == "justify-items" || prop == "justify-self") {
        uint8_t a = self_alignment(lv);
        if (prop == "justify-items") s.justifyItems = a;
        else s.justifySelf = lv == "auto" ? 255 : a;
    } else if (prop == "place-items" || prop == "place-self") {
        auto halves = tokens(lv);
        if (halves.empty()) return;
        std::string j = halves.size() > 1 ? halves[1] : halves[0];
        if (prop == "place-items") {
            s.alignItems = self_alignment(halves[0]);
            s.justifyItems = self_alignment(j);
        } else {
            s.alignSelf = halves[0] == "auto" ? 255 : self_alignment(halves[0]);
            s.justifySelf = j == "auto" ? 255 : self_alignment(j);
        }
    } else if (istarts(prop, "grid-template") || prop == "grid" || istarts(prop, "grid-auto")) {
        auto g = s.grid ? std::make_shared<GridTemplate>(*s.grid) : std::make_shared<GridTemplate>();
        bool ok = true;
        if (prop == "grid-template-columns") ok = parse_track_list(val, fs, g->cols);
        else if (prop == "grid-template-rows") ok = parse_track_list(val, fs, g->rows);
        else if (prop == "grid-template-areas") ok = parse_areas(val, *g);
        else if (prop == "grid-template") ok = parse_grid_template(val, fs, *g);
        else if (prop == "grid") ok = parse_grid(val, fs, *g);
        else if (prop == "grid-auto-columns") ok = parse_auto_tracks(val, fs, g->autoCols);
        else if (prop == "grid-auto-rows") ok = parse_auto_tracks(val, fs, g->autoRows);
        else if (prop == "grid-auto-flow") {
            g->flowColumn = contains(lv, "column");
            g->dense = contains(lv, "dense");
        }
        if (ok) s.grid = std::move(g);
    } else if (prop == "grid-row-start" || prop == "grid-row-end" || prop == "grid-column-start" || prop == "grid-column-end") {
        GridLine gl;
        if (parse_grid_line(val, gl)) (contains(prop, "row") ? s.gridRow : s.gridCol)[contains(prop, "end") ? 1 : 0] = gl;
    } else if (prop == "grid-row" || prop == "grid-column" || prop == "grid-area") {
        auto parts = split_top(val, '/');
        GridLine L[4];
        size_t n = std::min<size_t>(parts.size(), prop == "grid-area" ? 4 : 2);
        for (size_t i = 0; i < n; ++i)
            if (!parse_grid_line(parts[i], L[i])) return;
        if (prop == "grid-area") {
            if (n < 2) L[1] = grid_line_default(L[0]);
            if (n < 3) L[2] = grid_line_default(L[0]);
            if (n < 4) L[3] = grid_line_default(L[1]);
            s.gridRow[0] = L[0];
            s.gridCol[0] = L[1];
            s.gridRow[1] = L[2];
            s.gridCol[1] = L[3];
        } else {
            if (n < 2) L[1] = grid_line_default(L[0]);
            GridLine* to = prop == "grid-row" ? s.gridRow : s.gridCol;
            to[0] = L[0];
            to[1] = L[1];
        }
    } else if (prop == "align-items" || prop == "align-self") {
        std::string t = lv;
        if (istarts(t, "safe ")) t = t.substr(5);
        uint8_t a = (t == "flex-start" || t == "start" || t == "baseline" || t == "first baseline" || t == "self-start") ? 1
                    : t == "center" ? 2 : (t == "flex-end" || t == "end" || t == "self-end") ? 3 : 0;
        if (prop == "align-items") s.alignItems = a;
        else s.alignSelf = t == "auto" ? 255 : a;
    } else if (prop == "gap" || prop == "grid-gap") {
        Len a, b;
        if (!T.empty() && parse_len(T[0], fs, a, false)) {
            s.gapRow = s.gapCol = a.u == Len::Px ? a.v : 0;
            if (T.size() > 1 && parse_len(T[1], fs, b, false)) s.gapCol = b.u == Len::Px ? b.v : 0;
            s.columnGapNormal = s.rowGapNormal = false;
        } else if (lv == "normal") {
            s.gapRow = s.gapCol = 0;
            s.columnGapNormal = s.rowGapNormal = true;
        }
    } else if (prop == "row-gap" || prop == "column-gap" || prop == "grid-row-gap" || prop == "grid-column-gap") {
        Len a;
        bool row = contains(prop, "row");
        if (parse_len(lv, fs, a, false)) {
            (row ? s.gapRow : s.gapCol) = a.u == Len::Px ? a.v : 0;
            (row ? s.rowGapNormal : s.columnGapNormal) = false;
        } else if (lv == "normal") {
            (row ? s.gapRow : s.gapCol) = 0;
            (row ? s.rowGapNormal : s.columnGapNormal) = true;
        }
    } else if (prop == "column-count" || prop == "column-width" || prop == "columns") {
        // CSS Multicol 1, 3.1-3.3: auto, a count above 0, a width not below 0; the shorthand takes either or both
        if (prop == "columns") s.columnCount = 0, s.columnWidth = -1;  // (what the shorthand leaves out is auto)
        for (auto& t : T) {
            float v;
            std::string_view u;
            Len len;
            if (t == "auto") {
                if (prop == "column-count") s.columnCount = 0;
                else if (prop == "column-width") s.columnWidth = -1;
            } else if (prop != "column-width" && parse_num(t, v, u) && u.empty() && v >= 1 && v == std::floor(v))
                s.columnCount = (uint16_t)std::min(v, 1000.f);
            else if (prop != "column-count" && parse_len(t, fs, len, false) && len.u == Len::Px && len.v >= 0)
                s.columnWidth = len.v;
        }
    } else if (prop == "column-rule" || prop == "column-rule-width" || prop == "column-rule-style" || prop == "column-rule-color") {
        // 4.2-4.5: as border-top's
        for (auto& t : T) {
            Len len;
            Color c;
            if (prop != "column-rule-width" && prop != "column-rule-color" &&
                in(t, {"none", "hidden", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset"}))
                s.columnRuleStyle = t == "none" || t == "hidden" ? 0 : 1;
            else if (prop != "column-rule-style" && prop != "column-rule-color" && (t == "thin" || t == "medium" || t == "thick"))
                s.columnRuleWidth = t == "thin" ? 1.f : t == "medium" ? 3.f : 5.f;
            else if (prop != "column-rule-style" && prop != "column-rule-color" && parse_len(t, fs, len, false) && len.u == Len::Px)
                s.columnRuleWidth = std::max(0.f, len.v);
            else if (prop != "column-rule-style" && prop != "column-rule-width" && t == "currentcolor")
                s.columnRuleColor = Color{0, 0, 0, -1};
            else if (prop != "column-rule-style" && prop != "column-rule-width" && parse_color(t, c))
                s.columnRuleColor = c;
        }
    } else if (prop == "column-fill") {
        s.columnFillAuto = lv == "auto";
    } else if (prop == "column-span") {
        if (lv == "all" || lv == "none") s.columnSpanAll = lv == "all";
    } else if (prop == "order") {  // (an integer: value_valid checked it)
        s.order = (int)std::clamp(std::strtol(lv.c_str(), nullptr, 10), -1000000L, 1000000L);
    } else if (prop == "flex-grow" || prop == "flex-shrink" || prop == "-webkit-box-flex") {
        float v;
        std::string_view u;
        if (parse_num(lv, v, u) && u.empty() && v >= 0) (prop == "flex-shrink" ? s.flexShrink : s.flexGrow) = v;
    } else if (prop == "flex-basis") {
        Len l;
        if (lv == "content") s.flexBasis = Len{};
        else if (parse_len(lv, fs, l, true)) s.flexBasis = l;
    } else if (prop == "flex") {
        if (lv == "none") {
            s.flexGrow = 0;
            s.flexShrink = 0;
            s.flexBasis = Len{};
        } else if (lv == "auto") {
            s.flexGrow = 1;
            s.flexShrink = 1;
            s.flexBasis = Len{};
        } else {
            float g = 0, sh = 1;
            Len basis{Len::Px, 0};
            int nums = 0;
            bool ok = !T.empty();
            for (auto& t : T) {
                float v;
                std::string_view u;
                Len l;
                if (parse_num(t, v, u) && u.empty() && nums < 2) {
                    (nums == 0 ? g : sh) = v;
                    ++nums;
                } else if (t == "auto" || t == "content") {
                    basis = Len{};
                } else if (parse_len(t, fs, l, false)) {
                    basis = l;
                } else {
                    ok = false;
                }
            }
            if (ok) {
                s.flexGrow = std::max(0.f, g);
                s.flexShrink = std::max(0.f, sh);
                s.flexBasis = basis;
            }
        }
    } else if (prop == "border") {
        for (int i = 0; i < 4; ++i) border_side(s, i, T);
    } else if (istarts(prop, "border-")) {
        std::string_view rest = prop.substr(7);
        int side = side_of(rest);
        if (side >= 0) {
            border_side(s, side, T);
            return;
        }
        if (rest == "width" || rest == "style" || rest == "color") {
            size_t n = T.size();
            if (n < 1 || n > 4) return;
            int idx[4][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 1, 2, 1}, {0, 1, 2, 3}};
            for (int i = 0; i < 4; ++i) {
                const std::string& t = T[idx[n - 1][i]];
                if (rest == "width") {
                    float w;
                    if (parse_bw(t, fs, w)) s.border[i] = w;
                } else if (rest == "style") {
                    int b = parse_bs(t);
                    if (b >= 0) s.borderStyle[i] = (uint8_t)b;
                } else {
                    Color c;
                    if (parse_color_cc(t, c)) s.borderColor[i] = c;
                }
            }
            return;
        }
        size_t dash = rest.rfind('-');
        if (dash == npos) return;
        side = side_of(rest.substr(0, dash));
        std::string_view what = rest.substr(dash + 1);
        if (side < 0) return;
        if (what == "width") {
            float w;
            if (parse_bw(lv, fs, w)) s.border[side] = w;
        } else if (what == "style") {
            int b = parse_bs(lv);
            if (b >= 0) s.borderStyle[side] = (uint8_t)b;
        } else if (what == "color") {
            Color c;
            if (parse_color_cc(lv, c)) s.borderColor[side] = c;
        }
    }
}

std::string dim_attr(const std::string& v) {
    std::string t(trim(v));
    if (t.empty()) return t;
    if (t.back() == '%') return t;
    bool num = true;
    for (char c : t)
        if (!isdigit_(c) && c != '.') num = false;
    return num ? t + "px" : t;
}

// Presentational attributes (bgcolor, width, align, ...) mapped to CSS declarations.
void hints(const Node* e, std::vector<Decl>& out) {
    auto add = [&](const char* p, std::string v) { out.push_back({p, std::move(v), false}); };
    const std::string& n = e->name;
    // SVG presentation attributes (SVG 2, section 6.6) are author rules that come before all others. Only elements
    // inside an svg element have them; width and height are ones on the svg element itself.
    static const char* presentation[] = {"fill", "stroke", "stroke-width", "fill-rule", "fill-opacity", "stroke-opacity", "opacity", "color", "display", "visibility",
                                         "text-anchor", "dominant-baseline", "font-family", "font-size", "font-weight", "font-style", "filter"};
    bool anyPresentation = n == "svg";
    for (const char* a : presentation) anyPresentation = anyPresentation || e->attr(a);
    if (anyPresentation) {
        bool inSvg = false;
        for (const Node* p = e; p && !inSvg; p = p->parent) inSvg = p->name == "svg";
        if (inSvg) {
            for (const char* a : presentation)
                if (const std::string* v = e->attr(a)) {
                    std::string t(trim(*v));  // (font-size="12": a number is in px)
                    bool plain = !t.empty() && t.find_first_not_of("0123456789.+-eE") == std::string::npos;
                    add(a, std::string_view(a) == "font-size" && plain ? t + "px" : *v);
                }
            if (n == "svg") {
                for (const char* a : {"width", "height"})
                    if (const std::string* v = e->attr(a)) {
                        std::string t(trim(*v));
                        bool plain = !t.empty() && t.find_first_not_of("0123456789.+-eE") == std::string::npos;
                        add(a, plain ? t + "px" : t);  // a unitless length is in px
                    }
            }
        }
    }
    if (auto a = e->attr("bgcolor")) add("background-color", *a);
    if (n == "table")
        if (auto a = e->attr("cellspacing")) {
            int v = atoi(a->c_str());
            if (v >= 0 && !a->empty() && isdigit_((*a)[0])) add("border-spacing", std::to_string(v) + "px");
        }
    if (n == "font") {
        if (auto a = e->attr("color")) add("color", *a);
        if (auto a = e->attr("face")) add("font-family", *a);
        if (auto a = e->attr("size")) {
            static const char* sz[] = {"x-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
            int v = atoi(a->c_str());
            if (!a->empty() && ((*a)[0] == '+' || (*a)[0] == '-')) v += 3;
            add("font-size", sz[std::clamp(v, 1, 7)]);
        }
    }
    if (n == "body") {
        if (auto a = e->attr("text")) add("color", *a);
        if (auto a = e->attr("background"); a && !e->attr("bgcolor")) {
        }
    }
    if (in(n, {"img", "table", "td", "th", "hr", "col", "iframe", "video", "embed", "object", "input"})) {
        if (auto a = e->attr("width")) add("width", dim_attr(*a));
    }
    if (in(n, {"img", "table", "td", "th", "tr", "iframe", "video", "embed", "object"})) {
        if (auto a = e->attr("height")) add("height", dim_attr(*a));
    }
    if (auto a = e->attr("align")) {
        std::string v = lower(*a);
        if (n == "table" && v == "center") {
            add("margin-left", "auto");
            add("margin-right", "auto");
        } else if (in(n, {"td", "th", "tr", "div", "p", "h1", "h2", "h3", "h4", "h5", "h6", "caption", "thead", "tbody"})) {
            add("text-align", (v == "center" || v == "middle") ? "-webkit-center" : v);
        }
    }
    if (auto a = e->attr("valign")) add("vertical-align", lower(*a));
    if (n == "td" || n == "th") {
        if (e->attr("nowrap")) add("white-space", "nowrap");
        const Node* p = e->parent;
        while (p && p->name != "table") p = p->parent;
        if (p) {
            if (auto cp = p->attr("cellpadding")) add("padding", dim_attr(*cp));
            if (auto b = p->attr("border"); b && atoi(b->c_str()) > 0) add("border", "1px inset gray");
        }
        if (e->parent && e->parent->name == "tr")
            if (auto va = e->parent->attr("valign"); va && !e->attr("valign")) add("vertical-align", lower(*va));
    }
    if (n == "table")
        if (auto b = e->attr("border"); b && !b->empty()) {
            int w = atoi(b->c_str());
            if (w > 0) add("border", std::to_string(w) + "px outset gray");
        }
    if (n == "img")
        if (auto b = e->attr("border")) add("border", dim_attr(*b) + " solid");
    if (n == "iframe")  // (HTML 15.4.3: frameborder zero or not a number, no border)
        if (auto b = e->attr("frameborder")) {
            double v;
            if (!htmlInteger(*b, v) || v == 0) add("border-width", "0");
        }
    if (n == "hr") {
        if (e->attr("noshade")) add("border-style", "solid");
        if (auto c = e->attr("color")) {
            add("border-color", *c);
            add("background-color", *c);
        }
    }
    if (n == "ol")
        if (auto st = e->attr("start")) add("counter-reset", "list-item " + std::to_string(atoi(st->c_str()) - 1));
    if (n == "li")
        if (auto v = e->attr("value")) add("counter-set", "list-item " + std::to_string(atoi(v->c_str())));
    if (n == "ul" || n == "ol" || n == "li")
        if (auto t = e->attr("type")) {
            std::string v = *t;
            add("list-style-type", v == "1" ? "decimal" : v == "a" ? "lower-alpha" : v == "A" ? "upper-alpha" : v == "i" ? "lower-roman" : v == "I" ? "upper-roman" : lower(v));
        }
}

}  // namespace
const Node* g_selectorScope = nullptr;
UserState g_userState;
const Node* g_queryScope = nullptr;
namespace {
// The cascade's order of precedence (CSS Cascade 6, 6.1): origin and importance, then the layer, then specificity,
// then scope proximity, then order of appearance. Important declarations of a layer beat those of later layers and
// unlayered ones. Each part of the specificity counts up to 127 here; `hops` is the generations from the element up
// to its scoping root, and -1 (no scoping root) the weakest proximity. Bits: 60 level, 52 layer, 31 specificity,
// 22 proximity, 0 order.
uint64_t key(int lvl, uint32_t spec, uint32_t order, uint8_t layerRank = 0, int hops = -1) {
    if (lvl == 3) layerRank = (uint8_t)(255 - layerRank);
    auto part = [&](int shift) { return uint64_t(std::min<uint32_t>((spec >> shift) & 0x3FF, 127)); };
    uint64_t specificity = (part(20) << 14) | (part(10) << 7) | part(0);
    uint64_t proximity = hops < 0 ? 0 : uint64_t(255 - std::min(hops, 254));
    return (uint64_t(lvl) << 60) | (uint64_t(layerRank) << 52) | (specificity << 31) | (proximity << 22) | uint64_t(order & 0x3FFFFF);
}

// The buckets a compound can be found by (0 id, 1 class, 2 tag, 3 attribute name, 4 the root): an element that the
// compound matches is in at least one of them. False when there is none and the rule has to be tried everywhere.
// :is() and :where() are found by the buckets of all their arguments.
using RuleKey = std::pair<int, std::string>;
bool rule_keys(const Compound& c, std::vector<RuleKey>& out) {
    if (!c.id.empty()) out.push_back({0, c.id});
    else if (!c.classes.empty()) out.push_back({1, c.classes[0]});
    else if (!c.tag.empty()) out.push_back({2, c.tag});
    else if (!c.attrs.empty()) out.push_back({3, c.attrs[0].name});
    else {
        for (auto& p : c.pseudos) {
            if (p.k == Pseudo::Root) {
                out.push_back({4, {}});
                return true;
            }
            if (p.k == Pseudo::Is && p.list) {
                std::vector<RuleKey> all;
                bool keyed = true;
                for (auto& one : *p.list) keyed = keyed && rule_keys(one.parts.back(), all);
                if (keyed) {
                    out.insert(out.end(), all.begin(), all.end());
                    return true;
                }
            }
        }
        return false;
    }
    return true;
}

uint8_t user_actions(const Selector& s) {
    uint8_t r = 0;
    for (auto& c : s.parts)
        for (auto& p : c.pseudos) {
            switch (p.k) {
                case Pseudo::Hover: r |= StyleEngine::UsesHover; break;
                case Pseudo::Active: r |= StyleEngine::UsesActive; break;
                case Pseudo::Focus:
                case Pseudo::FocusWithin:
                case Pseudo::FocusVisible: r |= StyleEngine::UsesFocus; break;
                case Pseudo::Checked:
                case Pseudo::UserValid:
                case Pseudo::UserInvalid:
                case Pseudo::PlaceholderShown: r |= StyleEngine::UsesFormState; break;
                case Pseudo::Target: r |= StyleEngine::UsesTarget; break;
                default: break;
            }
            if (p.list)
                for (auto& one : *p.list) r |= user_actions(one);
        }
    return r;
}

}  // namespace

// ---- Media Queries 4
namespace {
// A value in a media feature: a length in px, a number, a ratio or a resolution in dppx. False when it is none of
// these (an identifier is matched by the caller).
bool media_value(std::string_view v, const MediaEnv& env, double& out) {
    std::string s = lower(trim(v));
    size_t slash = s.find('/');
    if (slash != std::string::npos) {  // <ratio>: a / b
        double a = atof(s.substr(0, slash).c_str()), b = atof(s.substr(slash + 1).c_str());
        if (b <= 0) return false;
        out = a / b;
        return true;
    }
    float n;
    std::string_view u;
    if (!parse_num(s, n, u)) return false;
    static const std::pair<const char*, double> units[] = {
        {"", 1}, {"px", 1}, {"em", 16}, {"rem", 16}, {"ex", 8}, {"ch", 8}, {"cm", 96 / 2.54}, {"mm", 96 / 25.4}, {"q", 96 / 101.6},
        {"in", 96}, {"pt", 96.0 / 72}, {"pc", 16}, {"dppx", 1}, {"x", 1}, {"dpi", 1 / 96.0}, {"dpcm", 2.54 / 96}};
    for (auto& [name, k] : units)
        if (u == name) {
            out = n * k;
            return true;
        }
    if (u == "vw" || u == "svw" || u == "lvw" || u == "dvw") out = n * env.w / 100;
    else if (u == "vh" || u == "svh" || u == "lvh" || u == "dvh") out = n * env.h / 100;
    else if (u == "vmin") out = n * std::min(env.w, env.h) / 100;
    else if (u == "vmax") out = n * std::max(env.w, env.h) / 100;
    else return false;
    return true;
}
// The value of a feature this engine knows, as a number (range features) or a word (discrete ones); -1 when the
// feature is unknown
int media_feature(const std::string& name, const MediaEnv& env, double& num, std::string& word) {
    if (name == "width" || name == "device-width") num = env.w;
    else if (name == "height" || name == "device-height") num = env.h;
    else if (name == "aspect-ratio" || name == "device-aspect-ratio") num = env.h > 0 ? env.w / env.h : 0;
    else if (name == "resolution" || name == "-webkit-device-pixel-ratio") num = env.dpr;
    else if (name == "color") num = 8;
    else if (name == "color-index" || name == "monochrome" || name == "grid") num = 0;
    else {
        static const std::pair<const char*, const char*> discrete[] = {
            {"hover", "hover"}, {"any-hover", "hover"}, {"pointer", "fine"}, {"any-pointer", "fine"},
            {"prefers-color-scheme", "light"}, {"prefers-reduced-motion", "no-preference"},
            {"prefers-contrast", "no-preference"}, {"prefers-reduced-transparency", "no-preference"},
            {"prefers-reduced-data", "no-preference"}, {"forced-colors", "none"}, {"inverted-colors", "none"},
            {"color-gamut", "srgb"}, {"dynamic-range", "standard"}, {"video-dynamic-range", "standard"},
            {"display-mode", "browser"}, {"scripting", "enabled"}, {"update", "fast"}, {"overflow-block", "scroll"},
            {"overflow-inline", "scroll"}, {"orientation", ""}};
        for (auto& [n, v] : discrete)
            if (name == n) {
                word = name == "orientation" ? (env.h >= env.w ? "portrait" : "landscape") : v;
                return 1;
            }
        return -1;
    }
    return 0;
}
// 1 true, 0 false, -1 unknown (Media Queries 4, 3.2: what this engine cannot read is unknown, and false at the end)
int media_condition(std::string_view v, const MediaEnv& env);
int media_in_parens(std::string_view v, const MediaEnv& env) {
    v = trim(v);
    if (v.size() < 2 || v[0] != '(' || v.back() != ')') return -1;  // <general-enclosed>
    std::string_view inner = trim(v.substr(1, v.size() - 2));
    std::string li = lower(inner);
    if (!inner.empty() && (inner[0] == '(' || istarts(li, "not ") || istarts(li, "not("))) return media_condition(inner, env);
    // a feature: (name), (name: value), or a range with <, <=, >, >= or =
    size_t op = inner.find_first_of("<>=");
    size_t colon = inner.find(':');
    auto compare = [](double a, const std::string& o, double b) {
        const double eps = 1e-6;
        if (o == "<") return a < b - eps;
        if (o == "<=") return a <= b + eps;
        if (o == ">") return a > b + eps;
        if (o == ">=") return a >= b - eps;
        return std::fabs(a - b) <= eps;
    };
    if (op == std::string::npos) {
        std::string name = lower(trim(colon == std::string::npos ? inner : inner.substr(0, colon)));
        std::string prefix;
        if (istarts(name, "min-") || istarts(name, "max-")) {
            prefix = name.substr(0, 3);
            name = name.substr(4);
        } else if (istarts(name, "-webkit-min-") || istarts(name, "-webkit-max-")) {
            prefix = name.substr(8, 3);
            name = "-webkit-" + name.substr(12);
        }
        double num = 0;
        std::string word;
        int kind = media_feature(name, env, num, word);
        if (kind < 0) return -1;
        if (colon == std::string::npos) {  // boolean context: anything but 0 and none
            if (!prefix.empty()) return -1;
            return kind == 0 ? num != 0 : (word != "none" && word != "no-preference");
        }
        std::string value = lower(trim(inner.substr(colon + 1)));
        if (kind == 1) return prefix.empty() ? value == word : -1;
        double want;
        if (!media_value(value, env, want)) return -1;
        if (prefix == "min") return compare(num, ">=", want);
        if (prefix == "max") return compare(num, "<=", want);
        return compare(num, "=", want);
    }
    // range form: value op name, name op value, or value op name op value
    std::vector<std::string> parts, ops;
    size_t i = 0, start = 0;
    while (i < inner.size()) {
        if (inner[i] == '<' || inner[i] == '>' || inner[i] == '=') {
            parts.push_back(std::string(trim(inner.substr(start, i - start))));
            std::string o(1, inner[i]);
            if (i + 1 < inner.size() && inner[i + 1] == '=' && inner[i] != '=') o += '=', ++i;
            ops.push_back(o);
            start = ++i;
            continue;
        }
        ++i;
    }
    parts.push_back(std::string(trim(inner.substr(start))));
    if (parts.size() < 2 || parts.size() > 3) return -1;
    size_t at = parts.size();  // which part is the feature's name
    double num = 0;
    std::string word;
    for (size_t k = 0; k < parts.size(); ++k) {
        double probe;
        std::string name = lower(parts[k]);
        if (!media_value(name, env, probe) && media_feature(name, env, num, word) == 0) at = k;
    }
    if (at == parts.size()) return -1;
    bool ok = true;
    for (size_t k = 0; k + 1 < parts.size(); ++k) {
        double a = num, b = num;
        if (k != at && !media_value(parts[k], env, a)) return -1;
        if (k + 1 != at && !media_value(parts[k + 1], env, b)) return -1;
        ok = ok && compare(a, ops[k], b);
    }
    return ok;
}
// The <media-in-parens> of a <media-condition> joined by and, or by or (op: "and", "or", or empty for one); false
// when the two are mixed without parentheses
bool condition_terms(std::string_view v, std::vector<std::string_view>& terms, std::string& op) {
    size_t i = 0, start = 0;
    int depth = 0;
    while (i < v.size()) {
        char c = v[i];
        if (c == '(') ++depth;
        else if (c == ')') --depth;
        else if (depth == 0 && isws(c)) {
            size_t j = i;
            while (j < v.size() && isws(v[j])) ++j;
            size_t k = j;
            while (k < v.size() && isalpha((unsigned char)v[k])) ++k;
            std::string w = lower(v.substr(j, k - j));
            if ((w == "and" || w == "or") && k < v.size() && (isws(v[k]) || v[k] == '(')) {
                if (!op.empty() && op != w) return false;
                op = w;
                terms.push_back(v.substr(start, i - start));
                start = i = k;
                continue;
            }
        }
        ++i;
    }
    terms.push_back(v.substr(start));
    return true;
}
// <media-condition>: not <in-parens>, or <in-parens> joined by and, or by or
int media_condition(std::string_view v, const MediaEnv& env) {
    v = trim(v);
    std::string l = lower(v);
    if (istarts(l, "not ") || istarts(l, "not(")) {
        int r = media_in_parens(v.substr(3), env);
        return r < 0 ? -1 : !r;
    }
    std::vector<std::string_view> terms;
    std::string op;
    if (!condition_terms(v, terms, op)) return -1;
    int result = op == "or" ? 0 : 1;
    for (auto t : terms) {
        int r = media_in_parens(t, env);
        if (op == "or") result = (r == 1 || result == 1) ? 1 : (r < 0 || result < 0) ? -1 : 0;
        else result = (r == 0 || result == 0) ? 0 : (r < 0 || result < 0) ? -1 : 1;
    }
    return result;
}
// <media-query>: a condition, or [not | only]? <media-type> [and <condition-without-or>]?
bool media_query(std::string_view q, const MediaEnv& env) {
    q = trim(q);
    if (q.empty()) return false;
    if (q[0] == '(' || istarts(lower(q), "not (") || istarts(lower(q), "not(")) return media_condition(q, env) == 1;
    auto T = tokens(lower(q));
    size_t i = 0;
    bool negate = false;
    if (T[i] == "not") negate = true, ++i;
    else if (T[i] == "only") ++i;
    if (i >= T.size()) return false;
    std::string type = T[i++];
    if (in(type, {"and", "or", "not", "only", "layer"})) return false;
    bool typeOk = type == "all" || type == "screen";
    int cond = 1;
    if (i < T.size()) {
        if (T[i] != "and") return false;
        size_t at = lower(q).find(" and ");
        cond = media_condition(q.substr(at + 5), env);
        if (cond < 0) return false;  // an unknown condition makes the whole query false, not its negation true
    }
    bool r = typeOk && cond == 1;
    return negate ? !r : r;
}
// ---- Serializing (CSSOM 4.1, serialize a media query list), as the queries above read them: keywords, feature names,
// words and units in lowercase, one space between words, ": " after a feature's name, spaces around comparisons and a
// ratio's "/", numbers as CSSOM writes them; a part that does not parse is kept as written
bool media_ident(std::string_view s) {
    if (s.empty() || !(isalpha((unsigned char)s[0]) || s[0] == '-' || s[0] == '_')) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '-' || c == '_')) return false;
    return true;
}
std::string media_value_text(std::string_view v) {
    v = trim(v);
    auto parts = split_top(v, '/');
    if (parts.size() == 2) return media_value_text(parts[0]) + " / " + media_value_text(parts[1]);
    float n;
    std::string_view unit;
    if (parse_num(v, n, unit) && (unit.empty() || unit == "%" || media_ident(unit))) return number_text(n) + lower(unit);
    return media_ident(v) ? lower(v) : std::string(v);
}
std::string media_condition_text(std::string_view v);
std::string media_in_parens_text(std::string_view v) {
    v = trim(v);
    if (v.size() < 2 || v[0] != '(' || v.back() != ')') return std::string(v);
    std::string_view inner = trim(v.substr(1, v.size() - 2));
    std::string li = lower(inner);
    if (!inner.empty() && (inner[0] == '(' || istarts(li, "not ") || istarts(li, "not("))) return "(" + media_condition_text(inner) + ")";
    if (inner.find_first_of("<>=") == std::string::npos) {
        size_t colon = inner.find(':');
        std::string_view name = trim(inner.substr(0, colon));
        if (!media_ident(name)) return std::string(v);
        return "(" + lower(name) + (colon == std::string::npos ? "" : ": " + media_value_text(inner.substr(colon + 1))) + ")";
    }
    std::string out = "(";
    size_t i = 0, start = 0;
    while (i < inner.size()) {
        if (inner[i] == '<' || inner[i] == '>' || inner[i] == '=') {
            std::string o(1, inner[i]);
            if (i + 1 < inner.size() && inner[i + 1] == '=' && inner[i] != '=') o += '=', ++i;
            out += media_value_text(inner.substr(start, i + 1 - o.size() - start)) + " " + o + " ";
            start = ++i;
            continue;
        }
        ++i;
    }
    return out + media_value_text(inner.substr(start)) + ")";
}
std::string media_condition_text(std::string_view v) {
    v = trim(v);
    std::string l = lower(v);
    if (istarts(l, "not ") || istarts(l, "not(")) return "not " + media_in_parens_text(v.substr(3));
    std::vector<std::string_view> terms;
    std::string op;
    if (!condition_terms(v, terms, op)) return std::string(v);
    std::string out;
    for (size_t k = 0; k < terms.size(); ++k) out += (k ? " " + op + " " : "") + media_in_parens_text(terms[k]);
    return out;
}
std::string media_query_text(std::string_view q) {
    q = trim(q);
    std::string l = lower(q);
    if (q.empty() || q[0] == '(' || istarts(l, "not (") || istarts(l, "not(")) return media_condition_text(q);
    auto T = tokens(q);
    size_t i = 0;
    std::string out;
    if (lower(T[0]) == "not" || lower(T[0]) == "only") out = lower(T[i++]) + " ";
    if (i >= T.size() || !media_ident(T[i])) return std::string(q);
    out += lower(T[i++]);
    if (i < T.size()) {
        size_t at = l.find(" and ");
        if (lower(T[i]) != "and" || at == std::string::npos) return std::string(q);
        out += " and " + media_condition_text(q.substr(at + 5));
    }
    return out;
}
}  // namespace

std::string media_serialize(std::string_view list) {
    if (trim(list).empty()) return "";
    std::string out;
    for (auto q : split_top(list, ',')) out += (out.empty() ? "" : ", ") + media_query_text(q);
    return out;
}

// The query container of an element for a name (CSS Conditional 5, 3.1): its nearest ancestor with a container-type,
// and that name among its container-names when there is one
bool container_matches(const ContainerQuery& q, const Node* e, std::unordered_map<const Node*, std::pair<float, float>>* used) {
    for (const ContainerQuery* c = &q; c; c = c->outer.get()) {
        const Node* box = nullptr;
        for (const Node* a = e->parent; a && !box; a = a->parent) {
            if (a->type != Node::T::Element || !a->style) continue;
            const std::string& type = *style_keyword(*a->style, "container-type");
            if (type != "size" && type != "inline-size") continue;
            if (!c->name.empty()) {
                const std::string& names = *style_keyword(*a->style, "container-name");
                bool named = false;
                for (auto n : split_top(names, ' ')) named = named || trim(n) == c->name;
                if (!named) continue;
            }
            box = a;
        }
        if (!box) return false;  // no container: the query is unknown
        if (!box->hasBox) {      // not laid out yet: unknown too, until layout gives it a size
            if (used) (*used)[box] = {-1.f, -1.f};
            return false;
        }
        const Style& s = *box->style;
        float w = box->bw - s.border[1] - s.border[3] - s.padding[1].resolve(box->bw) - s.padding[3].resolve(box->bw);
        float h = box->bh - s.border[0] - s.border[2] - s.padding[0].resolve(box->bw) - s.padding[2].resolve(box->bw);
        if (used) (*used)[box] = {w, h};
        std::string cond = c->condition;  // inline-size and block-size are width and height in horizontal writing
        for (auto [from, to] : {std::pair<const char*, const char*>{"inline-size", "width"}, {"block-size", "height"}}) {
            size_t at;
            while ((at = cond.find(from)) != std::string::npos) cond.replace(at, strlen(from), to);
        }
        if (!media_query(cond, MediaEnv{std::max(0.f, w), std::max(0.f, h), 1})) return false;
    }
    return true;
}
bool media_matches(std::string_view list, const MediaEnv& env) {
    if (trim(list).empty()) return true;
    for (auto q : split_top(list, ','))
        if (media_query(q, env)) return true;
    return false;
}

void StyleEngine::build(float vw, float vh) {
    MediaEnv env{vw, vh, 1};
    keyframes_.clear();
    for (auto& a : sheets_)
        for (auto& [name, kf] : a.sheet->keyframes) keyframes_[name] = kf;
    all_.clear();
    sheetBuckets_.clear();
    scopes_.clear();
    hasLooksAcross_ = false;
    lineOrLetterRules_ = false;
    userActions_ = 0;
    hasMedia_ = false;
    // The layer order (CSS Cascade 5, 6.4.3): layers in the order their names first appear, each after the layers
    // nested in it; unlayered rules after every layer. Rank 0 is left for presentational hints.
    struct LayerNode {
        std::vector<int> kids;
        uint8_t rank = 0;
    };
    std::vector<LayerNode> tree(1);
    std::unordered_map<std::string, int> layerId{{"", 0}};
    std::function<int(const std::string&)> layerOf = [&](const std::string& full) -> int {
        auto found = layerId.find(full);
        if (found != layerId.end()) return found->second;
        size_t dot = full.rfind('.');
        int parent = dot == std::string::npos ? 0 : layerOf(full.substr(0, dot));  // a.b comes into being inside a
        tree.push_back({});
        int id = (int)tree.size() - 1;
        layerId[full] = id;
        tree[parent].kids.push_back(id);
        return id;
    };
    auto fullName = [](const std::string& prefix, const std::string& name) {
        return prefix.empty() ? name : name.empty() ? prefix : prefix + "." + name;
    };
    for (auto& a : sheets_) {
        if (a.ua) continue;
        if (!a.layer.empty()) layerOf(a.layer);
        for (auto& name : a.sheet->layers) layerOf(fullName(a.layer, name));
    }
    int next = 1;
    std::function<void(int)> rankFrom = [&](int id) {
        for (int k : tree[id].kids) rankFrom(k);
        tree[id].rank = (uint8_t)std::min(next++, 255);
    };
    rankFrom(0);
    // each sheet indexed once for what decides its rules (the sheet, its origin, layer, media gate and owner), and listed
    // for each tree it styles, its first rule's order there following the rules of the sheets before it there
    std::map<std::tuple<const Sheet*, bool, std::string, const MediaQuery*, const Node*>, uint32_t> indexed;
    std::unordered_map<const Node*, uint32_t> nextOrder;
    for (auto& [sh, ua, scope, layer, gate, owner] : sheets_) {
        bool gated = gate != nullptr;  // an import for media that never match (print) has no alternatives
        if (gated) hasMedia_ = true;
        if (gated && !media_matches(gate->text, env)) continue;
        const Node* styled = ua ? uaScope() : scope;
        uint32_t& next = nextOrder.try_emplace(styled, 1).first->second;
        auto [at, fresh] = indexed.try_emplace({sh, ua, layer, gate, owner}, (uint32_t)sheetBuckets_.size());
        scopes_[styled].push_back({at->second, next});
        next += (uint32_t)sh->rules.size();
        if (!fresh) continue;
        sheetBuckets_.emplace_back();
        uint32_t order = 0;
        for (auto& r : sh->rules) {
            ++order;
            if (r.media >= 0) {
                hasMedia_ = true;
                if (!media_matches(sh->media[r.media].text, env)) continue;
            }
            uint8_t rank = 0;
            if (!ua) rank = tree[layerOf(fullName(layer, r.layer >= 0 ? sh->layers[r.layer] : std::string()))].rank;
            all_.push_back({&r, order, ua, rank, owner});
            uint32_t idx = (uint32_t)all_.size() - 1;
            const Compound& last = r.sel.parts.back();
            if (last.never) continue;
            userActions_ |= user_actions(r.sel);
            bool gen = last.pseudoElement != 0;
            lineOrLetterRules_ = lineOrLetterRules_ || last.pseudoElement == 6 || last.pseudoElement == 7;
            Buckets& b = sheetBuckets_.back();
            if (!hasLooksAcross_) {
                std::function<bool(const Selector&)> looksAcross = [&](const Selector& sel) {
                    for (auto& c : sel.parts)
                        for (auto& p : c.pseudos)
                            if (p.list)
                                for (auto& one : *p.list)
                                    if ((p.k == Pseudo::Has && (one.combs[0] == '+' || one.combs[0] == '~')) || looksAcross(one)) return true;
                    return false;
                };
                hasLooksAcross_ = looksAcross(r.sel);
            }
            b.anyPseudo = b.anyPseudo || gen;
            std::vector<RuleKey> keys;
            if (gen || !rule_keys(last, keys)) {
                if (!last.id.empty()) (gen ? b.pseudoById : b.byId)[last.id].push_back(idx);
                else if (!last.classes.empty()) (gen ? b.pseudoByClass : b.byClass)[last.classes[0]].push_back(idx);
                else if (!last.tag.empty()) (gen ? b.pseudoByTag : b.byTag)[last.tag].push_back(idx);
                else (gen ? b.pseudoUni : b.uni).push_back(idx);
                continue;
            }
            for (auto& [kind, k] : keys) {
                switch (kind) {
                    case 0: b.byId[k].push_back(idx); break;
                    case 1: b.byClass[k].push_back(idx); break;
                    case 2: b.byTag[k].push_back(idx); break;
                    case 3: b.byAttr[k].push_back(idx); break;
                    default: b.root.push_back(idx); break;
                }
            }
        }
    }
}

// A new candidate stamp: the rules tried so far may be tried again
void StyleEngine::nextStamp() {
    if (++stamp_ == 0) {
        std::fill(seen_.begin(), seen_.end(), 0);
        stamp_ = 1;
    }
}

void StyleEngine::index(Document& d, float vw, float vh) {
    std::vector<std::tuple<uint64_t, bool, const Node*, std::string, std::string, const Node*>> from;
    from.reserve(sheets_.size());
    for (auto& a : sheets_) from.emplace_back(a.sheet->serial, a.ua, a.scope, a.layer, a.media ? a.media->text : std::string(), a.owner);
    if (from != builtFrom_ || vw != builtW_ || vh != builtH_) {
        build(vw, vh);
        builtFrom_ = std::move(from);
        builtW_ = vw;
        builtH_ = vh;
    }
    // the registered custom properties: the @property rules in sheet order, then the scripts' (which win)
    d.properties.clear();
    for (auto& a : sheets_)
        for (const PropertyRegistration& r : a.sheet->properties) d.properties[r.name] = r;
    for (const PropertyRegistration& r : d.scriptProperties) d.properties[r.name] = r;
}

bool StyleEngine::reindex(Document& d) {
    if (builtW_ < 0) return false;
    auto keyframes = keyframes_;
    auto registered = [&] {
        std::vector<std::tuple<std::string, std::string, bool, std::string>> out;
        for (auto& [name, r] : d.properties) out.emplace_back(name, r.syntax, r.inherits, r.initial);
        std::sort(out.begin(), out.end());
        return out;
    };
    auto properties = registered();
    index(d, builtW_, builtH_);
    return keyframes_ == keyframes && registered() == properties;
}

void StyleEngine::compute(Document& d, float vw, float vh) {
    containersUsed_.clear();
    g_vw = vw;
    g_vh = vh;
    g_rootFont = 16;
    index(d, vw, vh);
    g_properties = &d.properties;
    Style root;
    root.family = resolve_family("serif");
    counters_.clear();
    depth_ = 0;
    ++pass_;
    letterRules_.clear();
    hasTried_.clear();
    g_hasLog = &hasTried_;
    if (d.html) computeTree(d.html, root);
    g_hasLog = nullptr;
    g_cqFrom = nullptr;  // (lengths parsed outside styling have no container)
    g_cqUsed = nullptr;
    g_properties = nullptr;
}

bool StyleEngine::computeSubtrees(Document& d, const std::vector<Node*>& roots) {
    if (builtW_ < 0 || !d.html || !d.html->style) return false;
    g_properties = &d.properties;
    g_hasLog = &hasTried_;
    struct Done {
        ~Done() {
            g_properties = nullptr;
            g_hasLog = nullptr;
        }
    } done;
    // the element whose style a root inherits: its parent in the flat tree, or for a shadow root or a child of one, the host
    auto styleParent = [](Node* r) {
        Node* p = flat_parent(r);
        return p && p->isShadowRoot() ? p->parent : p;
    };
    for (Node* r : roots) {
        Node* parent = styleParent(r);
        if (!parent || parent->type != Node::T::Element || !parent->style) return false;
    }
    g_vw = builtW_;
    g_vh = builtH_;
    g_rootFont = d.html->style->fontSize;
    ++pass_;
    letterRules_.clear();
    for (Node* r : roots) {
        Node* parent = styleParent(r);
        noneDepth_ = 0;  // inside a display: none element there are no counters or generated content
        for (Node* a = parent; a && a->type == Node::T::Element && !noneDepth_; a = flat_parent(a))
            if (a->style && a->style->display == Display::None) noneDepth_ = 1;
        counters_.clear();
        depth_ = 0;
        if (r->isShadowRoot()) {  // (which has no style of its own: what it holds is styled under the host's)
            for (Node* k : FlatKids(r))
                if (k->type == Node::T::Element) computeTree(k, *parent->style);
        } else
            computeTree(r, *parent->style);
        noneDepth_ = 0;
    }
    counters_.clear();
    depth_ = 0;
    renumber(d.html);
    g_cqFrom = nullptr;
    g_cqUsed = nullptr;
    return true;
}

std::vector<Node*> StyleEngine::hasAnchorsChanged(const std::vector<Node*>& changed) {
    std::vector<Node*> anchors;
    if (hasTried_.empty()) return anchors;
    std::unordered_set<const Node*> checked;
    auto check = [&](Node* a) {
        if (a->type != Node::T::Element || !checked.insert(a).second) return;
        auto it = hasTried_.find(a);
        if (it == hasTried_.end()) return;
        bool moved = false;
        for (HasTried& t : it->second) {
            g_selectorScope = t.scope;
            g_scopeRole = t.role;
            bool now = has_relative_now(*t.has, a);
            moved = moved || now != t.matched;
            t.matched = now;
        }
        if (moved) anchors.push_back(a);
    };
    // :has() looks at an element's descendants, or at its later siblings and theirs, in its own tree
    for (Node* e : changed) {
        if (hasLooksAcross_)  // (a change of e's children: their earlier siblings)
            for (auto& k : e->kids) check(k.get());
        for (Node* a = e; a && a->type == Node::T::Element; a = a->parent) {
            check(a);
            if (hasLooksAcross_ && a->parent)
                for (auto& sibling : a->parent->kids) {
                    if (sibling.get() == a) break;
                    check(sibling.get());
                }
        }
    }
    g_selectorScope = nullptr;
    g_scopeRole = 0;
    return anchors;
}

namespace {
// Puts text in a generated box (a pseudo-element's, or a marker's), whose only child is its text, if it has any
void set_box_text(Node* box, std::string text) {
    if (!box->kids.empty()) {
        box->kids[0]->text = std::move(text);
        return;
    }
    if (text.empty()) return;
    auto t = std::make_unique<Node>();
    t->type = Node::T::Text;
    t->text = std::move(text);
    box->append(std::move(t));
}
}  // namespace

// The text of a list item's marker (CSS Lists 3, 3): its content, or by default the item's number in its
// list-style-type. False when it has no marker (content: none, or list-style: none without an image).
bool StyleEngine::markerText(Node* e, const Style& li, const Style& marker, bool inside, std::string& text) {
    std::string content = lower(trim(marker.content));
    if (content == "none") return false;
    if (content.empty() || content == "normal") {
        // list-style-type: none has no text, but an image may still show (list-style-image)
        if (li.listStyle == 4 && li.listImage.empty()) return false;
        if (li.listStyle != 4) text = counter_text(li.listItem, li.listStyle) + (list_style_numeric(li.listStyle) ? "." : "") + (inside ? " " : "");
        return true;
    }
    return generatedText(e, marker, text);
}

// After styling only some subtrees, which started their counters afresh, the counters of the whole page are applied
// again in tree order, and the texts that show them (markers, content with counter() or counters()) made again
void StyleEngine::renumber(Node* e) {
    Style& s = *e->style;
    if (s.display == Display::None) return;
    applyCounters(s, s.display == Display::ListItem, depth_);
    for (Node* m : {e->marker.get(), e->outsideMarker.get()}) {
        std::string text;
        if (m && m->style && markerText(e, s, *m->style, m == e->marker.get(), text)) set_box_text(m, std::move(text));
    }
    auto showCounters = [&](Node* box) {
        std::string text;
        if (box->style->content.find("counter") != std::string::npos && generatedText(e, *box->style, text)) set_box_text(box, std::move(text));
    };
    if (e->before && e->before->style) {
        applyCounters(*e->before->style, false, depth_ + 1);
        showCounters(e->before.get());
    }
    ++depth_;
    for (Node* k : FlatKids(e))
        if (k->type == Node::T::Element && k->style && k != e->before.get() && k != e->after.get() && k != e->marker.get() && k != e->firstLetter.get()) renumber(k);
    if (e->after && e->after->style) {
        applyCounters(*e->after->style, false, depth_);
        showCounters(e->after.get());
    }
    --depth_;
    while (!counters_.empty() && counters_.back().depth > depth_) counters_.pop_back();
}

void StyleEngine::computeTree(Node* e, const Style& parent) {
    e->styleDirty = false;
    computeElem(e, parent);
    if (e->name == "html") g_rootFont = e->style->fontSize;
    if (e->style->display == Display::None) {
        // what is below has computed values too (CSSOM 9: getComputedStyle), though no boxes, counters or generated content
        ++noneDepth_;
        ++depth_;
        for (Node* k : FlatKids(e))
            if (k->type == Node::T::Element) computeTree(k, *e->style);
        --depth_;
        --noneDepth_;
        return;
    }
    if (e->shadow)  // children no slot takes are not rendered: FlatKids leaves them out, and they keep no style
        for (auto& k : e->kids) k->style.reset();
    ++depth_;
    for (Node* k : FlatKids(e))
        if (k->type == Node::T::Element && k != e->before.get() && k != e->after.get() && k != e->marker.get() && k != e->firstLetter.get())
            computeTree(k, *e->style);
    if (auto it = letterRules_.find(e); it != letterRules_.end()) {
        // ::first-letter whose letter is in a descendant (2.2.1): the first text in flow, through inline elements
        // and block containers; none when something else comes first (a picture, an inline-block, generated content)
        Cascade L = std::move(it->second);
        letterRules_.erase(it);
        Node* holder = nullptr;
        const Node* text = nullptr;
        std::function<bool(Node*)> find = [&](Node* n) {
            for (Node* k : FlatKids(n)) {
                if (k->type == Node::T::Text) {
                    if (k->text.find_first_not_of(" \t\n\r\f") == std::string::npos) continue;
                    holder = n, text = k;
                    return true;
                }
                if (k->type != Node::T::Element || !k->style || k->style->display == Display::None || k == n->marker.get()) continue;
                const Style& ks = *k->style;
                if (ks.floatSide || ks.position == 2 || ks.position == 3) continue;  // (out of flow)
                if (replaced_like(k) || k->before || !(ks.display == Display::Inline || ks.display == Display::Block || ks.display == Display::ListItem))
                    return true;
                if (find(k)) return true;
            }
            return false;
        };
        find(e);
        if (holder && text && holder != e) letterInto(e, holder, text, L);
    }
    if (e->after) {  // ::after comes after the children in tree order, so its counters are known only now
        applyCounters(*e->after->style, false, depth_);
        std::string text;
        if (!generatedText(e, *e->after->style, text)) e->after.reset();
        else if (!text.empty()) {
            auto t = std::make_unique<Node>();
            t->type = Node::T::Text;
            t->text = std::move(text);
            e->after->append(std::move(t));
        }
    }
    --depth_;
    while (!counters_.empty() && counters_.back().depth > depth_) counters_.pop_back();
}

namespace {
// The counters a counter-reset, counter-increment or counter-set value names, each with its number (CSS Lists 3, 4)
std::vector<std::pair<std::string, int>> counter_list(std::string_view v, int dflt) {
    std::vector<std::pair<std::string, int>> out;
    size_t i = 0;
    while (i < v.size()) {
        while (i < v.size() && isws(v[i])) ++i;
        size_t st = i;
        while (i < v.size() && !isws(v[i])) ++i;
        std::string_view w = v.substr(st, i - st);
        if (w.empty()) break;
        if (w.size() > 9 && w.substr(0, 9) == "reversed(" && w.back() == ')') w = w.substr(9, w.size() - 10);
        bool number = isdigit_(w[0]) || ((w[0] == '-' || w[0] == '+') && w.size() > 1 && isdigit_(w[1]));
        if (number) {
            if (!out.empty()) out.back().second = atoi(std::string(w).c_str());
        } else if (w != "none")
            out.push_back({std::string(w), dflt});
    }
    return out;
}
}  // namespace

// Resets, then increments, then sets (CSS Lists 3, 4.5). A list item increments list-item by one unless its
// counter-increment names that counter.
void StyleEngine::applyCounters(Style& s, bool listItem, int depth) {
    // An element takes over its previous sibling's counters only where its parent has none of that name (4.5.1):
    // a nested reset ends with the element that made it
    for (size_t i = counters_.size(); i-- > 0 && counters_[i].depth == depth;) {
        bool outer = false;
        for (size_t j = 0; j < i && !outer; ++j) outer = counters_[j].depth < depth && counters_[j].name == counters_[i].name;
        if (outer) counters_.erase(counters_.begin() + (std::ptrdiff_t)i);
    }
    for (auto& [name, v] : counter_list(s.counterReset, 0)) {
        for (size_t i = counters_.size(); i-- > 0;)
            if (counters_[i].name == name) {
                if (counters_[i].depth == depth) counters_.erase(counters_.begin() + (std::ptrdiff_t)i);  // a sibling's
                break;
            }
        counters_.push_back({name, v, depth});
    }
    auto innermost = [&](const std::string& name) -> Counter& {
        for (size_t i = counters_.size(); i-- > 0;)
            if (counters_[i].name == name) return counters_[i];
        counters_.push_back({name, 0, depth});  // none in scope: the element makes one
        return counters_.back();
    };
    bool namesListItem = false;
    for (auto& [name, v] : counter_list(s.counterIncrement, 1)) {
        namesListItem = namesListItem || name == "list-item";
        innermost(name).value += v;
    }
    if (listItem && !namesListItem) innermost("list-item").value += 1;
    for (auto& [name, v] : counter_list(s.counterSet, 0)) innermost(name).value = v;
    if (listItem) s.listItem = innermost("list-item").value;
}

bool list_style_numeric(uint8_t style) { return style > 2 && style != 4 && style != 11 && style != 12; }

bool is_empty_element(const Node* e) {
    for (auto& k : e->kids)
        if (k->type == Node::T::Element || (k->type == Node::T::Text && !k->text.empty())) return false;
    return true;
}
std::string counter_text(int value, uint8_t style) {
    auto alphabetic = [](int v, const char* const* digits, int n) {  // bijective base n: a, b, ... z, aa, ab ...
        std::vector<const char*> r;
        for (; v > 0; v = (v - 1) / n) r.push_back(digits[(v - 1) % n]);
        std::string s;
        for (auto it = r.rbegin(); it != r.rend(); ++it) s += *it;
        return s;
    };
    static const char* const lower[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
                                        "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"};
    static const char* const upper[] = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
                                        "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"};
    static const char* const greek[] = {"\xCE\xB1", "\xCE\xB2", "\xCE\xB3", "\xCE\xB4", "\xCE\xB5", "\xCE\xB6", "\xCE\xB7", "\xCE\xB8",
                                        "\xCE\xB9", "\xCE\xBA", "\xCE\xBB", "\xCE\xBC", "\xCE\xBD", "\xCE\xBE", "\xCE\xBF", "\xCF\x80",
                                        "\xCF\x81", "\xCF\x83", "\xCF\x84", "\xCF\x85", "\xCF\x86", "\xCF\x87", "\xCF\x88", "\xCF\x89"};
    switch (style) {
        case 0: return "\xE2\x80\xA2";
        case 1: return "\xE2\x97\xA6";
        case 2: return "\xE2\x96\xAA";
        case 4: return "";
        case 11: return "\xE2\x96\xBE";  // a small triangle pointing down
        case 12: return "\xE2\x96\xB8";  // and one pointing right, for left to right text
        case 5:
        case 6:
        case 10:
            if (value >= 1) return alphabetic(value, style == 5 ? lower : style == 6 ? upper : greek, style == 10 ? 24 : 26);
            break;
        case 7:
        case 8:
            if (value >= 1 && value <= 3999) {
                static const std::pair<int, const char*> t[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"},
                                                                {50, "l"},   {40, "xl"},  {10, "x"},  {9, "ix"},   {5, "v"},   {4, "iv"}, {1, "i"}};
                std::string r;
                for (auto& [v, s] : t)
                    for (; value >= v; value -= v) r += s;
                if (style == 8)
                    for (auto& ch : r) ch = (char)toupper((unsigned char)ch);
                return r;
            }
            break;
        case 9:
            if (value >= 0 && value < 10) return "0" + std::to_string(value);  // the minus sign counts towards the padding

            break;
    }
    return std::to_string(value);
}

namespace {
// Which LineProp properties an element's sorted cascade sets: the last declaration of each decides, and inherit or
// unset leave it to what the element inherits from (on a first line, the line)
uint16_t own_line_props(const std::vector<std::pair<uint64_t, const Decl*>>& L) {
    uint16_t bits = 0;
    for (auto& p : L) {
        const std::string& prop = p.second->prop;
        uint16_t b = prop == "color"            ? LP_Color
                     : prop == "font"           ? LP_Family | LP_Size | LP_Weight | LP_Italic | LP_LineHeight
                     : prop == "font-family"    ? LP_Family
                     : prop == "font-size"      ? LP_Size
                     : prop == "font-weight"    ? LP_Weight
                     : prop == "font-style"     ? LP_Italic
                     : prop == "line-height"    ? LP_LineHeight
                     : prop == "letter-spacing" ? LP_LetterSpacing
                     : prop == "word-spacing"   ? LP_WordSpacing
                     : prop == "text-transform" ? LP_Transform
                     : prop == "text-shadow"    ? LP_Shadow
                                                : 0;
        if (!b) continue;
        std::string v = lower(trim(p.second->val));
        if (v == "inherit" || v == "unset") bits &= ~b;
        else bits |= b;
    }
    return bits;
}
}  // namespace

// The registered custom properties of an element (CSS Properties and Values API 1, 2): a value it declares that fits
// the syntax computes (lengths in px with its font size); one that does not, after var() is substituted, is invalid
// at computed-value time, as is a cycle: an inherited property then takes the parent's value, another its initial
// value. A property that is not inherited and that the element does not set has its initial value, not the parent's.
void StyleEngine::computeRegistered(Style& s, const Style& parent, const std::unordered_map<std::string, std::string>& declared) {
    if (!g_properties || g_properties->empty()) return;
    std::unordered_map<std::string, std::string> computed;
    for (auto& [name, r] : *g_properties) {
        auto it = declared.find(name);
        if (it == declared.end()) {
            if (!r.inherits) computed[name] = r.initial;
            continue;
        }
        const std::string* inheritedValue = parent.vars ? parent.vars->find(name) : nullptr;
        std::string fromParent = inheritedValue ? *inheritedValue : r.initial;
        std::string v = subst_vars(it->second, s, 0), kw = lower(trim(v)), out;
        if (kw == "initial" || (kw == "unset" && !r.inherits)) out = r.initial;
        else if (kw == "inherit" || (kw == "unset" && r.inherits)) out = fromParent;
        else if (trim(v).empty()) out = r.inherits ? fromParent : r.initial;
        else if (r.syntax == "*") out = std::string(trim(v));
        else if (!syntax_compute(syntax_of(r.syntax), v, s.fontSize, out)) out = r.inherits ? fromParent : r.initial;
        computed[name] = out;
    }
    if (!computed.empty()) s.vars = VarMap::over(s.vars, std::move(computed));
}

// A border or outline width "snapped as a border width" (CSS Backgrounds 3, 3.2, by CSS Values 4's rule): one under a
// device pixel is one, a wider one is cut to whole pixels. (A device pixel is a CSS pixel here: styles are computed at a pixel ratio of 1.)
static float snappedBorderWidth(float w) { return w > 0 && w < 1 ? 1.f : std::floor(w + 1e-4f); }
// The computed border and outline widths and colours (CSS Backgrounds 3, 3.2 and 3.3; CSS UI 4, 4.1): a side with no
// border (none or hidden) is 0 wide, the widths are snapped, and currentcolor is the element's colour
static void computeBorders(Style& s) {
    for (int i = 0; i < 4; ++i) {
        s.border[i] = s.borderStyle[i] == LS_None || s.borderStyle[i] == LS_Hidden ? 0 : snappedBorderWidth(s.border[i]);
        if (s.borderColor[i].a < 0) s.borderColor[i] = s.color;
    }
    s.outlineWidth = snappedBorderWidth(s.outlineWidth);
}

void StyleEngine::computeElem(Node* e, const Style& parent) {
    auto s = std::make_unique<Style>();
    inherit(*s, parent);
    g_cqFrom = e->parent;
    g_cqUsed = &containersUsed_;

    // A sheet of a shadow tree styles the elements of that tree, its host (:host) and the host's children
    // (::slotted()); the document's sheets style everything else. User-agent rules apply everywhere.
    const Node* own = g_shadowRoots ? shadow_root_of(e) : nullptr;
    const Node* asHost = e->shadow.get();
    const Node* asSlotted = e->parent && e->parent->shadow ? e->parent->shadow.get() : nullptr;
    // the rules that may match, from the buckets of the sheets of those trees; their order does not matter, as the
    // cascade sorts. A sheet in two of those trees, or twice in one, gives its rules for each place it has.
    cand_.clear();
    if (seen_.size() < all_.size()) seen_.resize(all_.size(), 0);
    uint32_t base = 0;
    uint8_t from = 0;
    auto addList = [&](const std::vector<uint32_t>& list) {
        for (uint32_t i : list)
            if (seen_[i] != stamp_) {
                seen_[i] = stamp_;
                cand_.push_back({i, base, from});
            }
    };
    auto addAll = [&](const std::unordered_map<std::string, std::vector<uint32_t>>& m, const std::string& k) {
        auto it = m.find(k);
        if (it != m.end()) addList(it->second);
    };
    const Node* reach[4] = {uaScope(), own, asHost, asSlotted};
    // each sheet that styles one of those trees, with the tree it reaches the element from (pseudo: its rules for
    // pseudo-elements)
    auto eachSheet = [&](bool pseudo, auto&& add) {
        for (int r = 0; r < 4; ++r) {
            if (r >= 2 && !reach[r]) continue;
            auto found = scopes_.find(reach[r]);
            if (found == scopes_.end()) continue;
            for (const ScopeSheet& in : found->second) {
                const Buckets& b = sheetBuckets_[in.sheet];
                if (pseudo && !b.anyPseudo) continue;
                nextStamp();
                base = in.base;
                from = (uint8_t)r;
                add(b);
            }
        }
    };
    eachSheet(false, [&](const Buckets& b) {
        if (!e->id.empty()) addAll(b.byId, e->id);
        for (auto& c : e->classes) addAll(b.byClass, c);
        addAll(b.byTag, e->name);
        for (auto& [name, value] : e->attrs) addAll(b.byAttr, name);
        if (e->parent && e->parent->type == Node::T::Document) addList(b.root);
        addList(b.uni);
    });

    std::vector<std::pair<uint64_t, const Decl*>> L;
    std::vector<Decl> H;
    hints(e, H);
    for (auto& d : H) L.push_back({key(1, 0, 0), &d});
    for (const Candidate& c : cand_) {
        const IR& ir = all_[c.rule];
        int role = c.reach <= 1 ? 0 : c.reach - 1;  // (own tree or user agent: 0, as host: 1, as slotted: 2)
        uint32_t order = c.base + ir.order;
        g_selectorScope = c.reach == 0 ? own : reach[c.reach];
        g_scopeRole = role;
        int hops = -1;
        bool hit = (ir.r->scope ? scoped_rule_matches(*ir.r, e, ir.owner, hops) : match_at(ir.r->sel, (int)ir.r->sel.parts.size() - 1, e)) &&
                   (!ir.r->container || container_matches(*ir.r->container, e, &containersUsed_));
        g_selectorScope = nullptr;
        g_scopeRole = 0;
        if (!hit) continue;
        for (const Decl& d : *ir.r->decls) {
            int lvl = d.important ? (ir.ua ? 5 : 3) : (ir.ua ? 0 : 1);
            // rules that reach out of a shadow tree give way to the outer tree's own rules for the element (CSS Scoping 3.4)
            L.push_back({key(lvl, role ? 0 : ir.r->sel.spec, role ? 0 : order, role ? 0 : ir.layerRank, role ? -1 : hops), &d});
        }
    }
    std::vector<Decl> IL;
    if (auto st = e->attr("style")) {
        IL = parse_decls(*st);
        for (auto& d : IL) L.push_back({key(d.important ? 4 : 2, 0, 0), &d});
    }
    std::vector<Decl> AL;  // the animation origin: after the style attribute's normal declarations
    for (auto& [prop, val] : e->animated) AL.push_back({prop, val, false});
    for (auto& d : AL) L.push_back({key(2, 0xFFFFFF, 0xFFFFFF), &d});
    std::stable_sort(L.begin(), L.end(), [](auto& a, auto& b) { return a.first < b.first; });

    // Pass 0: custom properties.
    bool anyVar = false;
    for (auto& p : L)
        if (p.second->prop.size() > 2 && p.second->prop[0] == '-' && p.second->prop[1] == '-') anyVar = true;
    std::unordered_map<std::string, std::string> declared;  // (the registered ones this element sets)
    if (anyVar) {
        std::unordered_map<std::string, std::string> set;
        for (auto& p : L)
            if (p.second->prop.size() > 2 && p.second->prop[0] == '-' && p.second->prop[1] == '-') set[p.second->prop] = p.second->val;
        if (g_properties)
            for (auto& [name, value] : set)
                if (g_properties->count(name)) declared[name] = value;
        s->vars = VarMap::over(s->vars, std::move(set));
    }
    s->ownLine = own_line_props(L);
    // Pass 1: font properties (em units elsewhere depend on font-size), direction and writing-mode (which flow-relative
    // properties map by: CSS Logical 1, 2). Pass 2: the rest.
    auto first = [](const std::string& pr) { return istarts(pr, "font") || pr == "direction" || pr == "writing-mode"; };
    for (auto& p : L)
        if (first(p.second->prop)) apply(*s, parent, p.second->prop, p.second->val);
    resolve_keyword_font_size(*s);
    computeRegistered(*s, parent, declared);
    for (auto& p : L) {
        const std::string& pr = p.second->prop;
        if (!first(pr) && !(pr.size() > 1 && pr[0] == '-' && pr[1] == '-')) apply(*s, parent, pr, p.second->val);
    }
    computeBorders(*s);
    // No compositor yet: fully transparent elements are simply not painted (unless an animation would reveal them).
    resolveAnimations(e, *s, parent);
    computeBorders(*s);  // (an animated width is snapped too)
    if (s->opacity0 && !s->animOpacity) s->hidden = true;  // (an animation of something else leaves it unseen)
    // an element whose opacity runs is painted with it (anim.h), and one that is a box as a group with its opacity
    bool box = s->display != Display::Inline && s->display != Display::None && s->display != Display::Contents;
    bool element = e->ns == 0 || (e->ns == 1 && e->name == "svg" && !(e->parent && e->parent->ns == 1));
    s->opacityGroup = s->opacity < 1 && !s->opacity0 && box && element && !(e->parent && e->parent->type == Node::T::Document);
    s->alpha = parent.alpha * (s->animOpacity || s->opacityGroup ? 1.f : s->opacity);
    // display: contents (CSS Display 3, Appendix B): replaced elements and form controls, which have no children to
    // show in their place, compute to none; the root element is blockified
    if (s->display == Display::Contents) {
        if (e->parent && e->parent->type == Node::T::Document) s->display = Display::Block;
        else if (e->ns == 0 && (replaced_like(e) || e->name == "br" || e->name == "wbr" || e->name == "meter" || e->name == "progress" ||
                                e->name == "canvas" || e->name == "embed" || e->name == "object" || e->name == "audio" ||
                                e->name == "iframe" || e->name == "img" || e->name == "video" || e->name == "frame" ||
                                e->name == "frameset" || e->name == "input" || e->name == "textarea" || e->name == "select"))
            s->display = Display::None;
    }
    // Flex and grid items are blockified (CSS Display 3, 2.7)
    if (parent.display == Display::Flex || parent.display == Display::InlineFlex || parent.display == Display::Grid ||
        parent.display == Display::InlineGrid) {
        if (s->display == Display::Inline || s->display == Display::InlineBlock || internal_table(s->display)) s->display = Display::Block;
        else if (s->display == Display::InlineFlex) s->display = Display::Flex;
        else if (s->display == Display::InlineGrid) s->display = Display::Grid;
    }
    // An element in the top layer is absolutely positioned when it is not fixed (CSS Position 4, 5.1)
    if ((e->overlay & TL_InTopLayer) && s->position != 2 && s->position != 3) s->position = 2;
    // Out-of-flow boxes are blockified (CSS 2 9.7); an absolutely positioned box does not float.
    if (s->position == 2 || s->position == 3) s->floatSide = 0;
    if (s->position == 2 || s->position == 3 || s->floatSide) {
        s->inlineOrigin = s->display == Display::Inline || s->display == Display::InlineBlock || s->display == Display::InlineFlex ||
                          s->display == Display::InlineGrid;
        if (s->display == Display::Inline || s->display == Display::InlineBlock || internal_table(s->display)) s->display = Display::Block;
        else if (s->display == Display::InlineFlex) s->display = Display::Flex;
        else if (s->display == Display::InlineGrid) s->display = Display::Grid;
    }
    // Overflow applies to block, flex and grid containers and to replaced elements (CSS Overflow 3, 3): an inline box
    // neither clips nor scrolls what it holds, though its computed value, which scripts read, stays
    if (s->display == Display::Inline && !replaced_like(e)) s->overflow = 0;
    e->style = std::move(s);
    g_cqFrom = e;  // (its pseudo-elements' container may be the element itself)
    if (e->style->display != Display::None && noneDepth_ == 0) applyCounters(*e->style, e->style->display == Display::ListItem, depth_);

    // The pseudo-elements (CSS Pseudo 4): ::marker of a list item (CSS Lists 3, 3.1), ::before and ::after (CSS 2
    // 12.1), ::backdrop under an element of the top layer (CSS Position 4, 5.2) and ::placeholder of a control with a
    // placeholder. The rules for them cascade like the element's own, over its style.
    e->marker.reset();
    e->outsideMarker.reset();
    e->before.reset();
    e->after.reset();
    e->backdrop.reset();
    e->placeholder.reset();
    e->fileButton.reset();
    e->pseudoProbes.clear();
    bool keepLetter = false;  // (an ancestor's, when that ancestor is not restyled in this pass)
    if (e->firstLetterOrigin)
        for (const Node* a = e->parent; a; a = a->parent)
            if (a == e->firstLetterOrigin) {
                keepLetter = a->styledPass != pass_;
                break;
            }
    if (!keepLetter) {
        e->firstLetter.reset();
        e->firstLetterRest.reset();
        e->firstLetterOf = nullptr;
        e->firstLetterOrigin = nullptr;
    }
    e->styledPass = pass_;
    e->firstLine.reset();
    bool rendered = e->style->display != Display::None && noneDepth_ == 0;
    e->wasRendered = rendered;
    bool topLayer = (e->overlay & TL_InTopLayer) && e->style->display != Display::None;  // it has a ::backdrop
    bool listItem = rendered && e->style->display == Display::ListItem && !replaced_like(e);
    bool placeholder = rendered && e->ns == 0 && (e->name == "input" || e->name == "textarea") && e->attr("placeholder");
    Cascade P[11];
    std::vector<std::pair<std::string, Cascade>> highlightRules;  // (::highlight(name), by name)
    if (!rendered && !topLayer) return;
    cand_.clear();
    eachSheet(true, [&](const Buckets& b) {
        if (!e->id.empty()) addAll(b.pseudoById, e->id);
        for (auto& c : e->classes) addAll(b.pseudoByClass, c);
        addAll(b.pseudoByTag, e->name);
        addList(b.pseudoUni);
    });
    for (const Candidate& c : cand_) {
        const IR& ir = all_[c.rule];
        int role = c.reach <= 1 ? 0 : c.reach - 1;  // (own tree or user agent: 0, as host: 1, as slotted: 2)
        uint32_t order = c.base + ir.order;
        g_selectorScope = c.reach == 0 ? own : reach[c.reach];
        g_scopeRole = role;
        int hops = -1;
        bool hit = (ir.r->scope ? scoped_rule_matches(*ir.r, e, ir.owner, hops) : match_at(ir.r->sel, (int)ir.r->sel.parts.size() - 1, e)) &&
                   (!ir.r->container || container_matches(*ir.r->container, e, &containersUsed_));
        g_selectorScope = nullptr;
        g_scopeRole = 0;
        if (!hit) continue;
        const Compound& last = ir.r->sel.parts.back();
        Cascade* into = last.pseudoElement != 9 ? &P[last.pseudoElement] : nullptr;
        if (!into) {
            for (auto& [name, L] : highlightRules)
                if (name == last.highlight) into = &L;
            if (!into) into = &highlightRules.emplace_back(last.highlight, Cascade{}).second;
        }
        for (const Decl& d : *ir.r->decls) {
            int lvl = d.important ? (ir.ua ? 5 : 3) : (ir.ua ? 0 : 1);
            into->push_back({key(lvl, role ? 0 : ir.r->sel.spec, role ? 0 : order, role ? 0 : ir.layerRank, role ? -1 : hops), &d});
        }
    }
    if (listItem) makeMarker(e, P[5]);
    bool generated = rendered && !replaced_like(e);
    for (uint8_t kind = 1; kind <= 2; ++kind)
        if (generated && !P[kind].empty()) computePseudo(e, kind, P[kind]);
    if (topLayer && !P[3].empty()) computePseudo(e, 3, P[3]);
    if (placeholder) computePseudo(e, 4, P[4]);
    if (rendered && e->ns == 0 && e->name == "input" && input_type(e) == "file") computePseudo(e, 10, P[10]);
    // the rules of pseudo-elements that have no box (an element that is no list item, a first letter that is
    // generated content's), kept for getComputedStyle
    for (uint8_t kind : {3, 4, 5, 6, 7})
        if (!P[kind].empty() && !(kind == 3 ? e->backdrop.get() : kind == 4 ? e->placeholder.get() : kind == 5 ? e->marker.get() : kind == 6 ? e->firstLetter.get() : nullptr) &&
            (e->pseudoProbes.size() <= kind || !e->pseudoProbes[kind])) {
            if (e->pseudoProbes.size() <= kind) e->pseudoProbes.resize(kind + 1);
            auto probe = std::make_unique<Node>();
            probe->type = Node::T::Element;
            probe->parent = e;
            probe->style = pseudoStyleOf(kind, P[kind], *e->style);
            e->pseudoProbes[kind] = std::move(probe);
        }
    if (generated && !P[6].empty() && !e->before) {
        // ::first-letter of a block container whose first content is its own text: the punctuation before the first
        // letter, and the letter (CSS Pseudo 4, 2.2.1)
        Display d = e->style->display;
        bool container = d == Display::Block || d == Display::ListItem || d == Display::InlineBlock || d == Display::Cell ||
                         d == Display::Flex || d == Display::Grid;
        const Node* text = nullptr;
        for (auto& k : e->kids) {
            if (k->type == Node::T::Text) {
                if (k->text.find_first_not_of(" \t\n\r\f") == std::string::npos) continue;
                text = k.get();
            }
            break;  // (an element first: its own first letter, which is not looked for here)
        }
        if (container && d != Display::Flex && d != Display::Grid) {
            if (text) letterInto(e, e, text, P[6]);
            else letterRules_[e] = P[6];  // (its first text is a descendant's: found once they are styled)
        }
    }
    if (rendered) firstLineStyles(e, P[7]);
    if (!P[8].empty()) {  // ::selection: its colour and background, over what the parent's passes down
        std::stable_sort(P[8].begin(), P[8].end(), [](auto& a, auto& b) { return a.first < b.first; });
        Style hl = *e->style;
        hl.bg = Color{};
        bool color = false, bg = false;
        for (auto& p : P[8]) {
            const std::string& pr = p.second->prop;
            if (pr == "color") color = true;
            else if (pr == "background-color" || pr == "background") bg = true;
            else continue;
            apply(hl, *e->style, pr, p.second->val);
        }
        if (color) e->style->selColor = hl.color;
        if (bg) e->style->selBg = hl.bg;
        e->style->selStyled = e->style->selStyled || color || bg;
    }
    if (!highlightRules.empty()) {  // ::highlight(name): its colour and background, over what the parent's passes down
        auto list = std::make_shared<std::vector<Style::HighlightStyle>>(e->style->highlights ? *e->style->highlights : std::vector<Style::HighlightStyle>{});
        for (auto& [name, L] : highlightRules) {
            std::stable_sort(L.begin(), L.end(), [](auto& a, auto& b) { return a.first < b.first; });
            Style::HighlightStyle* h = nullptr;
            for (auto& k : *list)
                if (k.name == name) h = &k;
            if (!h) h = &list->emplace_back(Style::HighlightStyle{name});
            Style hl = *e->style;
            hl.bg = Color{};
            for (auto& p : L) {
                const std::string& pr = p.second->prop;
                if (pr != "color" && pr != "background-color" && pr != "background") continue;
                apply(hl, *e->style, pr, p.second->val);
                (pr == "color" ? h->color : h->bg) = pr == "color" ? hl.color : hl.bg;
            }
        }
        e->style->highlights = std::move(list);
    }
}

namespace {
// An element's style on a first formatted line (CSS Pseudo 4, 2.1.1): the line is as an inline box round its
// content, so what ::first-line can set comes from the line's style wherever the element's own rules do not set it.
// Text decorations go on to everything on the line (CSS Text Decoration 3, 2.1).
std::unique_ptr<Style> style_on_line(const Style& own, const Style& line) {
    auto s = std::make_unique<Style>(own);
    uint16_t keep = own.ownLine;
    if (!(keep & LP_Color)) s->color = line.color;
    if (!(keep & LP_Family)) s->family = line.family;
    if (!(keep & LP_Size)) s->fontSize = line.fontSize, s->fontKw = line.fontKw;
    if (!(keep & LP_Weight)) s->weight = line.weight;
    if (!(keep & LP_Italic)) s->italic = line.italic;
    if (!(keep & LP_LineHeight)) s->lhPx = line.lhPx, s->lhFactor = line.lhFactor;
    if (!(keep & LP_LetterSpacing)) s->letterSpacing = line.letterSpacing;
    if (!(keep & LP_WordSpacing)) s->wordSpacing = line.wordSpacing;
    if (!(keep & LP_Transform)) s->textTransform = line.textTransform;
    if (!(keep & LP_Shadow)) s->textShadow = line.textShadow;
    s->underline = own.underline || line.underline;
    s->strike = own.strike || line.strike;
    return s;
}
// What ::first-line rules may set (CSS Pseudo 4, 2.1.3): font, color and background properties, the inline
// typesetting ones and text decoration
bool first_line_property(std::string_view p) {
    return istarts(p, "font") || p == "color" || istarts(p, "background") || p == "letter-spacing" || p == "word-spacing" ||
           p == "line-height" || p == "text-transform" || istarts(p, "text-decoration") || p == "text-shadow";
}
}  // namespace

// The styles of e's boxes on its block's first formatted line (CSS Pseudo 4, 2.1). A block container's first line
// has its ::first-line rules over what the block parent's first line passes down, when it is that line too (e is
// the first thing in its parent's flow); an inline box on such a line, and generated content there, have their own
// style on it.
void StyleEngine::firstLineStyles(Node* e, Cascade& L) {
    const Style& own = *e->style;
    Display d = own.display;
    Node* fp = flat_parent(e);
    const Style* outer = fp && fp->firstLine ? fp->firstLine.get() : nullptr;
    if (outer && d != Display::Inline && d != Display::Contents) {
        bool inFlow = (d == Display::Block || d == Display::ListItem) && !own.floatSide && own.position != 2 && own.position != 3;
        bool first = inFlow && fp == e->parent && !fp->before && !fp->marker;
        for (auto& k : fp->kids) {  // nothing before it in the parent's flow: no text and no other box
            if (!first || k.get() == e) break;
            if (k->type == Node::T::Text) first = k->text.find_first_not_of(" \t\n\r\f") == std::string::npos;
            else if (k->type == Node::T::Element && k->style && k->style->display != Display::None)
                first = k->style->floatSide || k->style->position == 2 || k->style->position == 3;
        }
        if (!first) outer = nullptr;
    }
    std::unique_ptr<Style> line = outer ? style_on_line(own, *outer) : nullptr;
    bool container = d == Display::Block || d == Display::ListItem || d == Display::InlineBlock || d == Display::Cell;
    if (container && (line || !L.empty())) {
        // the line of a block: its background is its own (an inline box's round the line), else what passes down
        Color passedBg = outer ? outer->bg : Color{};
        if (!line) line = std::make_unique<Style>(own);
        line->bg = passedBg;
        line->bgImages = nullptr;
        std::stable_sort(L.begin(), L.end(), [](auto& a, auto& b) { return a.first < b.first; });
        const Style base = *line;
        for (auto& p : L)
            if (istarts(p.second->prop, "font")) apply(*line, base, p.second->prop, p.second->val);
        resolve_keyword_font_size(*line);
        for (auto& p : L)
            if (!istarts(p.second->prop, "font") && first_line_property(p.second->prop)) apply(*line, base, p.second->prop, p.second->val);
    } else if (!container && d != Display::Inline && d != Display::Contents)
        line.reset();  // (an atomic box, a flex or grid container: the line does not go into it)
    e->firstLine = std::move(line);
    if (!e->firstLine) return;
    for (Node* g : {e->before.get(), e->after.get(), e->marker.get(), e->firstLetter.get()})
        if (g && g->style) g->firstLine = style_on_line(*g->style, *e->firstLine);
}

// A list item's ::marker (CSS Lists 3, 3): the counter in its list style, or what its content says; the properties
// that apply to markers (3.2) from the rules for it. An inside marker is an inline box at the very start of the list
// item; an outside one is drawn by layout beside the first line.
void StyleEngine::makeMarker(Node* e, Cascade& L) {
    std::stable_sort(L.begin(), L.end(), [](auto& a, auto& b) { return a.first < b.first; });
    const Style& li = *e->style;
    auto ms = std::make_unique<Style>();
    inherit(*ms, li);
    ms->display = Display::Inline;
    ms->whiteSpace = 1;  // the UA's white-space: pre, which keeps the space after the counter
    ms->textTransform = 0;
    auto applies = [](const std::string& p) {
        return istarts(p, "font") || p == "color" || p == "white-space" || p == "content" || p == "direction" || p == "unicode-bidi" ||
               p == "text-combine-upright" || istarts(p, "animation") || istarts(p, "transition") || (p.size() > 2 && p[0] == '-' && p[1] == '-');
    };
    for (auto& p : L)
        if (istarts(p.second->prop, "font")) apply(*ms, li, p.second->prop, p.second->val);
    resolve_keyword_font_size(*ms);
    for (auto& p : L)
        if (applies(p.second->prop) && !istarts(p.second->prop, "font")) apply(*ms, li, p.second->prop, p.second->val);
    bool inside = *style_keyword(li, "list-style-position") == "inside";
    std::string text;
    if (!markerText(e, li, *ms, inside, text)) return;
    auto box = std::make_unique<Node>();
    box->type = Node::T::Element;
    box->name = "::marker";
    box->parent = e;
    box->style = std::move(ms);
    auto tx = std::make_unique<Node>();
    tx->type = Node::T::Text;
    tx->text = std::move(text);
    box->append(std::move(tx));
    (inside ? e->marker : e->outsideMarker) = std::move(box);
}

namespace {
// A CSS string token's value: the quotes taken off and the escapes resolved (CSS Syntax 3, 4.3.5 and 4.3.7)
std::string css_string_value(std::string_view s, size_t& i) {
    char q = s[i++];
    std::string out;
    while (i < s.size() && s[i] != q) {
        char ch = s[i++];
        if (ch != '\\') { out += ch; continue; }
        if (i >= s.size()) break;
        if (s[i] == '\n') { ++i; continue; }
        consume_escape(s, i, out);
    }
    if (i < s.size()) ++i;
    return out;
}
// The text `content` generates for an element's ::before or ::after (CSS Generated Content 3, 1.1), or false when it
// generates no box: none, normal, or a value this engine cannot read. `counter` gives the values of a counter in
// scope, outermost first.
bool generated_text(const Node* e, std::string_view v, const std::function<std::vector<int>(const std::string&)>& counter,
                    std::string& out) {
    std::string_view t = trim(v);
    std::string lv = lower(t);
    if (lv.empty() || lv == "none" || lv == "normal") return false;
    size_t i = 0;
    while (i < t.size()) {
        if (isws(t[i])) { ++i; continue; }
        if (t[i] == '"' || t[i] == '\'') { out += css_string_value(t, i); continue; }
        if (t[i] == '/') break;  // alternative text for speech follows
        size_t st = i;
        while (i < t.size() && (isalnum((unsigned char)t[i]) || t[i] == '-' || t[i] == '_')) ++i;
        std::string word = lower(t.substr(st, i - st));
        if (i < t.size() && t[i] == '(') {
            size_t close = t.find(')', i);
            if (close == std::string_view::npos) return false;
            std::string arg(trim(t.substr(i + 1, close - i - 1)));
            i = close + 1;
            if (word == "attr") {
                if (auto a = e->attr(lower(arg))) out += *a;
            } else if (word == "counter" || word == "counters") {  // CSS Lists 3, 4.8
                auto args = split_top(arg, ',');
                size_t want = word == "counter" ? 1 : 2;
                if (args.size() < want || args.size() > want + 1) return false;
                std::string sep;
                if (word == "counters") {
                    std::string_view a = trim(args[1]);
                    size_t k = 0;
                    if (a.empty() || (a[0] != '"' && a[0] != '\'')) return false;
                    sep = css_string_value(a, k);
                }
                int style = 3;
                if (args.size() > want) style = list_kw(lower(trim(args[want])));
                if (style < 0) style = 3;  // a style defined by @counter-style, which is not kept: decimal
                std::vector<int> values = counter(std::string(trim(args[0])));
                if (values.empty()) values.push_back(0);  // none in scope: a new one at 0
                if (word == "counter") values.erase(values.begin(), values.end() - 1);
                for (size_t k = 0; k < values.size(); ++k) out += (k ? sep : "") + counter_text(values[k], (uint8_t)style);
            } else if (word != "url" && word != "image-set" && word != "linear-gradient")
                return false;
            continue;
        }
        if (word == "open-quote") out += "\xE2\x80\x9C";
        else if (word == "close-quote") out += "\xE2\x80\x9D";
        else if (word == "no-open-quote" || word == "no-close-quote") {
        } else
            return false;
        if (i == st) ++i;
    }
    return true;
}
}  // namespace

void StyleEngine::letterInto(Node* origin, Node* holder, const Node* text, Cascade& L) {
    const std::string& s = text->text;
    size_t i = s.find_first_not_of(" \t\n\r\f"), j = i;
    auto cp = [&](size_t at) {  // the length of the UTF-8 sequence at `at`
        unsigned char c = (unsigned char)s[at];
        return c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    };
    while (j < s.size() && strchr("\"'([{<\xab-", s[j]) && s[j]) ++j;  // opening punctuation goes with the letter
    if (j >= s.size()) return;
    j = std::min(s.size(), j + cp(j));
    while (j < s.size() && strchr(".,;:!?)]}>\"'", s[j]) && s[j]) ++j;  // and what closes it
    holder->firstLetter.reset();
    holder->firstLetterRest.reset();
    computePseudo(origin, 6, L, holder == origin ? nullptr : holder);
    if (!holder->firstLetter) return;
    auto letter = std::make_unique<Node>();
    letter->type = Node::T::Text;
    letter->text = s.substr(i, j - i);
    letter->parent = holder->firstLetter.get();
    holder->firstLetter->kids.push_back(std::move(letter));
    if (j < s.size()) {
        holder->firstLetterRest = std::make_unique<Node>();
        holder->firstLetterRest->type = Node::T::Text;
        holder->firstLetterRest->text = s.substr(j);
        holder->firstLetterRest->parent = holder;
    }
    holder->firstLetterOf = text;
    holder->firstLetterOrigin = holder == origin ? nullptr : origin;
}

std::unique_ptr<Style> StyleEngine::pseudoStyleOf(uint8_t kind, Cascade& L, const Style& parent) {
    std::stable_sort(L.begin(), L.end(), [](auto& a, auto& b) { return a.first < b.first; });
    auto s = pseudo_style_without_rules(parent, kind);
    std::unordered_map<std::string, std::string> set;
    for (auto& p : L)
        if (p.second->prop.size() > 2 && p.second->prop[0] == '-' && p.second->prop[1] == '-') set[p.second->prop] = p.second->val;
    if (!set.empty()) s->vars = VarMap::over(s->vars, std::move(set));
    s->ownLine = own_line_props(L);
    for (auto& p : L)
        if (istarts(p.second->prop, "font")) apply(*s, parent, p.second->prop, p.second->val);
    resolve_keyword_font_size(*s);
    for (auto& p : L) {
        const std::string& pr = p.second->prop;
        if (!istarts(pr, "font") && !(pr.size() > 1 && pr[0] == '-' && pr[1] == '-')) apply(*s, parent, pr, p.second->val);
    }
    computeBorders(*s);
    // the animations of ::before and ::after do not run yet, so they show their own opacity
    if (s->opacity0) s->hidden = true;
    s->alpha = parent.alpha * s->opacity;
    return s;
}

void StyleEngine::computePseudo(Node* e, uint8_t kind, Cascade& L, Node* in) {
    const Style& parent = in ? *in->style : *e->style;
    auto s = pseudoStyleOf(kind, L, parent);
    if (s->position == 2 || s->position == 3) {
        if (s->display == Display::Inline || s->display == Display::InlineBlock) s->display = Display::Block;
        else if (s->display == Display::InlineFlex) s->display = Display::Flex;
        else if (s->display == Display::InlineGrid) s->display = Display::Grid;
    }
    if (kind == 3 || kind == 4 || kind == 6 || kind == 10) {  // ::backdrop, ::placeholder, ::first-letter, ::file-selector-button: content does not apply
        if (s->display == Display::None) return;
        if (kind == 6) s->display = s->floatSide ? Display::Block : Display::Inline;  // inline, or a float's block
        auto box = std::make_unique<Node>();
        box->type = Node::T::Element;
        box->name = kind == 3 ? "::backdrop" : kind == 4 ? "::placeholder" : kind == 10 ? "::file-selector-button" : "::first-letter";
        Node* holder = in ? in : e;
        box->parent = holder;
        box->style = std::move(s);
        (kind == 3 ? holder->backdrop : kind == 4 ? holder->placeholder : kind == 10 ? holder->fileButton : holder->firstLetter) = std::move(box);
        return;
    }
    std::string content = lower(trim(s->content));
    if (s->display == Display::None || content.empty() || content == "none" || content == "normal") {  // (no box: kept for getComputedStyle)
        if (e->pseudoProbes.size() <= kind) e->pseudoProbes.resize(kind + 1);
        auto probe = std::make_unique<Node>();
        probe->type = Node::T::Element;
        probe->parent = e;
        probe->style = std::move(s);
        e->pseudoProbes[kind] = std::move(probe);
        return;
    }
    std::string text;
    if (kind == 1) {
        applyCounters(*s, false, depth_ + 1);
        if (!generatedText(e, *s, text)) return;
    }
    auto box = std::make_unique<Node>();
    box->type = Node::T::Element;
    box->name = kind == 1 ? "::before" : "::after";
    box->parent = e;
    box->style = std::move(s);
    if (!text.empty()) {
        auto t = std::make_unique<Node>();
        t->type = Node::T::Text;
        t->text = std::move(text);
        box->append(std::move(t));
    }
    (kind == 1 ? e->before : e->after) = std::move(box);
}

bool StyleEngine::generatedText(Node* e, const Style& s, std::string& out) {
    auto values = [&](const std::string& name) {
        std::vector<int> r;
        for (auto& c : counters_)
            if (c.name == name) r.push_back(c.value);
        return r;
    };
    return generated_text(e, s.content, values, out);
}

namespace {
float time_ms(const std::string& t) {  // <time>: s or ms
    float n;
    std::string_view u;
    if (!parse_num(lower(t), n, u)) return 0;
    return u == "ms" ? n : u == "s" ? n * 1000 : 0;
}
bool same_transform(const std::shared_ptr<const TransformList>& a, const std::shared_ptr<const TransformList>& b) {
    if (a == b) return true;
    Matrix4 ma, mb;
    if (a) ma = transform_matrix(*a, 100, 100);
    if (b) mb = transform_matrix(*b, 100, 100);
    for (int i = 0; i < 16; ++i)
        if (std::fabs(ma.m[i] - mb.m[i]) > 1e-6) return false;
    return true;
}
}  // namespace

// Animations and transitions (CSS Animations 1, CSS Transitions 1): each animation gets its @keyframes and keeps
// the time it started while its name stays; a change of opacity or transform that a transition covers starts one
// from where the old value is now
// ---- transitions of the other properties (CSS Transitions 1, 3): their computed values as text, which interpolate
// where two values differ only in their numbers (lengths of one unit, colours, numbers); a value of another shape, or
// none here ("auto", a math function), does not transition
namespace {
std::string transition_number(double v) {
    char b[48];
    snprintf(b, sizeof b, "%.3f", v);
    std::string s = b;
    s.erase(s.find_last_not_of('0') + 1);
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}
std::string length_text(const Len& l) {
    if (l.expr) return {};
    if (l.u == Len::Px) return transition_number(l.v) + "px";
    if (l.u == Len::Pct && l.off == 0) return transition_number(l.v) + "%";
    return {};
}
std::string rgba_text(const Color& c) {  // (always rgba, so that opaque and translucent colours interpolate)
    if (c.a < 0) return {};
    auto ch = [](float v) { return transition_number(std::round(std::clamp(v, 0.f, 1.f) * 255)); };
    return "rgba(" + ch(c.r) + ", " + ch(c.g) + ", " + ch(c.b) + ", " + transition_number(std::clamp(c.a, 0.f, 1.f)) + ")";
}
// A corner's two radii, both always, so that a round corner and an elliptical one interpolate
std::string corner_text(const Style& s, int i) {
    if (!s.radii) return "0px 0px";
    std::string x = length_text(s.radii->x[i]), y = length_text(s.radii->y[i]);
    return x.empty() || y.empty() ? std::string() : x + " " + y;
}
// translate's value, all three lengths always, so that none and a translation interpolate: each a length, a
// percentage or calc() of the two
std::string translate_text(const Style& s) {
    if (!s.translate) return "0px 0px 0px";
    auto length = [](const Len& l) {
        if (l.expr) return std::string();
        if (l.u == Len::Px) return transition_number(l.v) + "px";
        if (l.off == 0) return transition_number(l.v) + "%";
        return "calc(" + transition_number(l.v) + "% " + (l.off < 0 ? "- " : "+ ") + transition_number(std::fabs(l.off)) + "px)";
    };
    std::string x = length(s.translate->tx), y = length(s.translate->ty);
    return x.empty() || y.empty() ? std::string() : x + " " + y + " " + transition_number(s.translate->tz) + "px";
}
// Two translate values a fraction p of the way: the percentages and the lengths of each one on their own, so that a
// percentage and a length meet in calc() (CSS Values 4, 3.1)
std::string mix_translate(const std::string& a, const std::string& b, double p) {
    struct Part {
        double pct = 0, px = 0;
    };
    auto parse = [](const std::string& v, Part out[3]) {
        std::vector<std::string> words;
        int depth = 0;
        for (char ch : v) {
            if (ch == ' ' && depth == 0) {
                words.emplace_back();
                continue;
            }
            if (words.empty()) words.emplace_back();
            depth += ch == '(' ? 1 : ch == ')' ? -1 : 0;
            words.back() += ch;
        }
        if (words.size() != 3) return false;
        for (int i = 0; i < 3; ++i) {
            const std::string& w = words[i];
            char sign = '+';
            if (w.starts_with("calc(")) {
                if (sscanf(w.c_str(), "calc(%lf%% %c %lfpx)", &out[i].pct, &sign, &out[i].px) != 3) return false;
                if (sign == '-') out[i].px = -out[i].px;
            } else if (!w.empty() && w.back() == '%') {
                out[i].pct = atof(w.c_str());
            } else {
                out[i].px = atof(w.c_str());
            }
        }
        return true;
    };
    Part pa[3], pb[3];
    if (!parse(a, pa) || !parse(b, pb)) return p < 0.5 ? a : b;
    std::string out;
    for (int i = 0; i < 3; ++i) {
        double pct = pa[i].pct + (pb[i].pct - pa[i].pct) * p, px = pa[i].px + (pb[i].px - pa[i].px) * p;
        bool hasPct = pa[i].pct != 0 || pb[i].pct != 0, hasPx = pa[i].px != 0 || pb[i].px != 0 || !hasPct;
        if (i) out += " ";
        if (hasPct && hasPx) out += "calc(" + transition_number(pct) + "% " + (px < 0 ? "- " : "+ ") + transition_number(std::fabs(px)) + "px)";
        else if (hasPct) out += transition_number(pct) + "%";
        else out += transition_number(px) + "px";
    }
    return out;
}
// rotate's value as its axis and angle always ("x y z Adeg"), none a turn by no angle about z; six digits, as an axis
// between two others comes out with many
std::string rotate_text(const Style& s) {
    if (!s.rotate) return "0 0 1 0deg";
    const TransformFn& f = *s.rotate;
    return six_digits(f.x) + " " + six_digits(f.y) + " " + six_digits(f.z) + " " + six_digits(f.angle) + "deg";
}
std::string mix_rotate(const std::string& a, const std::string& b, double p) {
    TransformFn fa = TransformFn::identity(TransformFn::Rotate), fb = fa;
    if (sscanf(a.c_str(), "%f %f %f %f", &fa.x, &fa.y, &fa.z, &fa.angle) != 4 || sscanf(b.c_str(), "%f %f %f %f", &fb.x, &fb.y, &fb.z, &fb.angle) != 4)
        return p < 0.5 ? a : b;
    TransformFn r = mix_rotation(fa, fb, p);
    return six_digits(r.x) + " " + six_digits(r.y) + " " + six_digits(r.z) + " " + six_digits(r.angle) + "deg";
}
std::string scale_text(const Style& s) {
    if (!s.scale) return "1 1 1";
    return transition_number(s.scale->x) + " " + transition_number(s.scale->y) + " " + transition_number(s.scale->z);
}
struct TransitionProperty {
    const char* name;
    std::string (*value)(const Style&);
    // how two values interpolate, where it is not number by number between values of one shape
    std::string (*mix)(const std::string&, const std::string&, double) = nullptr;
};
const TransitionProperty kTransitionProperties[] = {
    {"color", [](const Style& s) { return rgba_text(s.color); }},
    {"background-color", [](const Style& s) { return rgba_text(s.bg); }},
    {"border-top-color", [](const Style& s) { return rgba_text(s.borderColor[0]); }},
    {"border-right-color", [](const Style& s) { return rgba_text(s.borderColor[1]); }},
    {"border-bottom-color", [](const Style& s) { return rgba_text(s.borderColor[2]); }},
    {"border-left-color", [](const Style& s) { return rgba_text(s.borderColor[3]); }},
    {"border-top-width", [](const Style& s) { return transition_number(s.border[0]) + "px"; }},
    {"border-right-width", [](const Style& s) { return transition_number(s.border[1]) + "px"; }},
    {"border-bottom-width", [](const Style& s) { return transition_number(s.border[2]) + "px"; }},
    {"border-left-width", [](const Style& s) { return transition_number(s.border[3]) + "px"; }},
    {"border-top-left-radius", [](const Style& s) { return corner_text(s, 0); }},
    {"border-top-right-radius", [](const Style& s) { return corner_text(s, 1); }},
    {"border-bottom-right-radius", [](const Style& s) { return corner_text(s, 2); }},
    {"border-bottom-left-radius", [](const Style& s) { return corner_text(s, 3); }},
    {"width", [](const Style& s) { return s.widthKw ? std::string() : length_text(s.width); }},
    {"height", [](const Style& s) { return s.heightKw ? std::string() : length_text(s.height); }},
    {"min-width", [](const Style& s) { return length_text(s.minWidth); }},
    {"min-height", [](const Style& s) { return length_text(s.minHeight); }},
    {"max-width", [](const Style& s) { return length_text(s.maxWidth); }},
    {"max-height", [](const Style& s) { return length_text(s.maxHeight); }},
    {"margin-top", [](const Style& s) { return length_text(s.margin[0]); }},
    {"margin-right", [](const Style& s) { return length_text(s.margin[1]); }},
    {"margin-bottom", [](const Style& s) { return length_text(s.margin[2]); }},
    {"margin-left", [](const Style& s) { return length_text(s.margin[3]); }},
    {"padding-top", [](const Style& s) { return length_text(s.padding[0]); }},
    {"padding-right", [](const Style& s) { return length_text(s.padding[1]); }},
    {"padding-bottom", [](const Style& s) { return length_text(s.padding[2]); }},
    {"padding-left", [](const Style& s) { return length_text(s.padding[3]); }},
    {"top", [](const Style& s) { return length_text(s.inset[0]); }},
    {"right", [](const Style& s) { return length_text(s.inset[1]); }},
    {"bottom", [](const Style& s) { return length_text(s.inset[2]); }},
    {"left", [](const Style& s) { return length_text(s.inset[3]); }},
    {"font-size", [](const Style& s) { return transition_number(s.fontSize) + "px"; }},
    {"letter-spacing", [](const Style& s) { return transition_number(s.letterSpacing) + "px"; }},
    {"word-spacing", [](const Style& s) { return transition_number(s.wordSpacing) + "px"; }},
    {"text-indent", [](const Style& s) { return length_text(s.textIndent); }},
    {"translate", translate_text, mix_translate},
    {"rotate", rotate_text, mix_rotate},
    {"scale", scale_text},
};
// A value as the text between its numbers and the numbers ("rgba(", ", ", ... and 255, 0, ...)
void value_shape(const std::string& v, std::vector<std::string>& text, std::vector<double>& numbers) {
    text.assign(1, {});
    for (size_t i = 0; i < v.size();) {
        bool sign = (v[i] == '-' || v[i] == '+') && i + 1 < v.size() && (isdigit_(v[i + 1]) || v[i + 1] == '.');
        if (isdigit_(v[i]) || sign || (v[i] == '.' && i + 1 < v.size() && isdigit_(v[i + 1]))) {
            size_t end = i + (sign ? 1 : 0);
            while (end < v.size() && (isdigit_(v[end]) || v[end] == '.')) ++end;
            numbers.push_back(atof(v.substr(i, end - i).c_str()));
            text.emplace_back();
            i = end;
        } else {
            text.back() += v[i++];
        }
    }
}
bool interpolable(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::vector<std::string> ta, tb;
    std::vector<double> na, nb;
    value_shape(a, ta, na);
    value_shape(b, tb, nb);
    return ta == tb;
}
std::string interpolate_text(const std::string& a, const std::string& b, double p) {
    std::vector<std::string> ta, tb;
    std::vector<double> na, nb;
    value_shape(a, ta, na);
    value_shape(b, tb, nb);
    if (ta != tb) return p < 0.5 ? a : b;
    std::string out = ta[0];
    for (size_t i = 0; i < na.size(); ++i) out += transition_number(na[i] + (nb[i] - na[i]) * p) + ta[i + 1];
    return out;
}
// The properties a keyframe's declaration sets: a shorthand's longhands here, else the property itself
std::vector<std::string> keyframe_longhands(const std::string& p) {
    static const char* sides[] = {"top", "right", "bottom", "left"};
    std::vector<std::string> out;
    if (p == "margin" || p == "padding")
        for (const char* s : sides) out.push_back(p + "-" + s);
    else if (p == "inset")
        for (const char* s : sides) out.push_back(s);
    else if (p == "border-color" || p == "border-width")
        for (const char* s : sides) out.push_back(std::string("border-") + s + p.substr(6));
    else if (p == "border")
        for (const char* s : sides) out.push_back(std::string("border-") + s + "-width"), out.push_back(std::string("border-") + s + "-color");
    else if (p == "border-top" || p == "border-right" || p == "border-bottom" || p == "border-left")
        out = {p + "-width", p + "-color"};
    else if (p == "background")
        out = {"background-color"};
    else if (p == "border-radius")
        for (const char* corner : {"top-left", "top-right", "bottom-right", "bottom-left"}) out.push_back(std::string("border-") + corner + "-radius");
    else
        out = {p};
    return out;
}
const TransitionProperty* transition_property(const std::string& name) {
    for (const TransitionProperty& P : kTransitionProperties)
        if (name == P.name) return &P;
    return nullptr;
}
// Two values of a property a fraction p of the way
std::string interpolate_value(const TransitionProperty* P, const std::string& a, const std::string& b, double p) {
    return P && P->mix ? P->mix(a, b, p) : interpolate_text(a, b, p);
}
// Where a transition of another property has got to at `now` (before its delay, its start value)
std::string transition_text(const NodeAnim::Transition& x, double now) {
    double p = x.duration > 0 ? (now - x.start - x.delay) / x.duration : 1;
    return interpolate_value(transition_property(x.property), x.fromText, x.toText, x.timing.apply(std::clamp(p, 0.0, 1.0)));
}
}  // namespace

void StyleEngine::resolveAnimations(Node* e, Style& s, const Style& parent) {
    double now = animation_now();
    std::shared_ptr<NodeAnim>& na = e->anim;
    if (s.animLists && s.animated) {
        const AnimLists& L = *s.animLists;
        auto at = [](const std::vector<std::string>& v, size_t i, const char* dflt) { return v.empty() ? std::string(dflt) : v[i % v.size()]; };
        auto list = std::make_shared<std::vector<AnimationDecl>>();
        for (size_t i = 0; i < L.names.size(); ++i) {
            AnimationDecl d;
            d.name = L.names[i];
            if (lower(d.name) == "none") continue;
            if (d.name.size() >= 2 && (d.name[0] == '"' || d.name[0] == '\'')) d.name = d.name.substr(1, d.name.size() - 2);
            d.duration = time_ms(at(L.durations, i, "0s"));
            d.delay = time_ms(at(L.delays, i, "0s"));
            std::string count = lower(at(L.iterations, i, "1"));
            d.iterations = count == "infinite" ? -1.f : std::max(0.f, (float)atof(count.c_str()));
            std::string dir = lower(at(L.directions, i, "normal"));
            d.direction = dir == "reverse" ? 1 : dir == "alternate" ? 2 : dir == "alternate-reverse" ? 3 : 0;
            std::string fill = lower(at(L.fills, i, "none"));
            d.fill = fill == "forwards" ? 1 : fill == "backwards" ? 2 : fill == "both" ? 3 : 0;
            d.paused = lower(at(L.states, i, "running")) == "paused";
            if (na && std::find(na->cancelled.begin(), na->cancelled.end(), d.name) != na->cancelled.end()) continue;  // (by script)
            parse_timing(at(L.timings, i, "ease"), d.timing);
            if (auto kf = keyframes_.find(d.name); kf != keyframes_.end()) d.frames = kf->second;
            if (d.frames) {
                s.animOpacity = s.animOpacity || d.frames->opacity;
                s.animTransform = s.animTransform || d.frames->transform;
            }
            list->push_back(std::move(d));
        }
        if (na)  // (a cancelled one stays so while its name is still listed; listed again later, it starts again)
            std::erase_if(na->cancelled, [&](const std::string& c) { return std::find(L.names.begin(), L.names.end(), c) == L.names.end(); });
        if (!list->empty()) {
            if (!na) na = std::make_shared<NodeAnim>();
            std::vector<std::pair<std::string, double>> starts;
            for (auto& d : *list) {
                double start = now;
                bool known = false;
                for (auto& [name, t] : na->starts)
                    if (name == d.name) start = t, known = true;
                if (!known) na->ids[d.name] = next_animation_id();
                // paused (by animation-play-state, unless script played or paused it): its current time held
                auto po = na->playOverride.find(d.name);
                bool hold = po != na->playOverride.end() ? po->second : d.paused;
                auto h = na->held.find(d.name);
                if (hold && h == na->held.end()) h = na->held.emplace(d.name, now - start).first;
                if (hold) start = now - h->second;
                else if (h != na->held.end()) na->held.erase(h);
                starts.push_back({d.name, start});
            }
            if (starts.size() != na->starts.size()) na->seen.clear();
            na->starts = std::move(starts);
            std::erase_if(na->ids, [&](const auto& kv) { return std::none_of(list->begin(), list->end(), [&](const AnimationDecl& d) { return d.name == kv.first; }); });
            s.animations = std::move(list);
        } else if (na) {
            na->starts.clear();
            na->seen.clear();
        }
    } else if (na) {
        na->starts.clear();
        na->seen.clear();
    }
    if (s.transitionLists && !na) na = std::make_shared<NodeAnim>();
    if (!na) return;
    // Transitions (CSS Transitions 1, 3): a change from the before-change style starts one, the style the element had
    // when last styled, if it was rendered then and is now (not newly inserted, nor display: none or inside such an
    // element, then or now); the after-change style's transition-* properties say which. One that is not rendered ends
    // those running on it (CSS Transitions 2, 3).
    bool rendered = s.display != Display::None && noneDepth_ == 0;
    const Style* before = e->wasRendered && rendered ? e->style.get() : nullptr;
    if (!rendered) na->transitions.clear();
    auto find = [&](const char* property, TransitionDecl& out) {
        bool found = false;
        if (!s.transitionLists) return false;
        const TransitionLists& T = *s.transitionLists;
        for (size_t i = 0; i < T.properties.size(); ++i) {
            std::string p = lower(T.properties[i]);
            if (p != "all" && p != property) {  // (a shorthand names its longhands)
                std::vector<std::string> longhands = keyframe_longhands(p);
                if (std::find(longhands.begin(), longhands.end(), property) == longhands.end()) continue;
            }
            auto at = [&](const std::vector<std::string>& v, const char* dflt) { return v.empty() ? std::string(dflt) : v[i % v.size()]; };
            out.property = p;
            out.duration = time_ms(at(T.durations, "0s"));
            out.delay = time_ms(at(T.delays, "0s"));
            parse_timing(at(T.timings, "ease"), out.timing);
            found = out.duration > 0 || out.delay > 0;  // the last that names the property counts
        }
        return found;
    };
    if (s.transitionLists && before) {
        AnimPaint current;  // where a running transition has got to
        current.state = *na;
        current.baseOpacity = before->opacity;
        current.baseTransform = before->transform;
        current.opacity = current.transform = true;
        float nowOpacity;
        std::shared_ptr<const TransformList> nowTransform;
        animate(current, now, nowOpacity, nowTransform);
        TransitionDecl t;
        if (std::fabs(s.opacity - before->opacity) > 1e-4f && find("opacity", t)) {
            std::erase_if(na->transitions, [](const NodeAnim::Transition& x) { return !x.transform; });
            NodeAnim::Transition tr;
            tr.fromOpacity = nowOpacity, tr.toOpacity = s.opacity, tr.start = now, tr.generation = now, tr.duration = t.duration, tr.delay = t.delay, tr.timing = t.timing;
            tr.id = next_animation_id();
            na->transitions.push_back(tr);
        }
        if (!same_transform(s.transform, before->transform) && find("transform", t)) {
            std::erase_if(na->transitions, [](const NodeAnim::Transition& x) { return x.transform; });
            NodeAnim::Transition tr;
            tr.transform = true, tr.from = nowTransform, tr.to = s.transform, tr.start = now, tr.generation = now, tr.duration = t.duration, tr.delay = t.delay, tr.timing = t.timing;
            tr.id = next_animation_id();
            na->transitions.push_back(tr);
        }
    }
    // the other properties: a change of the value before running transitions starts one, from where that property is
    // shown now; a property no longer named, or a change with no transition, ends a running one. (The value before is
    // the before-change style's when no transition was named at the last styling, so none of this property ran.)
    for (const TransitionProperty& P : kTransitionProperties) {
        auto running = std::find_if(na->transitions.begin(), na->transitions.end(), [&](const NodeAnim::Transition& x) { return x.property == P.name; });
        TransitionDecl t;
        bool listed = find(P.name, t);
        if (!listed && !s.transitionLists) {
            na->lastBase.erase(P.name);
            if (running != na->transitions.end()) na->transitions.erase(running);
            continue;
        }
        std::string value = P.value(s);
        auto last = na->lastBase.find(P.name);
        std::string from = !before ? std::string() : last != na->lastBase.end() ? last->second : P.value(*before);
        bool changed = before && from != value;
        na->lastBase[P.name] = value;
        if (!changed) {
            if (!listed && running != na->transitions.end()) na->transitions.erase(running);
            continue;
        }
        if (running != na->transitions.end()) {
            from = transition_text(*running, now);
            na->transitions.erase(running);
        }
        if (!listed || from == value || (P.mix ? from.empty() || value.empty() : !interpolable(from, value))) continue;
        NodeAnim::Transition tr;
        tr.property = P.name, tr.fromText = from, tr.toText = value, tr.start = now, tr.generation = now, tr.duration = t.duration, tr.delay = t.delay, tr.timing = t.timing;
        tr.id = next_animation_id();
        na->transitions.push_back(tr);
    }
    // finished transitions are done with; a value that changed with none running ends them too
    // (a finished one stays until its transitionend has been sent: the shell takes it away then)
    std::erase_if(na->transitions, [&](const NodeAnim::Transition& x) {
        if (now >= x.start + x.delay + x.duration || !x.property.empty()) return false;
        return x.transform ? !same_transform(x.to, s.transform) : std::fabs(x.toOpacity - s.opacity) > 1e-4f;
    });
    na->generic = false;
    // CSS animations of the other properties (CSS Animations 1, 3): each property sampled between the keyframes that
    // set it, as computed-value text (the element's own value standing in for a missing 0% or 100%), later animations
    // over earlier ones; a property a script animation sets is left to it (it comes later in the composite order)
    if (s.animations) {
        std::unordered_map<std::string, std::string> values;
        for (const AnimationDecl& d : *s.animations) {
            if (!d.frames || !d.frames->others) continue;
            double start = animation_start(*na, d.name, now), progress;
            if (!na->held.count(d.name) && (d.iterations < 0 || now - start - d.delay < d.duration * d.iterations)) na->generic = true;
            if (!animation_progress_at(d, start, now, progress)) continue;
            const auto& frames = d.frames->frames;
            std::vector<std::unordered_map<std::string, std::string>> set(frames.size());  // each keyframe's values
            std::vector<std::string> props;
            for (size_t k = 0; k < frames.size(); ++k) {
                if (frames[k].others.empty()) continue;
                Style keyed = s;
                for (auto& [p, v] : frames[k].others) apply(keyed, parent, p, v);
                for (auto& [p, v] : frames[k].others)
                    for (const std::string& lh : keyframe_longhands(p)) {
                        const TransitionProperty* P = transition_property(lh);
                        set[k][lh] = P ? P->value(keyed) : v;
                        if (std::find(props.begin(), props.end(), lh) == props.end()) props.push_back(lh);
                    }
            }
            for (const std::string& prop : props) {
                const TransitionProperty* P = transition_property(prop);
                struct Point {
                    float offset;
                    std::string value;
                    const Timing* timing;
                };
                std::vector<Point> pts;
                for (size_t k = 0; k < frames.size(); ++k)
                    if (auto it = set[k].find(prop); it != set[k].end()) pts.push_back({frames[k].offset, it->second, frames[k].hasTiming ? &frames[k].timing : &d.timing});
                std::string own = P ? P->value(s) : std::string();
                if (pts.front().offset > 0) pts.insert(pts.begin(), {0, own.empty() ? pts.front().value : own, &d.timing});
                if (pts.back().offset < 1) pts.push_back({1, own.empty() ? pts.back().value : own, &d.timing});
                std::string value = pts.back().value;
                if (progress <= pts.front().offset) value = pts.front().value;
                else
                    for (size_t i = 0; i + 1 < pts.size(); ++i)
                        if (progress <= pts[i + 1].offset) {
                            float span = pts[i + 1].offset - pts[i].offset;
                            double local = span > 0 ? (progress - pts[i].offset) / span : 1;
                            value = interpolate_value(P, pts[i].value, pts[i + 1].value, pts[i].timing->apply(std::clamp(local, 0.0, 1.0)));
                            break;
                        }
                values[prop] = value;
            }
        }
        for (auto& [prop, value] : values)
            if (std::none_of(e->animated.begin(), e->animated.end(), [&](const auto& a) { return a.first == prop; })) apply(s, parent, prop, value);
    }
    for (auto& x : na->transitions)  // (the others, as they are now: on top of the cascade, as the transition origin)
        if (!x.property.empty()) {
            apply(s, parent, x.property, transition_text(x, now));
            na->generic = true;
        }
    for (auto& x : na->transitions)
        if (x.property.empty()) (x.transform ? s.animTransform : s.animOpacity) = true;
}

// Selector access for the scripting layer (querySelector, matches, closest).
bool selector_parse(std::string_view text, Selector& out) { return parse_selector(text, out) && !out.parts.empty(); }
bool selector_matches(const Selector& s, const Node* e) {  // a pseudo-element is never an element the DOM can give
    return !s.parts.empty() && !s.parts.back().pseudoElement && match_at(s, (int)s.parts.size() - 1, e);
}

bool parse_font(std::string_view value, const Style& parent, Style& out) {
    out = parent;
    return value.find("var(") == std::string_view::npos && font_shorthand(out, parent, std::string(value));
}

bool css_supports(std::string_view condition) { return supports_condition(condition); }
bool property_rule(std::string_view prelude, std::string_view body, PropertyRuleDescriptors& out, PropertyRegistration* registration) {
    out = PropertyRuleDescriptors{};
    out.name = std::string(trim(prelude));
    int inherits = -1;
    for (const Decl& d : parse_decls(body)) {
        std::string v(trim(d.val));
        if (d.prop == "syntax" && v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) out.syntax = v.substr(1, v.size() - 2);
        else if (d.prop == "inherits") inherits = lower(v) == "true" ? 1 : lower(v) == "false" ? 0 : inherits;
        else if (d.prop == "initial-value") out.initial = v, out.hasInitial = true;
    }
    out.inherits = inherits == 1;
    PropertyRegistration r;
    if (out.syntax.empty() || inherits < 0 ||
        !make_registration(out.name, out.syntax, out.inherits, out.hasInitial ? &out.initial : nullptr, r))
        return false;
    if (registration) *registration = std::move(r);
    return true;
}
int register_property(Document& d, const std::string& name, const std::string& syntax, bool inherits, const std::string* initial) {
    PropertyRegistration r;
    if (!make_registration(name, syntax, inherits, initial, r)) return 1;
    for (const PropertyRegistration& had : d.scriptProperties)
        if (had.name == name) return 2;
    d.scriptProperties.push_back(std::move(r));
    return 0;
}
const std::string* custom_property(const Document& d, const Style& s, const std::string& name) {
    if (const std::string* v = s.vars ? s.vars->find(name) : nullptr) return v;
    auto r = d.properties.find(name);
    return r != d.properties.end() && !r->second.initial.empty() ? &r->second.initial : nullptr;
}
bool css_value_valid(std::string_view prop, std::string_view value) {
    std::string v = lower(trim(value));
    if (v.find("var(") != npos || in(v, {"inherit", "initial", "unset", "revert", "revert-layer"})) return true;
    return value_valid(lower(prop), v);
}

// ---- serializing a specified value (CSSOM 6.7.2 "serialize a CSS value"), for the declarations scripts read back:
// tokens (CSS Syntax 4) written the canonical way. Numbers shortest (six significant digits, no sign but a minus),
// units, function names and keywords in lower case (names a property takes as written keep their case), colours of
// the legacy sRGB forms as rgb() or rgba(), url() and strings in double quotes, one space between components and
// after a comma, a slash spaced; a 0 length in a length property 0px; the box-side shorthands in their shortest form
// and flex in its three parts. A custom property, or a value with var() or env(), is kept as written.
namespace {
struct ValueToken {
    enum Kind { Space, Ident, Function, Close, Hash, String, Url, Number, Percentage, Dimension, Comma, Delim } kind;
    std::string text, unit;  // (Function: its name; Dimension: its unit)
    double number = 0;
    size_t start = 0, end = 0;  // (in the source)
};
bool identStart(std::string_view v, size_t i) {
    auto letter = [](unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; };
    if (i >= v.size()) return false;
    unsigned char c = (unsigned char)v[i];
    if (letter(c) || c == '\\') return true;
    return c == '-' && i + 1 < v.size() && (letter((unsigned char)v[i + 1]) || v[i + 1] == '-' || v[i + 1] == '\\');
}
size_t identEnd(std::string_view v, size_t i) {
    while (i < v.size()) {
        unsigned char c = (unsigned char)v[i];
        if (c == '\\' && i + 1 < v.size()) i += 2;
        else if (std::isalnum(c) || c == '_' || c == '-' || c >= 0x80) ++i;
        else break;
    }
    return i;
}
bool numberStart(std::string_view v, size_t i) {
    auto digit = [&](size_t k) { return k < v.size() && std::isdigit((unsigned char)v[k]); };
    if (v[i] == '+' || v[i] == '-') ++i;
    return digit(i) || (i < v.size() && v[i] == '.' && digit(i + 1));
}
std::vector<ValueToken> valueTokens(std::string_view v) {
    std::vector<ValueToken> out;
    size_t i = 0;
    while (i < v.size()) {
        ValueToken t{ValueToken::Delim};
        t.start = i;
        char c = v[i];
        if (std::isspace((unsigned char)c)) {
            while (i < v.size() && std::isspace((unsigned char)v[i])) ++i;
            t.kind = ValueToken::Space;
        } else if (c == '"' || c == '\'') {
            t.kind = ValueToken::String;
            for (++i; i < v.size() && v[i] != c; ++i) {
                if (v[i] == '\\' && i + 1 < v.size()) {
                    if (v[++i] != '\n') t.text += v[i];
                } else
                    t.text += v[i];
            }
            ++i;
        } else if (numberStart(v, i)) {
            size_t s = i;
            if (v[i] == '+' || v[i] == '-') ++i;
            while (i < v.size() && std::isdigit((unsigned char)v[i])) ++i;
            if (i + 1 < v.size() && v[i] == '.' && std::isdigit((unsigned char)v[i + 1]))
                for (++i; i < v.size() && std::isdigit((unsigned char)v[i]);) ++i;
            if (i < v.size() && (v[i] == 'e' || v[i] == 'E')) {
                size_t k = i + 1;
                if (k < v.size() && (v[k] == '+' || v[k] == '-')) ++k;
                if (k < v.size() && std::isdigit((unsigned char)v[k]))
                    for (i = k; i < v.size() && std::isdigit((unsigned char)v[i]);) ++i;
            }
            t.number = std::strtod(std::string(v.substr(s, i - s)).c_str(), nullptr);
            t.kind = ValueToken::Number;
            if (i < v.size() && v[i] == '%') {
                t.kind = ValueToken::Percentage;
                ++i;
            } else if (identStart(v, i)) {
                size_t e = identEnd(v, i);
                t.kind = ValueToken::Dimension;
                t.unit = lower(v.substr(i, e - i));
                i = e;
            }
        } else if (identStart(v, i)) {
            size_t e = identEnd(v, i);
            t.text = std::string(v.substr(i, e - i));
            i = e;
            t.kind = ValueToken::Ident;
            if (i < v.size() && v[i] == '(') {
                ++i;
                t.kind = ValueToken::Function;
                if (lower(t.text) == "url") {  // (an unquoted url is a token of its own)
                    size_t k = i;
                    while (k < v.size() && std::isspace((unsigned char)v[k])) ++k;
                    if (k >= v.size() || (v[k] != '"' && v[k] != '\'')) {
                        size_t close = v.find(')', k);
                        if (close == npos) close = v.size();
                        t.kind = ValueToken::Url;
                        t.text = std::string(trim(v.substr(k, close - k)));
                        i = close < v.size() ? close + 1 : close;
                    }
                }
            }
        } else if (c == '#' && i + 1 < v.size() && identEnd(v, i + 1) > i + 1) {
            size_t e = identEnd(v, i + 1);
            t.kind = ValueToken::Hash;
            t.text = std::string(v.substr(i + 1, e - i - 1));
            i = e;
        } else {
            t.kind = c == ',' ? ValueToken::Comma : c == ')' ? ValueToken::Close : ValueToken::Delim;
            t.text = std::string(1, c);
            ++i;
        }
        t.end = i;
        out.push_back(std::move(t));
    }
    return out;
}
std::string numberShort(double v) {  // (six significant digits, as other engines write them)
    char buf[48];
    snprintf(buf, sizeof buf, "%.6g", v);
    std::string s = buf;
    return s == "-0" ? "0" : s;
}
std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') out += "\\a ";
        else out += c;
    }
    return out + "\"";
}
// Properties whose names of things (font families, animation and counter names, grid lines...) keep their case
bool namesKeepCase(std::string_view p) {
    static const char* names[] = {"font-family", "font", "animation", "animation-name", "counter-reset", "counter-increment", "counter-set",
                                  "grid-area", "grid-row", "grid-column", "grid-row-start", "grid-row-end", "grid-column-start",
                                  "grid-column-end", "grid-template", "grid-template-columns", "grid-template-rows", "grid", "list-style",
                                  "list-style-type", "view-transition-name", "container", "container-name", "content", "quotes",
                                  "font-palette", "scroll-timeline", "scroll-timeline-name", "view-timeline", "view-timeline-name",
                                  "animation-timeline", "timeline-scope", "font-feature-settings", "font-variation-settings",
                                  "view-transition-class", "view-transition-group", "transition-property", "-webkit-transition-property"};
    for (const char* n : names)
        if (p == n) return true;
    return false;
}
bool lengthProperty(std::string_view p) {
    static const char* names[] = {"margin", "padding", "inset", "top", "right", "bottom", "left", "width", "height", "min-width",
                                  "min-height", "max-width", "max-height", "border-width", "gap", "row-gap", "column-gap", "flex-basis",
                                  "outline-width", "outline-offset", "border-top-width", "border-right-width", "border-bottom-width", "border-left-width", "border-spacing", "text-indent", "inline-size", "block-size",
                                  "border-radius", "scroll-margin", "scroll-padding", "column-width", "column-rule-width", "translate",
                                  "perspective", "transform-origin"};
    for (const char* n : names) {
        size_t l = strlen(n);
        if (p == n || (p.size() > l && p.substr(0, l) == n && p[l] == '-')) return true;
    }
    return false;
}
// The transform functions by their names as CSS Transforms writes them (the rest are in lower case anyway)
std::string transformFunctionName(const std::string& lowerName) {
    static const char* names[] = {"matrix3d", "translateX", "translateY", "translateZ", "translate3d", "scaleX", "scaleY", "scaleZ",
                                  "scale3d", "rotateX", "rotateY", "rotateZ", "rotate3d", "skewX", "skewY"};
    for (const char* n : names)
        if (lower(n) == lowerName) return n;
    return lowerName;
}
std::string tokensText(std::string_view prop, std::string_view source, const std::vector<ValueToken>& toks) {
    bool keepCase = namesKeepCase(prop), lengths = lengthProperty(prop);
    bool transform = prop == "transform" || prop == "-webkit-transform";
    struct Open {
        std::string name;
        int arg = 0;
    };
    std::vector<Open> open;  // (transform: the functions we are in, and which of its arguments)
    std::string out;
    bool space = false;
    int depth = 0;
    auto put = [&](const std::string& s, bool spaced) {
        if (space && spaced && !out.empty() && out.back() != '(' && out.back() != ' ') out += ' ';
        space = false;
        out += s;
    };
    for (size_t i = 0; i < toks.size(); ++i) {
        const ValueToken& t = toks[i];
        switch (t.kind) {
        case ValueToken::Space: space = true; break;
        case ValueToken::Comma:
            while (!out.empty() && out.back() == ' ') out.pop_back();
            out += ',';
            space = true;
            if (!open.empty()) ++open.back().arg;
            break;
        case ValueToken::Close:
            while (!out.empty() && out.back() == ' ') out.pop_back();
            out += ')';
            space = false;
            if (depth > 0) --depth;
            if (!open.empty()) open.pop_back();
            break;
        case ValueToken::Delim:
            if (t.text == "/") {
                if (!out.empty() && out.back() != ' ' && out.back() != '(') out += ' ';
                out += '/';
                space = true;
            } else
                put(t.text, true);
            break;
        case ValueToken::Hash: {
            Color c;
            put(parse_color("#" + t.text, c) ? color_text(c) : "#" + t.text, true);
            break;
        }
        case ValueToken::String: put(quoted(t.text), true); break;
        case ValueToken::Url: put("url(" + quoted(t.text) + ")", true); break;
        case ValueToken::Number: {
            std::string unit;  // (a 0 where a transform function takes a length or an angle has the unit)
            if (transform && t.number == 0 && !open.empty()) {
                const Open& f = open.back();
                if (f.name.rfind("translate", 0) == 0 || f.name == "perspective") unit = "px";
                else if ((f.name.rfind("rotate", 0) == 0 && (f.name != "rotate3d" || f.arg == 3)) || f.name.rfind("skew", 0) == 0) unit = "deg";
            }
            put(!unit.empty() ? "0" + unit : lengths && depth == 0 && t.number == 0 ? "0px" : numberShort(t.number), true);
            break;
        }
        case ValueToken::Percentage: put(numberShort(t.number) + "%", true); break;
        case ValueToken::Dimension: put(numberShort(t.number) + t.unit, true); break;
        case ValueToken::Ident: {
            std::string l = lower(t.text);
            bool wide = in(l, {"inherit", "initial", "unset", "revert", "revert-layer"});
            put(t.text.rfind("--", 0) == 0 || (keepCase && !wide) ? t.text : l, true);
            break;
        }
        case ValueToken::Function: {
            std::string name = lower(t.text);
            if (in(name, {"rgb", "rgba", "hsl", "hsla", "hwb"})) {  // (a colour of these forms: as rgb() or rgba())
                size_t k = i + 1;
                for (int open = 1; k < toks.size() && open; ++k)
                    if (toks[k].kind == ValueToken::Function) ++open;
                    else if (toks[k].kind == ValueToken::Close) --open;
                Color c;
                if (parse_color(source.substr(t.start, toks[k - 1].end - t.start), c)) {
                    put(color_text(c), true);
                    i = k - 1;
                    break;
                }
            }
            if (transform) open.push_back({name});
            put((transform ? transformFunctionName(name) : name) + "(", true);
            ++depth;
            break;
        }
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
// The parts of a value, split at spaces outside functions (each serialized)
std::vector<std::string> topLevelParts(const std::string& text) {
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    char quote = 0;
    for (char c : text) {
        if (quote) {
            cur += c;
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ' ' && depth == 0) {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else
            cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}
// calc() with no functions inside, simplified (CSS Values 4, 10.10): products and quotients by numbers worked out,
// terms of a unit summed, then numbers, percentages and dimensions by unit name. Left as it is when it is more.
std::string simplifiedCalc(const std::string& inner) {
    auto parts = topLevelParts(inner);
    if (parts.empty() || parts.size() % 2 == 0 || inner.find('(') != npos) return {};
    auto operand = [](const std::string& s, double& v, std::string& unit) {
        char* end = nullptr;
        v = std::strtod(s.c_str(), &end);
        if (end == s.c_str()) return false;
        unit = end;
        return unit.empty() || unit == "%" || std::all_of(unit.begin(), unit.end(), [](char c) { return std::isalpha((unsigned char)c); });
    };
    std::vector<std::pair<std::string, double>> sums;  // (unit, value), in the order met
    double v, w;
    std::string u, u2;
    if (!operand(parts[0], v, u)) return {};
    double sign = 1;
    auto add = [&]() {
        for (auto& s : sums)
            if (s.first == u) {
                s.second += sign * v;
                return;
            }
        sums.push_back({u, sign * v});
    };
    for (size_t i = 1; i < parts.size(); i += 2) {
        const std::string& op = parts[i];
        if (!operand(parts[i + 1], w, u2)) return {};
        if (op == "*" || op == "/") {
            if (op == "*" && u.empty()) {
                v *= w;
                u = u2;
            } else if (u2.empty() && (op == "*" || w != 0))
                v = op == "*" ? v * w : v / w;
            else
                return {};
        } else if (op == "+" || op == "-") {
            add();
            sign = op == "+" ? 1 : -1;
            v = w;
            u = u2;
        } else
            return {};
    }
    add();
    std::stable_sort(sums.begin(), sums.end(), [](const auto& a, const auto& b) {
        auto rank = [](const std::string& x) { return x.empty() ? 0 : x == "%" ? 1 : 2; };
        return rank(a.first) != rank(b.first) ? rank(a.first) < rank(b.first) : a.first < b.first;
    });
    std::string out;
    for (auto& s : sums) {
        if (out.empty()) out = numberShort(s.second) + s.first;
        else out += (s.second < 0 ? " - " : " + ") + numberShort(std::fabs(s.second)) + s.first;
    }
    return "calc(" + out + ")";
}
std::string withSimpleCalcs(std::string text) {
    for (size_t at = text.find("calc("); at != npos; at = text.find("calc(", at + 1)) {
        size_t close = text.find(')', at);
        if (close == npos) break;
        std::string simple = simplifiedCalc(text.substr(at + 5, close - at - 5));
        if (!simple.empty()) text.replace(at, close + 1 - at, simple);
    }
    return text;
}
std::vector<std::string> commaItems(const std::string& text) {  // (at commas outside functions)
    std::vector<std::string> items;
    std::string cur;
    int depth = 0;
    for (char c : text) {
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && depth == 0) {
            items.push_back(std::string(trim(cur)));
            cur.clear();
        } else
            cur += c;
    }
    items.push_back(std::string(trim(cur)));
    return items;
}
std::string joinItems(const std::vector<std::string>& items, const char* sep) {
    std::string out;
    for (auto& s : items) out += (out.empty() ? "" : sep) + s;
    return out;
}
bool lengthPart(const std::string& s) { return !s.empty() && (std::isdigit((unsigned char)s[0]) || s[0] == '-' || s[0] == '.' || s.rfind("calc(", 0) == 0); }
}  // namespace

// ---- a declaration block as CSSOM keeps it (6.7): the shorthands it knows set their longhands, which a shorthand is
// read back from when they all are there (6.7.2, serialize a CSS declaration block: the shorthand with the most
// longhands first), in order of declaration
namespace {
struct Shorthand {
    const char* name;
    std::vector<std::string> longhands;
    enum Kind { Box, BorderSide, Border, Image, Radius, Flex, Pair, Transition, Background, Keyed, Font, Animation, BorderAxis,
                GridLine, GridArea, GridTemplate, Grid, Container, Mask } kind;
};
std::vector<std::string> sidesOf(const std::string& prefix, const std::string& suffix) {
    std::vector<std::string> out;
    for (const char* s : {"top", "right", "bottom", "left"}) out.push_back(prefix + s + suffix);
    return out;
}
const std::vector<Shorthand>& shorthands() {  // (the most longhands first: the order a block is read back in)
    static const std::vector<Shorthand> list = [] {
        std::vector<Shorthand> l;
        std::vector<std::string> border;
        for (const char* part : {"-width", "-style", "-color"})
            for (auto& s : sidesOf("border-", part)) border.push_back(s);
        for (const char* part : {"source", "slice", "width", "outset", "repeat"}) border.push_back(std::string("border-image-") + part);
        l.push_back({"border", border, Shorthand::Border});
        l.push_back({"border-image", {border.end() - 5, border.end()}, Shorthand::Image});
        l.push_back({"margin", sidesOf("margin-", ""), Shorthand::Box});
        l.push_back({"padding", sidesOf("padding-", ""), Shorthand::Box});
        l.push_back({"inset", sidesOf("", ""), Shorthand::Box});
        l.push_back({"scroll-margin", sidesOf("scroll-margin-", ""), Shorthand::Box});
        l.push_back({"scroll-padding", sidesOf("scroll-padding-", ""), Shorthand::Box});
        l.push_back({"border-width", sidesOf("border-", "-width"), Shorthand::Box});
        l.push_back({"border-style", sidesOf("border-", "-style"), Shorthand::Box});
        l.push_back({"border-color", sidesOf("border-", "-color"), Shorthand::Box});
        l.push_back({"border-radius", {"border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius"}, Shorthand::Radius});
        for (const char* axis : {"block", "inline"}) {  // (border-block, border-inline: CSS Logical 1, 4.4)
            std::string n = std::string("border-") + axis;
            l.push_back({axis[0] == 'b' ? "border-block" : "border-inline", {n + "-start-width", n + "-end-width", n + "-start-style", n + "-end-style", n + "-start-color", n + "-end-color"},
                         Shorthand::BorderAxis});
        }
        for (const char* side : {"top", "right", "bottom", "left", "block-start", "block-end", "inline-start", "inline-end"}) {
            std::string n = std::string("border-") + side;
            l.push_back({nullptr, {n + "-width", n + "-style", n + "-color"}, Shorthand::BorderSide});
        }
        l.push_back({nullptr, {"column-rule-width", "column-rule-style", "column-rule-color"}, Shorthand::BorderSide});
        // grid (CSS Grid 1, 7.8), grid-template (7.4) and the placement ones (8.4)
        l.push_back({"grid", {"grid-template-rows", "grid-template-columns", "grid-template-areas", "grid-auto-flow", "grid-auto-rows", "grid-auto-columns"}, Shorthand::Grid});
        l.push_back({"grid-template", {"grid-template-rows", "grid-template-columns", "grid-template-areas"}, Shorthand::GridTemplate});
        l.push_back({"grid-area", {"grid-row-start", "grid-column-start", "grid-row-end", "grid-column-end"}, Shorthand::GridArea});
        l.push_back({"grid-row", {"grid-row-start", "grid-row-end"}, Shorthand::GridLine});
        l.push_back({"grid-column", {"grid-column-start", "grid-column-end"}, Shorthand::GridLine});
        l.push_back({"container", {"container-name", "container-type"}, Shorthand::Container});
        l.push_back({"overscroll-behavior", {"overscroll-behavior-x", "overscroll-behavior-y"}, Shorthand::Pair});
        l.push_back({"text-emphasis", {"text-emphasis-style", "text-emphasis-color"}, Shorthand::Keyed});
        l.push_back({"font", {"font-style", "font-variant-caps", "font-variant-ligatures", "font-variant-numeric", "font-variant-east-asian",
                              "font-variant-alternates", "font-size-adjust", "font-language-override", "font-kerning", "font-optical-sizing",
                              "font-feature-settings", "font-variation-settings", "font-variant-position", "font-variant-emoji", "font-weight",
                              "font-stretch", "font-size", "line-height", "font-family"}, Shorthand::Font});
        l.push_back({"animation", {"animation-duration", "animation-timing-function", "animation-delay", "animation-iteration-count", "animation-direction",
                                   "animation-fill-mode", "animation-play-state", "animation-name", "animation-timeline", "animation-range-start",
                                   "animation-range-end"}, Shorthand::Animation});
        l.push_back({"text-decoration", {"text-decoration-line", "text-decoration-thickness", "text-decoration-style", "text-decoration-color"}, Shorthand::Keyed});
        l.push_back({"columns", {"column-width", "column-count", "column-height", "column-wrap"}, Shorthand::Keyed});
        l.push_back({"outline", {"outline-color", "outline-style", "outline-width"}, Shorthand::Keyed});
        l.push_back({"list-style", {"list-style-position", "list-style-image", "list-style-type"}, Shorthand::Keyed});
        l.push_back({"flex-flow", {"flex-direction", "flex-wrap"}, Shorthand::Keyed});
        l.push_back({"background", {"background-image", "background-position-x", "background-position-y", "background-size", "background-repeat",
                                    "background-attachment", "background-origin", "background-clip", "background-color"}, Shorthand::Background});
        l.push_back({"mask", {"mask-image", "mask-position", "mask-size", "mask-repeat", "mask-origin", "mask-clip", "mask-composite", "mask-mode"}, Shorthand::Mask});
        l.push_back({"transition", {"transition-property", "transition-duration", "transition-timing-function", "transition-delay", "transition-behavior"},
                     Shorthand::Transition});
        l.push_back({"flex", {"flex-grow", "flex-shrink", "flex-basis"}, Shorthand::Flex});
        l.push_back({"overflow", {"overflow-x", "overflow-y"}, Shorthand::Pair});
        l.push_back({"gap", {"row-gap", "column-gap"}, Shorthand::Pair});
        l.push_back({"place-items", {"align-items", "justify-items"}, Shorthand::Pair});
        l.push_back({"place-content", {"align-content", "justify-content"}, Shorthand::Pair});
        l.push_back({"place-self", {"align-self", "justify-self"}, Shorthand::Pair});
        for (const char* box : {"margin", "padding", "inset", "scroll-margin", "scroll-padding"})  // (the logical pairs: CSS Logical 1)
            for (const char* axis : {"-block", "-inline"}) {
                std::string n = std::string(box) + axis;
                l.push_back({nullptr, {n + "-start", n + "-end"}, Shorthand::Pair});
            }
        for (const char* axis : {"-block", "-inline"})
            for (const char* part : {"-width", "-style", "-color"})
                l.push_back({nullptr, {std::string("border") + axis + "-start" + part, std::string("border") + axis + "-end" + part}, Shorthand::Pair});
        return l;
    }();
    return list;
}
std::string shorthandName(const Shorthand& s) {  // (a side's border, and a logical pair, are named from their longhands)
    if (s.name) return s.name;
    const std::string& l = s.longhands[0];
    if (s.kind == Shorthand::Pair) {  // (margin-block-start: margin-block; border-block-start-width: border-block-width)
        size_t at = l.find("-start");
        return l.substr(0, at) + l.substr(at + 6);
    }
    return l.substr(0, l.size() - 6);
}
const Shorthand* shorthandOf(std::string_view name) {
    for (auto& s : shorthands())
        if (shorthandName(s) == name) return &s;
    return nullptr;
}
bool wideKeyword(const std::string& v) { return in(v, {"inherit", "initial", "unset", "revert", "revert-layer"}); }
const char* borderInitial(size_t part) { return part == 0 ? "medium" : part == 1 ? "none" : "currentcolor"; }
const char* imageInitial(size_t part) { static const char* v[] = {"none", "100%", "1", "0", "stretch"}; return v[part]; }
// width, style and colour of a border's value, in any order (the ones not given initial)
void borderParts(const std::string& value, std::string out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = borderInitial(i);
    for (auto& part : topLevelParts(value)) {
        if (in(part, {"none", "hidden", "dotted", "dashed", "solid", "double", "groove", "ridge", "inset", "outset"})) out[1] = part;
        else if (lengthPart(part) || in(part, {"thin", "medium", "thick"})) out[0] = part;
        else out[2] = part;
    }
}
// The initial values of the longhands of the shorthands told apart by their kinds of value (CSS Cascade 4, 3: what a
// shorthand leaves out is set to it)
const char* keyedInitial(const std::string& longhand) {
    static const std::pair<const char*, const char*> initial[] = {
        {"text-decoration-line", "none"}, {"text-decoration-thickness", "auto"}, {"text-decoration-style", "solid"}, {"text-decoration-color", "currentcolor"},
        {"column-width", "auto"}, {"column-count", "auto"}, {"column-height", "auto"}, {"column-wrap", "auto"},
        {"outline-color", "auto"}, {"outline-style", "none"}, {"outline-width", "medium"},
        {"list-style-position", "outside"}, {"list-style-image", "none"}, {"list-style-type", "disc"},
        {"flex-direction", "row"}, {"flex-wrap", "nowrap"}, {"text-emphasis-style", "none"}, {"text-emphasis-color", "currentcolor"}};
    for (auto& [name, value] : initial)
        if (longhand == name) return value;
    return "";
}
// Which longhand of these shorthands a part of its value is (-1: none): by its kind of value
int keyedPart(const std::string& shorthand, const std::string& part, const std::vector<std::string>& taken) {
    bool length = lengthPart(part), number = !part.empty() && part.find_first_not_of("0123456789.") == npos;
    auto free = [&](int i) { return taken[i].empty() ? i : -1; };
    if (shorthand == "text-decoration") {
        if (in(part, {"none", "underline", "overline", "line-through", "blink"})) return 0;  // (several lines are one value: joined later)
        if (in(part, {"solid", "double", "dotted", "dashed", "wavy"})) return free(2);
        if (length || in(part, {"auto", "from-font"})) return free(1);
        return free(3);
    }
    if (shorthand == "columns") return number ? free(1) : length ? free(0) : part == "auto" ? (taken[0].empty() ? 0 : free(1)) : -1;
    if (shorthand == "outline") {
        if (in(part, {"auto", "none", "dotted", "dashed", "solid", "double", "groove", "ridge", "inset", "outset"}) && taken[1].empty()) return 1;
        if (length || in(part, {"thin", "medium", "thick"})) return free(2);
        return free(0);
    }
    if (shorthand == "list-style") {
        if (in(part, {"inside", "outside"})) return free(0);
        if (part.find('(') != npos) return free(1);
        if (part == "none") return -2;  // (none: whichever of image and type is not given otherwise)
        return free(2);
    }
    if (shorthand == "text-emphasis")  // (a style's keywords are one value: joined later)
        return in(part, {"none", "filled", "open", "dot", "circle", "double-circle", "triangle", "sesame"}) || part[0] == '"' || part[0] == '\'' ? 0 : free(1);
    if (shorthand == "flex-flow") return in(part, {"row", "row-reverse", "column", "column-reverse"}) ? free(0) : in(part, {"nowrap", "wrap", "wrap-reverse"}) ? free(1) : -1;
    return -1;
}
// A grid value's tokens (CSS Grid 1, 7): a string one, line names in brackets one ("[a b]"), "/" one
std::vector<std::string> gridTokens(const std::string& value) {
    std::string spaced;
    char quote = 0;
    int depth = 0;
    for (char c : value) {
        if (quote) {
            spaced += c;
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (depth == 0 && (c == '/' || c == '[' || c == ']')) spaced += std::string(" ") + c + " ";
        else spaced += c;
    }
    std::vector<std::string> out;
    std::string names;
    bool inNames = false;
    for (auto& t : topLevelParts(spaced)) {
        if (t == "[") inNames = true, names.clear();
        else if (t == "]" && inNames) out.push_back("[" + names + "]"), inNames = false;
        else if (inNames) names += (names.empty() ? "" : " ") + t;
        else out.push_back(t);
    }
    return out;
}
std::string joinTokens(const std::vector<std::string>& t, size_t from, size_t to) {
    std::string out;
    for (size_t i = from; i < to && i < t.size(); ++i) out += (out.empty() ? "" : " ") + t[i];
    return out;
}
// The groups of a value between its slashes; none when one is empty
std::vector<std::string> slashGroups(const std::string& value) {
    auto t = gridTokens(value);
    std::vector<std::string> groups;
    size_t from = 0;
    for (size_t i = 0; i <= t.size(); ++i)
        if (i == t.size() || t[i] == "/") {
            if (i == from) return {};
            groups.push_back(joinTokens(t, from, i));
            from = i + 1;
        }
    return groups;
}
// A <custom-ident> alone (a grid line's name): what a grid line left out repeats (CSS Grid 1, 8.4)
bool lineName(const std::string& v) {
    if (v.empty() || v.find(' ') != npos || in(v, {"auto", "span", "inherit", "initial", "unset", "default", "revert", "revert-layer"})) return false;
    unsigned char c = v[0];
    if (isdigit(c) || c == '"' || c == '\'' || (c == '-' && v.size() > 1 && isdigit((unsigned char)v[1]))) return false;
    for (unsigned char x : v)
        if (!(isalnum(x) || x == '-' || x == '_' || x >= 0x80)) return false;
    return true;
}
std::string lineOmitted(const std::string& from) { return lineName(from) ? from : "auto"; }
bool areaString(const std::string& t) { return !t.empty() && (t[0] == '"' || t[0] == '\''); }
// grid-template's longhands (rows, columns, areas) from its value (CSS Grid 1, 7.4); none when it is not one
std::vector<std::string> gridTemplateParts(const std::string& value) {
    auto t = gridTokens(value);
    if (t.size() == 1 && t[0] == "none") return {"none", "none", "none"};
    size_t slash = std::find(t.begin(), t.end(), "/") - t.begin();
    if (slash < t.size() && std::find(t.begin() + slash + 1, t.end(), "/") != t.end()) return {};
    bool strings = std::any_of(t.begin(), t.begin() + slash, areaString);
    std::string columns = slash < t.size() ? joinTokens(t, slash + 1, t.size()) : "none";
    if (slash < t.size() && columns.empty()) return {};
    if (!strings) {
        if (slash >= t.size() || slash == 0) return {};
        return {joinTokens(t, 0, slash), columns, "none"};
    }
    // [ <line-names>? <string> <track-size>? <line-names>? ]+: the names between two rows are one line's
    std::vector<std::string> rows, areas;
    std::string pending;
    for (size_t i = 0; i < slash;) {
        if (t[i][0] == '[') {
            pending += (pending.empty() ? "" : " ") + t[i].substr(1, t[i].size() - 2);
            ++i;
            continue;
        }
        if (!areaString(t[i])) return {};
        if (!pending.empty()) rows.push_back("[" + pending + "]"), pending.clear();
        areas.push_back(t[i++]);
        if (i < slash && t[i][0] != '[' && !areaString(t[i])) rows.push_back(t[i++]);
        else rows.push_back("auto");
    }
    if (!pending.empty()) rows.push_back("[" + pending + "]");
    return {joinTokens(rows, 0, rows.size()), columns, joinTokens(areas, 0, areas.size())};
}
std::string gridTemplateText(const std::string& rows, const std::string& columns, const std::string& areas) {
    if (areas == "none") return rows == "none" && columns == "none" ? "none" : rows + " / " + columns;
    // the strings, each with its row's size (left out when auto) and the line names around it
    auto strings = topLevelParts(areas), r = gridTokens(rows);
    std::string out;
    size_t k = 0;
    for (auto& x : r) {
        if (x.find('(') != npos || x == "none") return "";
        if (x[0] == '[') {
            out += (out.empty() ? "" : " ") + x;
            continue;
        }
        if (k >= strings.size()) return "";
        out += (out.empty() ? "" : " ") + strings[k++];
        if (x != "auto") out += " " + x;
    }
    if (k != strings.size()) return "";
    return columns == "none" ? out : out + " / " + columns;
}
// The longhands a shorthand's (serialized) value sets, in its order; none when it cannot say (a var())
std::vector<std::string> expandShorthand(const Shorthand& s, const std::string& value) {
    std::vector<std::string> v(s.longhands.size());
    if (wideKeyword(value)) {
        for (auto& x : v) x = value;
        return v;
    }
    auto box = [](const std::vector<std::string>& p, std::string out[4]) {
        out[0] = p[0], out[1] = p.size() > 1 ? p[1] : p[0], out[2] = p.size() > 2 ? p[2] : p[0], out[3] = p.size() > 3 ? p[3] : out[1];
    };
    auto parts = topLevelParts(value);
    if (parts.empty()) return {};
    switch (s.kind) {
    case Shorthand::Box: {
        if (parts.size() > 4) return {};
        std::string o[4];
        box(parts, o);
        for (int i = 0; i < 4; ++i) v[i] = o[i];
        break;
    }
    case Shorthand::BorderSide:
    case Shorthand::Border: {
        std::string p[3];
        borderParts(value, p);
        if (s.kind == Shorthand::BorderSide) {
            for (int i = 0; i < 3; ++i) v[i] = p[i];
        } else {
            for (int i = 0; i < 12; ++i) v[i] = p[i / 4];
            for (int i = 0; i < 5; ++i) v[12 + i] = imageInitial(i);
        }
        break;
    }
    case Shorthand::Radius: {
        size_t slash = value.find(" / ");
        auto h = topLevelParts(value.substr(0, slash)), w = slash == npos ? h : topLevelParts(value.substr(slash + 3));
        if (h.empty() || h.size() > 4 || w.empty() || w.size() > 4) return {};
        std::string a[4], b[4];
        box(h, a);
        box(w, b);
        for (int i = 0; i < 4; ++i) v[i] = a[i] == b[i] ? a[i] : a[i] + " " + b[i];
        break;
    }
    case Shorthand::Keyed: {
        std::string name = shorthandName(s);
        std::vector<std::string> taken(s.longhands.size());
        int nones = 0;
        for (auto& part : parts) {
            int k = keyedPart(name, part, taken);
            if (k == -2) ++nones;
            else if (k < 0) return {};
            else taken[k] += (taken[k].empty() ? "" : " ") + part;
        }
        if (nones) {  // (list-style's none: the image and the type that are not given)
            if (nones > (int)taken[1].empty() + (int)taken[2].empty()) return {};
            if (taken[2].empty() && nones-- > 0) taken[2] = "none";
            if (taken[1].empty() && nones-- > 0) taken[1] = "none";
        }
        for (size_t i = 0; i < v.size(); ++i) v[i] = taken[i].empty() ? keyedInitial(s.longhands[i]) : taken[i];
        break;
    }
    case Shorthand::Font: {  // ([style || variant || weight || stretch] size [/ line-height] family; 15.? the font shorthand)
        static const char* resets[] = {"normal", "normal", "normal", "normal", "normal", "none", "normal", "auto", "auto", "normal", "normal", "normal", "normal"};
        for (int i = 0; i < 13; ++i) v[1 + i] = resets[i];
        v[0] = v[1] = v[14] = v[15] = "normal", v[17] = "normal";
        size_t i = 0;
        bool sized = false;
        for (; i < parts.size() && !sized; ++i) {
            const std::string& p = parts[i];
            if (p == "normal") continue;
            if (in(p, {"italic", "oblique"})) v[0] = p;
            else if (p == "small-caps") v[1] = p;
            else if (in(p, {"bold", "bolder", "lighter"}) || (p.find_first_not_of("0123456789") == npos && !p.empty())) v[14] = p;
            else if (in(p, {"ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "semi-expanded", "expanded", "extra-expanded", "ultra-expanded"})) v[15] = p;
            else if (lengthPart(p) || in(p, {"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large", "larger", "smaller"})) {
                v[16] = p;
                sized = true;
                if (i + 2 < parts.size() && parts[i + 1] == "/") v[17] = parts[i + 2], i += 2;
            } else return {};  // (a system font, or what is not a font)
        }
        if (!sized || i >= parts.size()) return {};
        std::string family;
        for (; i < parts.size(); ++i) family += (family.empty() ? "" : " ") + parts[i];
        v[18] = family;
        break;
    }
    case Shorthand::Animation: {  // (each item: duration, timing function, delay, count, direction, fill mode, state, name)
        static const char* initial[] = {"0s", "ease", "0s", "1", "normal", "none", "running", "none"};
        for (auto& item : commaItems(value)) {
            std::string part[8];
            int times = 0;
            for (auto& p : topLevelParts(item)) {
                if (lengthPart(p) && p.back() == 's' && times < 2) part[times++ == 0 ? 0 : 2] = p;
                else if (part[1].empty() && (in(p, {"ease", "linear", "ease-in", "ease-out", "ease-in-out", "step-start", "step-end"}) || p.find('(') != npos)) part[1] = p;
                else if (part[3].empty() && (p == "infinite" || (!p.empty() && p.find_first_not_of("0123456789.") == npos))) part[3] = p;
                else if (part[4].empty() && in(p, {"normal", "reverse", "alternate", "alternate-reverse"})) part[4] = p;
                else if (part[5].empty() && in(p, {"none", "forwards", "backwards", "both"})) part[5] = p;
                else if (part[6].empty() && in(p, {"running", "paused"})) part[6] = p;
                else if (part[7].empty()) part[7] = p;
                else return {};
            }
            for (int k = 0; k < 8; ++k) v[k] += (v[k].empty() ? "" : ", ") + (part[k].empty() ? initial[k] : part[k]);
        }
        v[8] = "auto", v[9] = "normal", v[10] = "normal";
        break;
    }
    case Shorthand::BorderAxis: {  // (both sides of an axis alike)
        std::string p[3];
        borderParts(value, p);
        for (int i = 0; i < 6; ++i) v[i] = p[i / 2];
        break;
    }
    case Shorthand::GridLine: {  // (start [/ end]: the end left out repeats a line's name, else is auto)
        auto g = slashGroups(value);
        if (g.empty() || g.size() > 2) return {};
        v[0] = g[0], v[1] = g.size() > 1 ? g[1] : lineOmitted(g[0]);
        break;
    }
    case Shorthand::GridArea: {  // (row start, column start, row end, column end)
        auto g = slashGroups(value);
        if (g.empty() || g.size() > 4) return {};
        v[0] = g[0];
        v[1] = g.size() > 1 ? g[1] : lineOmitted(v[0]);
        v[2] = g.size() > 2 ? g[2] : lineOmitted(v[0]);
        v[3] = g.size() > 3 ? g[3] : lineOmitted(v[1]);
        break;
    }
    case Shorthand::GridTemplate:
        v = gridTemplateParts(value);
        if (v.empty()) return {};
        break;
    case Shorthand::Grid: {  // (a template, the auto-flow ones initial; or auto-flow on the side of the rows or the columns)
        auto t = gridTokens(value);
        size_t slash = std::find(t.begin(), t.end(), "/") - t.begin();
        auto has = [&](size_t from, size_t to, const char* w) { return std::find(t.begin() + from, t.begin() + to, w) != t.begin() + to; };
        if (slash < t.size() && (has(0, slash, "auto-flow") || has(slash + 1, t.size(), "auto-flow"))) {
            bool rowSide = has(0, slash, "auto-flow");
            size_t from = rowSide ? 0 : slash + 1, to = rowSide ? slash : t.size();
            bool dense = has(from, to, "dense");
            std::vector<std::string> sizes;
            for (size_t i = from; i < to; ++i)
                if (t[i] != "auto-flow" && t[i] != "dense") sizes.push_back(t[i]);
            std::string other = rowSide ? joinTokens(t, slash + 1, t.size()) : joinTokens(t, 0, slash);
            if (other.empty()) return {};
            std::string size = sizes.empty() ? "auto" : joinTokens(sizes, 0, sizes.size());
            v = {rowSide ? "none" : other, rowSide ? other : "none", "none", rowSide ? (dense ? "dense" : "row") : (dense ? "column dense" : "column"),
                 rowSide ? size : "auto", rowSide ? "auto" : size};
            break;
        }
        auto tpl = gridTemplateParts(value);
        if (tpl.empty()) return {};
        v = {tpl[0], tpl[1], tpl[2], "row", "auto", "auto"};
        break;
    }
    case Shorthand::Container: {  // (<name> [/ <type>])
        auto g = slashGroups(value);
        if (g.empty() || g.size() > 2) return {};
        v[0] = g[0], v[1] = g.size() > 1 ? g[1] : "normal";
        break;
    }
    case Shorthand::Mask: {  // (each layer: image, position [/ size], repeat, origin, clip, composite, mode: CSS Masking 1, 7.8)
        auto layers = commaItems(value);
        for (size_t li = 0; li < layers.size(); ++li) {
            std::string part[8] = {"none", "0% 0%", "auto", "repeat", "border-box", "border-box", "add", "match-source"};
            std::vector<std::string> position, boxes;
            bool size = false;
            int repeats = 0;
            std::string sizeText;
            for (auto& p : topLevelParts(layers[li])) {
                if (p == "/") { size = true; continue; }
                if (size) {  // (one or two values after the slash)
                    sizeText += (sizeText.empty() ? "" : " ") + p;
                    if (sizeText.find(' ') != npos || in(p, {"cover", "contain"})) size = false;
                    continue;
                }
                if (p == "none" || p.find('(') != npos) part[0] = p;
                else if (in(p, {"left", "right", "top", "bottom", "center"}) || lengthPart(p)) position.push_back(p == "0" ? "0px" : p);
                else if (in(p, {"repeat", "repeat-x", "repeat-y", "no-repeat", "space", "round"})) part[3] = repeats++ ? part[3] + " " + p : p;
                else if (in(p, {"border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box", "no-clip"})) boxes.push_back(p);
                else if (in(p, {"add", "subtract", "intersect", "exclude"})) part[6] = p;
                else if (in(p, {"alpha", "luminance", "match-source"})) part[7] = p;
                else return {};
            }
            if (!sizeText.empty()) part[2] = sizeText;
            if (!position.empty()) {  // (as a background's: x then y)
                std::vector<std::string> groups;
                for (auto& p : position) {
                    if (!groups.empty() && lengthPart(p) && in(groups.back(), {"left", "right", "top", "bottom"})) groups.back() += " " + p;
                    else groups.push_back(p);
                }
                if (groups.size() > 2) return {};
                auto vertical = [](const std::string& g) { return g.rfind("top", 0) == 0 || g.rfind("bottom", 0) == 0; };
                auto horizontal = [](const std::string& g) { return g.rfind("left", 0) == 0 || g.rfind("right", 0) == 0; };
                if (groups.size() == 1) part[1] = vertical(groups[0]) ? "center " + groups[0] : groups[0] + " center";
                else if (vertical(groups[0]) || horizontal(groups[1])) part[1] = groups[1] + " " + groups[0];
                else part[1] = groups[0] + " " + groups[1];
            }
            // a box alone is the origin and the clip; two, the origin then the clip; no-clip, the clip
            if (boxes.size() > 2 || (boxes.size() == 2 && boxes[0] == "no-clip" && boxes[1] == "no-clip")) return {};
            if (boxes.size() == 1) {
                if (boxes[0] == "no-clip") part[5] = "no-clip";
                else part[4] = part[5] = boxes[0];
            } else if (boxes.size() == 2) {
                bool clipFirst = boxes[0] == "no-clip";
                part[4] = boxes[clipFirst ? 1 : 0], part[5] = boxes[clipFirst ? 0 : 1];
            }
            for (int i = 0; i < 8; ++i) v[i] += (li ? ", " : "") + part[i];
        }
        break;
    }
    case Shorthand::Background: {  // (each layer: image, position, size, repeat, attachment, boxes; the last a colour too)
        auto layers = commaItems(value);
        for (size_t li = 0; li < layers.size(); ++li) {
            std::string part[9] = {"none", "0%", "0%", "auto", "repeat", "scroll", "padding-box", "border-box", "transparent"};
            std::vector<std::string> position, boxes;
            bool size = false;
            int repeats = 0;
            std::string sizeText;
            for (auto& p : topLevelParts(layers[li])) {
                if (p == "/") { size = true; continue; }
                if (size) {  // (one or two values after the slash)
                    sizeText += (sizeText.empty() ? "" : " ") + p;
                    if (sizeText.find(' ') != npos || in(p, {"cover", "contain"})) size = false;
                    continue;
                }
                if (p == "none" || p.find('(') != npos && !in(p.substr(0, p.find('(')), {"calc", "rgb", "rgba", "hsl", "hsla", "hwb", "color", "lab", "lch", "oklab", "oklch"}))
                    part[0] = p;
                else if (in(p, {"left", "right", "top", "bottom", "center"}) || lengthPart(p)) position.push_back(p == "0" ? "0px" : p);
                else if (in(p, {"repeat", "repeat-x", "repeat-y", "no-repeat", "space", "round"})) part[4] = repeats++ ? part[4] + " " + p : p;
                else if (in(p, {"scroll", "fixed", "local"})) part[5] = p;
                else if (in(p, {"border-box", "padding-box", "content-box", "text"})) boxes.push_back(p);
                else if (li + 1 == layers.size()) part[8] = p;
                else return {};
            }
            if (!sizeText.empty()) part[3] = sizeText;
            if (!position.empty()) {  // (x and y: a lone value or keyword pairs, top and bottom saying y)
                std::vector<std::string> groups;
                for (auto& p : position) {
                    if (!groups.empty() && lengthPart(p) && in(groups.back(), {"left", "right", "top", "bottom"})) groups.back() += " " + p;
                    else groups.push_back(p);
                }
                if (groups.size() > 2) return {};
                auto vertical = [](const std::string& g) { return g.rfind("top", 0) == 0 || g.rfind("bottom", 0) == 0; };
                auto horizontal = [](const std::string& g) { return g.rfind("left", 0) == 0 || g.rfind("right", 0) == 0; };
                if (groups.size() == 1) {
                    if (vertical(groups[0])) part[1] = "center", part[2] = groups[0];
                    else part[1] = groups[0], part[2] = "center";
                } else if (vertical(groups[0]) || horizontal(groups[1])) part[1] = groups[1], part[2] = groups[0];
                else part[1] = groups[0], part[2] = groups[1];
            }
            if (!boxes.empty()) part[6] = boxes[0], part[7] = boxes.size() > 1 ? boxes[1] : boxes[0];
            for (int i = 0; i < 8; ++i) v[i] += (li ? ", " : "") + part[i];
            if (li + 1 == layers.size()) v[8] = part[8];
        }
        break;
    }
    case Shorthand::Transition: {  // (each of its comma's items: property, duration, timing function, delay, behaviour)
        for (auto& item : commaItems(value)) {
            std::string part[5] = {"all", "0s", "ease", "0s", "normal"};
            int times = 0;
            for (auto& p : topLevelParts(item)) {
                if (lengthPart(p) && p.back() == 's') part[times++ == 0 ? 1 : 3] = p;
                else if (in(p, {"normal", "allow-discrete"})) part[4] = p;
                else if (in(p, {"ease", "linear", "ease-in", "ease-out", "ease-in-out", "step-start", "step-end"}) || p.find('(') != npos) part[2] = p;
                else part[0] = p;
            }
            for (int i = 0; i < 5; ++i) v[i] += (v[i].empty() ? "" : ", ") + part[i];
        }
        break;
    }
    case Shorthand::Image:  // (only none: what the border shorthand resets it to)
        if (value != "none") return {};
        for (int i = 0; i < 5; ++i) v[i] = imageInitial(i);
        break;
    case Shorthand::Flex:
        if (parts.size() != 3) return {};
        for (int i = 0; i < 3; ++i) v[i] = parts[i];
        break;
    case Shorthand::Pair:
        if (parts.size() > 2) return {};
        v[0] = parts[0], v[1] = parts.size() > 1 ? parts[1] : parts[0];
        break;
    }
    return v;
}
std::string shortestBox(const std::string& t, const std::string& r, const std::string& b, const std::string& l) {
    return l != r ? t + " " + r + " " + b + " " + l : b != t ? t + " " + r + " " + b : r != t ? t + " " + r : t;
}
// A shorthand's value from its longhands' (in its order), or "" when it cannot say them all
std::string composeShorthand(const Shorthand& s, const std::vector<std::string>& v) {
    bool anyWide = false, allSame = true;
    for (auto& x : v) anyWide |= wideKeyword(x), allSame &= x == v[0];
    if (anyWide) return allSame ? v[0] : "";
    switch (s.kind) {
    case Shorthand::Box: return shortestBox(v[0], v[1], v[2], v[3]);
    case Shorthand::BorderSide:
    case Shorthand::Border: {
        if (s.kind == Shorthand::Border) {
            for (int i = 0; i < 5; ++i)
                if (v[12 + i] != imageInitial(i)) return "";
            for (int i = 0; i < 12; ++i)
                if (v[i] != v[i / 4 * 4]) return "";
        }
        int step = s.kind == Shorthand::Border ? 4 : 1;
        std::string out;
        for (int i = 0; i < 3; ++i)
            if (v[i * step] != borderInitial(i)) out += (out.empty() ? "" : " ") + v[i * step];
        return out.empty() ? "none" : out;
    }
    case Shorthand::Radius: {
        std::string a[4], b[4];
        for (int i = 0; i < 4; ++i) {
            auto p = topLevelParts(v[i]);
            if (p.empty() || p.size() > 2) return "";
            a[i] = p[0], b[i] = p.size() > 1 ? p[1] : p[0];
        }
        std::string h = shortestBox(a[0], a[1], a[2], a[3]), w = shortestBox(b[0], b[1], b[2], b[3]);
        return h == w ? h : h + " / " + w;
    }
    case Shorthand::Image:
        for (int i = 0; i < 5; ++i)
            if (v[i] != imageInitial(i)) return "";
        return "none";
    case Shorthand::Keyed: {  // (what is not initial, in their order; the initial value of one when all are)
        std::string name = shorthandName(s), out;
        std::vector<size_t> order(v.size());
        for (size_t i = 0; i < v.size(); ++i) order[i] = i;
        if (name == "columns") order = {0, 1};
        if (name == "list-style" && v[1] == "none" && v[2] == "none") return v[0] == "outside" ? "none" : v[0] + " none";
        for (size_t i : order)
            if (v[i] != keyedInitial(s.longhands[i])) out += (out.empty() ? "" : " ") + v[i];
        if (name == "columns" && (v[2] != "auto" || v[3] != "auto")) return "";
        if (out.empty()) out = name == "list-style" ? "disc" : name == "flex-flow" ? "row" : name == "columns" ? "auto" : keyedInitial(s.longhands[name == "outline" ? 1 : 0]);
        return out;
    }
    case Shorthand::Font: {  // (the parts the shorthand can say: none of the others set)
        static const char* resets[] = {"normal", "normal", "normal", "normal", "none", "normal", "auto", "auto", "normal", "normal", "normal", "normal"};
        for (int i = 0; i < 12; ++i)
            if (v[2 + i] != resets[i]) return "";
        if (v[1] != "normal" && v[1] != "small-caps") return "";
        std::string out;
        for (int i : {0, 1, 14, 15})
            if (v[i] != "normal") out += v[i] + " ";
        out += v[16];
        if (v[17] != "normal") out += " / " + v[17];
        return out + " " + v[18];
    }
    case Shorthand::Animation: {  // (each item with all its parts, as other engines write it)
        if (v[8] != "auto" || v[9] != "normal" || v[10] != "normal") return "";
        std::vector<std::vector<std::string>> lists;
        for (int k = 0; k < 8; ++k) lists.push_back(commaItems(v[k]));
        std::string out;
        for (size_t i = 0; i < lists[0].size(); ++i) {
            std::string item;
            for (auto& l : lists) {
                if (l.size() != lists[0].size()) return "";
                item += (item.empty() ? "" : " ") + l[i];
            }
            out += (out.empty() ? "" : ", ") + item;
        }
        return out;
    }
    case Shorthand::BorderAxis: {
        for (int i = 0; i < 6; i += 2)
            if (v[i] != v[i + 1]) return "";
        std::string out;
        for (int i = 0; i < 3; ++i)
            if (v[i * 2] != borderInitial(i)) out += (out.empty() ? "" : " ") + v[i * 2];
        return out.empty() ? "none" : out;
    }
    case Shorthand::GridLine: return v[1] == lineOmitted(v[0]) ? v[0] : v[0] + " / " + v[1];
    case Shorthand::GridArea: {  // (the shortest that gives the same: from the end, what would be left out anyway)
        size_t n = 4;
        if (v[3] == lineOmitted(v[1])) {
            n = 3;
            if (v[2] == lineOmitted(v[0])) {
                n = 2;
                if (v[1] == lineOmitted(v[0])) n = 1;
            }
        }
        std::string out = v[0];
        for (size_t i = 1; i < n; ++i) out += " / " + v[i];
        return out;
    }
    case Shorthand::GridTemplate: return gridTemplateText(v[0], v[1], v[2]);
    case Shorthand::Grid: {  // (a template, when the auto-flow ones are initial; else auto-flow on one side)
        if (v[3] == "row" && v[4] == "auto" && v[5] == "auto") return gridTemplateText(v[0], v[1], v[2]);
        if (v[2] != "none") return "";
        bool dense = v[3].find("dense") != npos, column = v[3].find("column") != npos;
        if (!column && v[5] == "auto" && v[0] == "none") return std::string("auto-flow") + (dense ? " dense" : "") + (v[4] != "auto" ? " " + v[4] : "") + " / " + v[1];
        if (column && v[4] == "auto" && v[1] == "none") return v[0] + " / auto-flow" + (dense ? " dense" : "") + (v[5] != "auto" ? " " + v[5] : "");
        return "";
    }
    case Shorthand::Container: return v[1] == "normal" ? v[0] : v[0] + " / " + v[1];
    case Shorthand::Mask: {  // (each layer what is not initial, in the grammar's order; none when nothing is)
        std::vector<std::vector<std::string>> lists;
        for (int i = 0; i < 8; ++i) lists.push_back(commaItems(v[i]));
        std::string out;
        for (size_t li = 0; li < lists[0].size(); ++li) {
            std::string part[8];
            for (int i = 0; i < 8; ++i) {
                if (lists[i].size() != lists[0].size()) return "";
                part[i] = lists[i][li];
            }
            std::string layer;
            auto add = [&](const std::string& s) { layer += (layer.empty() ? "" : " ") + s; };
            if (part[0] != "none") add(part[0]);
            if (part[1] != "0% 0%" || part[2] != "auto") add(part[1]);
            if (part[2] != "auto") add("/ " + part[2]);
            if (part[3] != "repeat") add(part[3]);
            if (part[4] == part[5]) {
                if (part[4] != "border-box") add(part[4]);
            } else if (part[5] == "no-clip" && part[4] == "border-box") add("no-clip");
            else add(part[4] + " " + part[5]);
            if (part[6] != "add") add(part[6]);
            if (part[7] != "match-source") add(part[7]);
            out += (out.empty() ? "" : ", ") + (layer.empty() ? "none" : layer);
        }
        return out;
    }
    case Shorthand::Background: {  // (each layer what is not initial; none when nothing is)
        std::vector<std::vector<std::string>> lists;
        for (int i = 0; i < 8; ++i) lists.push_back(commaItems(v[i]));
        std::string out;
        for (size_t li = 0; li < lists[0].size(); ++li) {
            std::string part[8];
            for (int i = 0; i < 8; ++i) {
                if (lists[i].size() != lists[0].size()) return "";
                part[i] = lists[i][li];
            }
            std::string layer;
            auto add = [&](const std::string& s) { layer += (layer.empty() ? "" : " ") + s; };
            if (part[0] != "none") add(part[0]);
            if (part[1] != "0%" || part[2] != "0%" || part[3] != "auto") add(part[1] + " " + part[2]);
            if (part[3] != "auto") add("/ " + part[3]);
            if (part[4] != "repeat") add(part[4]);
            if (part[5] != "scroll") add(part[5]);
            if (part[6] != "padding-box" || part[7] != "border-box") add(part[6] + " " + part[7]);
            if (li + 1 == lists[0].size() && v[8] != "transparent") add(v[8]);
            out += (out.empty() ? "" : ", ") + (layer.empty() ? "none" : layer);
        }
        return out;
    }
    case Shorthand::Transition: {  // (as many items in each; then written without what is initial)
        std::vector<std::vector<std::string>> lists;
        for (auto& x : v) lists.push_back(commaItems(x));
        std::string out;
        for (size_t i = 0; i < lists[0].size(); ++i) {
            std::string item;
            for (auto& l : lists) {
                if (l.size() != lists[0].size()) return "";
                item += (item.empty() ? "" : " ") + l[i];
            }
            out += (out.empty() ? "" : ", ") + item;
        }
        return css_specified_value("transition", out);
    }
    case Shorthand::Flex: return v[0] + " " + v[1] + " " + v[2];
    case Shorthand::Pair: return v[0] == v[1] ? v[0] : v[0] + " " + v[1];
    }
    return "";
}
Decl* blockFind(std::vector<Decl>& block, const std::string& prop) {
    for (auto& d : block)
        if (d.prop == prop) return &d;
    return nullptr;
}
const char* const kFontVariant[] = {"font-variant-ligatures", "font-variant-caps", "font-variant-alternates", "font-variant-numeric",
                                    "font-variant-east-asian", "font-variant-position", "font-variant-emoji"};
// kept_longhands for one of the shorthands that set kept longhands, its longhands given
bool kept_shorthand(std::string_view prop, const std::vector<std::string>& longhands, const std::string& value,
                    std::vector<std::pair<const KeptValue*, std::string>>& out) {
    std::string l = lower(trim(value));
    std::vector<std::string> v(longhands.size());
    auto fits = [](const char* longhand, const std::string& part) {
        std::string computed;
        return kept_compute(*kept_value(longhand), part, 16, computed);
    };
    if (wideKeyword(l)) {
        for (auto& x : v) x = l;
    } else if (prop == "white-space") {  // (CSS Text 4, 3: the keywords of CSS 2, or the longhands' values in any order)
        static const char* const legacy[][3] = {{"normal", "collapse", "wrap"}, {"pre", "preserve", "nowrap"}, {"nowrap", "collapse", "nowrap"},
                                                {"pre-wrap", "preserve", "wrap"}, {"pre-line", "preserve-breaks", "wrap"}};
        for (auto& k : legacy)
            if (l == k[0]) v = {k[1], k[2]};
        if (v[0].empty()) {
            for (auto& part : tokens(l)) {
                size_t i = fits("white-space-collapse", part) ? 0 : fits("text-wrap-mode", part) ? 1 : 2;
                if (i == 2 || !v[i].empty()) return false;
                v[i] = part;
            }
            if (v[0].empty()) v[0] = "collapse";
            if (v[1].empty()) v[1] = "wrap";
        }
    } else if (prop == "text-wrap") {  // (CSS Text 4, 5.1: text-wrap-mode || text-wrap-style)
        for (auto& part : tokens(l)) {
            size_t i = fits("text-wrap-mode", part) ? 0 : fits("text-wrap-style", part) ? 1 : 2;
            if (i == 2 || !v[i].empty()) return false;
            v[i] = part;
        }
        if (v[0].empty()) v[0] = "wrap";
        if (v[1].empty()) v[1] = "auto";
    } else if (prop == "font-variant") {  // (CSS Fonts 4, 6.11: normal, none, or the longhands' values in any order)
        for (auto& x : v) x = "normal";
        if (l == "none") v[0] = "none";
        else if (l != "normal") {
            std::vector<std::string> parts(v.size());
            for (auto& part : tokens(l)) {
                size_t i = 0;
                while (i < longhands.size() && (part == "normal" || part == "none" || !fits(kFontVariant[i], part))) ++i;
                if (i == longhands.size()) return false;
                parts[i] += (parts[i].empty() ? "" : " ") + part;
            }
            for (size_t i = 0; i < v.size(); ++i)
                if (!parts[i].empty()) {
                    if (!fits(kFontVariant[i], parts[i])) return false;  // (two of one kind)
                    v[i] = parts[i];
                }
        }
    } else if (prop == "contain-intrinsic-size") {  // (CSS Sizing 4, 6.2: one value for both axes, or the width's and the height's)
        std::vector<std::string> sizes;
        auto T = tokens(l);
        for (size_t i = 0; i < T.size(); ++i) {
            sizes.push_back(T[i]);
            if (T[i] == "auto" && i + 1 < T.size()) sizes.back() += " " + T[++i];
        }
        if (sizes.empty() || sizes.size() > 2) return false;
        v = {sizes[0], sizes.back()};
    } else {
        const Shorthand* sh = shorthandOf(prop);
        v = expandShorthand(*sh, std::string(trim(value)));
        if (v.size() != longhands.size()) return false;
    }
    for (size_t i = 0; i < longhands.size(); ++i)
        if (const KeptValue* k = kept_value(longhands[i])) out.push_back({k, v[i]});
    return true;
}
bool kept_longhands(std::string_view prop, const std::string& value, std::vector<std::pair<const KeptValue*, std::string>>& out) {
    // the shorthands with kept longhands: this engine's table of them, and four it reads itself
    static const auto own = [] {
        std::unordered_map<std::string, std::vector<std::string>> m;
        for (const Shorthand& sh : shorthands())
            for (const std::string& l : sh.longhands)
                if (kept_value(l)) m[shorthandName(sh)] = sh.longhands;
        m["white-space"] = {"white-space-collapse", "text-wrap-mode"};
        m["text-wrap"] = {"text-wrap-mode", "text-wrap-style"};
        m["font-variant"] = {std::begin(kFontVariant), std::end(kFontVariant)};
        m["contain-intrinsic-size"] = {"contain-intrinsic-width", "contain-intrinsic-height"};
        return m;
    }();
    out.clear();
    auto found = own.find(std::string(prop));
    if (found == own.end()) return false;
    // (a page sets the same shorthands again and again: their expansions are kept, for each thread that styles pages)
    static thread_local std::unordered_map<std::string, std::pair<bool, std::vector<std::pair<const KeptValue*, std::string>>>> expanded;
    std::string key = found->first + ':' + value;
    if (auto hit = expanded.find(key); hit != expanded.end()) {
        out = hit->second.second;
        return hit->second.first;
    }
    if (expanded.size() > 4096) expanded.clear();
    bool fits = kept_shorthand(found->first, found->second, value, out);
    expanded[key] = {fits, out};
    return fits;
}
}  // namespace

namespace {
// The CSS properties a declaration may name (CSSOM 6.7.1, supported CSS properties): those of the CSS specifications
// and the Compatibility Standard's -webkit- aliases, as Chrome 156 lists them, in code-unit order. The rest, and the
// descriptors of at-rules, are dropped from declaration blocks and are no properties of a style.
const std::vector<std::string_view>& supported_properties() {
    static const std::vector<std::string_view> known = [] {
        static const char* const text =
        "-webkit-align-content -webkit-align-items -webkit-align-self -webkit-animation -webkit-animation-delay "
        "-webkit-animation-direction -webkit-animation-duration -webkit-animation-fill-mode "
        "-webkit-animation-iteration-count -webkit-animation-name -webkit-animation-play-state "
        "-webkit-animation-timing-function -webkit-app-region -webkit-appearance -webkit-backface-visibility "
        "-webkit-background-clip -webkit-background-origin -webkit-background-size -webkit-border-after "
        "-webkit-border-after-color -webkit-border-after-style -webkit-border-after-width -webkit-border-before "
        "-webkit-border-before-color -webkit-border-before-style -webkit-border-before-width "
        "-webkit-border-bottom-left-radius -webkit-border-bottom-right-radius -webkit-border-end -webkit-border-end-color "
        "-webkit-border-end-style -webkit-border-end-width -webkit-border-horizontal-spacing -webkit-border-image "
        "-webkit-border-radius -webkit-border-start -webkit-border-start-color -webkit-border-start-style "
        "-webkit-border-start-width -webkit-border-top-left-radius -webkit-border-top-right-radius "
        "-webkit-border-vertical-spacing -webkit-box-align -webkit-box-decoration-break -webkit-box-direction "
        "-webkit-box-flex -webkit-box-ordinal-group -webkit-box-orient -webkit-box-pack -webkit-box-reflect "
        "-webkit-box-shadow -webkit-box-sizing -webkit-clip-path -webkit-column-break-after -webkit-column-break-before "
        "-webkit-column-break-inside -webkit-column-count -webkit-column-gap -webkit-column-rule "
        "-webkit-column-rule-color -webkit-column-rule-style -webkit-column-rule-width -webkit-column-span "
        "-webkit-column-width -webkit-columns -webkit-filter -webkit-flex -webkit-flex-basis -webkit-flex-direction "
        "-webkit-flex-flow -webkit-flex-grow -webkit-flex-shrink -webkit-flex-wrap -webkit-font-feature-settings "
        "-webkit-font-smoothing -webkit-hyphenate-character -webkit-justify-content -webkit-line-break -webkit-line-clamp "
        "-webkit-locale -webkit-logical-height -webkit-logical-width -webkit-margin-after -webkit-margin-before "
        "-webkit-margin-end -webkit-margin-start -webkit-mask -webkit-mask-box-image -webkit-mask-box-image-outset "
        "-webkit-mask-box-image-repeat -webkit-mask-box-image-slice -webkit-mask-box-image-source "
        "-webkit-mask-box-image-width -webkit-mask-clip -webkit-mask-composite -webkit-mask-image -webkit-mask-origin "
        "-webkit-mask-position -webkit-mask-position-x -webkit-mask-position-y -webkit-mask-repeat -webkit-mask-size "
        "-webkit-max-logical-height -webkit-max-logical-width -webkit-min-logical-height -webkit-min-logical-width "
        "-webkit-opacity -webkit-order -webkit-padding-after -webkit-padding-before -webkit-padding-end "
        "-webkit-padding-start -webkit-perspective -webkit-perspective-origin -webkit-perspective-origin-x "
        "-webkit-perspective-origin-y -webkit-print-color-adjust -webkit-rtl-ordering -webkit-ruby-position "
        "-webkit-shape-image-threshold -webkit-shape-margin -webkit-shape-outside -webkit-tap-highlight-color "
        "-webkit-text-combine -webkit-text-decorations-in-effect -webkit-text-emphasis -webkit-text-emphasis-color "
        "-webkit-text-emphasis-position -webkit-text-emphasis-style -webkit-text-fill-color -webkit-text-orientation "
        "-webkit-text-security -webkit-text-size-adjust -webkit-text-stroke -webkit-text-stroke-color "
        "-webkit-text-stroke-width -webkit-transform -webkit-transform-origin -webkit-transform-origin-x "
        "-webkit-transform-origin-y -webkit-transform-origin-z -webkit-transform-style -webkit-transition "
        "-webkit-transition-delay -webkit-transition-duration -webkit-transition-property "
        "-webkit-transition-timing-function -webkit-user-drag -webkit-user-modify -webkit-user-select "
        "-webkit-writing-mode accent-color align-content align-items align-self alignment-baseline all anchor-name "
        "anchor-scope animation animation-composition animation-delay animation-direction animation-duration "
        "animation-fill-mode animation-iteration-count animation-name animation-play-state animation-range "
        "animation-range-end animation-range-start animation-timeline animation-timing-function animation-trigger "
        "app-region appearance aspect-ratio backdrop-filter backface-visibility background background-attachment "
        "background-blend-mode background-clip background-color background-image background-origin background-position "
        "background-position-x background-position-y background-repeat background-size baseline-shift baseline-source "
        "block-size border border-block border-block-color border-block-end border-block-end-color border-block-end-style "
        "border-block-end-width border-block-start border-block-start-color border-block-start-style "
        "border-block-start-width border-block-style border-block-width border-bottom border-bottom-color "
        "border-bottom-left-radius border-bottom-right-radius border-bottom-style border-bottom-width border-collapse "
        "border-color border-end-end-radius border-end-start-radius border-image border-image-outset border-image-repeat "
        "border-image-slice border-image-source border-image-width border-inline border-inline-color border-inline-end "
        "border-inline-end-color border-inline-end-style border-inline-end-width border-inline-start "
        "border-inline-start-color border-inline-start-style border-inline-start-width border-inline-style "
        "border-inline-width border-left border-left-color border-left-style border-left-width border-radius border-right "
        "border-right-color border-right-style border-right-width border-shape border-spacing border-start-end-radius "
        "border-start-start-radius border-style border-top border-top-color border-top-left-radius "
        "border-top-right-radius border-top-style border-top-width border-width bottom box-decoration-break box-shadow "
        "box-sizing break-after break-before break-inside buffered-rendering caption-side caret-animation caret-color "
        "caret-shape clear clip clip-path clip-rule color color-interpolation color-interpolation-filters color-rendering "
        "color-scheme column-count column-fill column-gap column-height column-rule column-rule-break column-rule-color "
        "column-rule-inset column-rule-inset-cap column-rule-inset-cap-end column-rule-inset-cap-start "
        "column-rule-inset-end column-rule-inset-junction column-rule-inset-junction-end column-rule-inset-junction-start "
        "column-rule-inset-start column-rule-style column-rule-visibility-items column-rule-width column-span "
        "column-width column-wrap columns contain contain-intrinsic-block-size contain-intrinsic-height "
        "contain-intrinsic-inline-size contain-intrinsic-size contain-intrinsic-width container container-name "
        "container-type content content-visibility corner-block-end-shape corner-block-start-shape "
        "corner-bottom-left-shape corner-bottom-right-shape corner-bottom-shape corner-end-end-shape "
        "corner-end-start-shape corner-inline-end-shape corner-inline-start-shape corner-left-shape corner-right-shape "
        "corner-shape corner-start-end-shape corner-start-start-shape corner-top-left-shape corner-top-right-shape "
        "corner-top-shape counter-increment counter-reset counter-set cursor cx cy d direction display dominant-baseline "
        "dynamic-range-limit empty-cells field-sizing fill fill-opacity fill-rule filter flex flex-basis flex-direction "
        "flex-flow flex-grow flex-line-count flex-shrink flex-wrap float flood-color flood-opacity font font-family "
        "font-feature-settings font-kerning font-language-override font-optical-sizing font-palette font-size "
        "font-size-adjust font-stretch font-style font-synthesis font-synthesis-small-caps font-synthesis-style "
        "font-synthesis-weight font-variant font-variant-alternates font-variant-caps font-variant-east-asian "
        "font-variant-emoji font-variant-ligatures font-variant-numeric font-variant-position font-variation-settings "
        "font-weight forced-color-adjust frame-sizing gap grid grid-area grid-auto-columns grid-auto-flow grid-auto-rows "
        "grid-column grid-column-end grid-column-gap grid-column-start grid-gap grid-row grid-row-end grid-row-gap "
        "grid-row-start grid-template grid-template-areas grid-template-columns grid-template-rows height "
        "hyphenate-character hyphenate-limit-chars hyphens image-orientation image-rendering initial-letter inline-size "
        "inset inset-block inset-block-end inset-block-start inset-inline inset-inline-end inset-inline-start "
        "interactivity interest-delay interest-delay-end interest-delay-start interpolate-size isolation justify-content "
        "justify-items justify-self left letter-spacing lighting-color line-break line-height list-style list-style-image "
        "list-style-position list-style-type margin margin-block margin-block-end margin-block-start margin-bottom "
        "margin-inline margin-inline-end margin-inline-start margin-left margin-right margin-top margin-trim marker "
        "marker-end marker-mid marker-start mask mask-clip mask-composite mask-image mask-mode mask-origin mask-position "
        "mask-repeat mask-size mask-type math-depth math-shift math-style max-block-size max-height max-inline-size "
        "max-width min-block-size min-height min-inline-size min-width mix-blend-mode object-fit object-position "
        "object-view-box offset offset-anchor offset-distance offset-path offset-position offset-rotate opacity order "
        "orphans outline outline-color outline-offset outline-style outline-width overflow overflow-anchor overflow-block "
        "overflow-clip-margin overflow-inline overflow-wrap overflow-x overflow-y overlay overscroll-behavior "
        "overscroll-behavior-block overscroll-behavior-inline overscroll-behavior-x overscroll-behavior-y padding "
        "padding-block padding-block-end padding-block-start padding-bottom padding-inline padding-inline-end "
        "padding-inline-start padding-left padding-right padding-top page page-break-after page-break-before "
        "page-break-inside page-margin-safety page-orientation paint-order perspective perspective-origin place-content "
        "place-items place-self pointer-events position position-anchor position-area position-try position-try-fallbacks "
        "position-try-order position-visibility print-color-adjust quotes r reading-flow reading-order resize right "
        "rotate row-gap row-rule row-rule-break row-rule-color row-rule-inset row-rule-inset-cap row-rule-inset-cap-end "
        "row-rule-inset-cap-start row-rule-inset-end row-rule-inset-junction row-rule-inset-junction-end "
        "row-rule-inset-junction-start row-rule-inset-start row-rule-style row-rule-visibility-items row-rule-width "
        "ruby-align ruby-overhang ruby-position rule rule-break rule-color rule-inset rule-inset-cap rule-inset-end "
        "rule-inset-junction rule-inset-start rule-overlap rule-style rule-visibility-items rule-width rx ry scale "
        "scroll-axis-lock scroll-behavior scroll-initial-target scroll-margin scroll-margin-block scroll-margin-block-end "
        "scroll-margin-block-start scroll-margin-bottom scroll-margin-inline scroll-margin-inline-end "
        "scroll-margin-inline-start scroll-margin-left scroll-margin-right scroll-margin-top scroll-marker-group "
        "scroll-padding scroll-padding-block scroll-padding-block-end scroll-padding-block-start scroll-padding-bottom "
        "scroll-padding-inline scroll-padding-inline-end scroll-padding-inline-start scroll-padding-left "
        "scroll-padding-right scroll-padding-top scroll-snap-align scroll-snap-stop scroll-snap-type scroll-target-group "
        "scroll-timeline scroll-timeline-axis scroll-timeline-name scrollbar-color scrollbar-gutter scrollbar-width "
        "shape-image-threshold shape-margin shape-outside shape-rendering size speak stop-color stop-opacity stroke "
        "stroke-dasharray stroke-dashoffset stroke-linecap stroke-linejoin stroke-miterlimit stroke-opacity stroke-width "
        "tab-size table-layout text-align text-align-last text-anchor text-autospace text-box text-box-edge text-box-trim "
        "text-combine-upright text-decoration text-decoration-color text-decoration-line text-decoration-skip-ink "
        "text-decoration-style text-decoration-thickness text-emphasis text-emphasis-color text-emphasis-position "
        "text-emphasis-style text-fit text-indent text-justify text-orientation text-overflow text-rendering text-shadow "
        "text-size-adjust text-spacing-trim text-transform text-underline-offset text-underline-position text-wrap "
        "text-wrap-mode text-wrap-style timeline-scope timeline-trigger timeline-trigger-activation-range "
        "timeline-trigger-activation-range-end timeline-trigger-activation-range-start timeline-trigger-active-range "
        "timeline-trigger-active-range-end timeline-trigger-active-range-start timeline-trigger-name "
        "timeline-trigger-source top touch-action transform transform-box transform-origin transform-style transition "
        "transition-behavior transition-delay transition-duration transition-property transition-timing-function "
        "translate trigger-scope unicode-bidi user-select vector-effect vertical-align view-timeline view-timeline-axis "
        "view-timeline-inset view-timeline-name view-transition-class view-transition-group view-transition-name "
        "view-transition-scope visibility white-space white-space-collapse widows width will-change window-drag "
        "word-break word-spacing word-wrap writing-mode x y z-index zoom ";
        std::vector<std::string_view> out;
        std::string_view all(text);
        for (size_t i = 0; i < all.size();) {
            size_t end = all.find(' ', i);
            out.push_back(all.substr(i, end - i));
            i = end + 1;
        }
        std::sort(out.begin(), out.end());
        return out;
    }();
    return known;
}
}  // namespace
bool css_property_known(std::string_view name) {  // (custom properties are always taken)
    if (name.size() > 2 && name[0] == '-' && name[1] == '-') return true;
    std::string l = lower(name);
    return std::binary_search(supported_properties().begin(), supported_properties().end(), std::string_view(l));
}
// The longhands among them, which a computed style lists (CSSOM 9, getComputedStyle()): those that are no shorthand,
// legacy alias or @page descriptor, as Chrome 156 lists them, in code-unit order (Chrome lists its -webkit- ones last)
const std::vector<std::string_view>& css_computed_longhands() {
    static const std::vector<std::string_view> longhands = [] {
        static const char* const notLonghands =
        "-webkit-align-content -webkit-align-items -webkit-align-self -webkit-animation -webkit-animation-delay "
        "-webkit-animation-direction -webkit-animation-duration -webkit-animation-fill-mode "
        "-webkit-animation-iteration-count -webkit-animation-name -webkit-animation-play-state "
        "-webkit-animation-timing-function -webkit-app-region -webkit-appearance -webkit-backface-visibility "
        "-webkit-background-clip -webkit-background-origin -webkit-background-size -webkit-border-after "
        "-webkit-border-after-color -webkit-border-after-style -webkit-border-after-width -webkit-border-before "
        "-webkit-border-before-color -webkit-border-before-style -webkit-border-before-width "
        "-webkit-border-bottom-left-radius -webkit-border-bottom-right-radius -webkit-border-end -webkit-border-end-color "
        "-webkit-border-end-style -webkit-border-end-width -webkit-border-radius -webkit-border-start "
        "-webkit-border-start-color -webkit-border-start-style -webkit-border-start-width -webkit-border-top-left-radius "
        "-webkit-border-top-right-radius -webkit-box-shadow -webkit-box-sizing -webkit-clip-path "
        "-webkit-column-break-after -webkit-column-break-before -webkit-column-break-inside -webkit-column-count "
        "-webkit-column-gap -webkit-column-rule -webkit-column-rule-color -webkit-column-rule-style "
        "-webkit-column-rule-width -webkit-column-span -webkit-column-width -webkit-columns -webkit-filter -webkit-flex "
        "-webkit-flex-basis -webkit-flex-direction -webkit-flex-flow -webkit-flex-grow -webkit-flex-shrink "
        "-webkit-flex-wrap -webkit-font-feature-settings -webkit-hyphenate-character -webkit-justify-content "
        "-webkit-logical-height -webkit-logical-width -webkit-margin-after -webkit-margin-before -webkit-margin-end "
        "-webkit-margin-start -webkit-mask -webkit-mask-clip -webkit-mask-composite -webkit-mask-image "
        "-webkit-mask-origin -webkit-mask-position -webkit-mask-repeat -webkit-mask-size -webkit-max-logical-height "
        "-webkit-max-logical-width -webkit-min-logical-height -webkit-min-logical-width -webkit-opacity -webkit-order "
        "-webkit-padding-after -webkit-padding-before -webkit-padding-end -webkit-padding-start -webkit-perspective "
        "-webkit-perspective-origin -webkit-perspective-origin-x -webkit-perspective-origin-y -webkit-print-color-adjust "
        "-webkit-shape-image-threshold -webkit-shape-margin -webkit-shape-outside -webkit-text-emphasis "
        "-webkit-text-emphasis-color -webkit-text-emphasis-position -webkit-text-emphasis-style -webkit-text-size-adjust "
        "-webkit-text-stroke -webkit-transform -webkit-transform-origin -webkit-transform-origin-x "
        "-webkit-transform-origin-y -webkit-transform-origin-z -webkit-transform-style -webkit-transition "
        "-webkit-transition-delay -webkit-transition-duration -webkit-transition-property "
        "-webkit-transition-timing-function -webkit-user-select all animation animation-range background "
        "background-position-x background-position-y border border-block border-block-color border-block-end "
        "border-block-start border-block-style border-block-width border-bottom border-color border-image border-inline "
        "border-inline-color border-inline-end border-inline-start border-inline-style border-inline-width border-left "
        "border-radius border-right border-spacing border-style border-top border-width column-rule column-rule-inset "
        "column-rule-inset-cap column-rule-inset-end column-rule-inset-junction column-rule-inset-start columns container "
        "corner-block-end-shape corner-block-start-shape corner-bottom-shape corner-inline-end-shape "
        "corner-inline-start-shape corner-left-shape corner-right-shape corner-shape corner-top-shape flex flex-flow font "
        "font-synthesis gap grid grid-area grid-column grid-column-gap grid-gap grid-row grid-row-gap grid-template inset "
        "inset-block inset-inline interest-delay list-style margin margin-block margin-inline marker mask offset outline "
        "overflow overscroll-behavior padding padding-block padding-inline page page-break-after page-break-before "
        "page-break-inside page-margin-safety page-orientation place-content place-items place-self position-try row-rule "
        "row-rule-inset row-rule-inset-cap row-rule-inset-end row-rule-inset-junction row-rule-inset-start rule "
        "rule-break rule-color rule-inset rule-inset-cap rule-inset-end rule-inset-junction rule-inset-start rule-style "
        "rule-visibility-items rule-width scroll-margin scroll-margin-block scroll-margin-inline scroll-padding "
        "scroll-padding-block scroll-padding-inline scroll-timeline size text-box text-emphasis text-wrap "
        "timeline-trigger timeline-trigger-activation-range timeline-trigger-active-range transition view-timeline "
        "white-space word-wrap ";
        std::string_view skip(notLonghands);
        std::vector<std::string_view> out;
        for (std::string_view p : supported_properties()) {
            bool listed = false;
            for (size_t i = 0; i < skip.size() && !listed;) {
                size_t end = skip.find(' ', i);
                listed = skip.substr(i, end - i) == p;
                i = end + 1;
            }
            if (!listed) out.push_back(p);
        }
        return out;
    }();
    return longhands;
}
std::vector<Decl> css_block(const std::vector<Decl>& written) {
    std::vector<Decl> block;
    auto put = [&](const std::string& prop, const std::string& val, bool important) {  // (parsing: a later one replaces)
        block.erase(std::remove_if(block.begin(), block.end(), [&](const Decl& d) { return d.prop == prop; }), block.end());
        block.push_back({prop, val, important});
    };
    for (const Decl& d : written) {
        bool custom = d.prop.rfind("--", 0) == 0;
        if (!custom && (!css_property_known(d.prop) || !css_value_valid(d.prop, d.val))) continue;
        std::string val = css_specified_value(d.prop, d.val);
        const Shorthand* s = custom ? nullptr : shorthandOf(d.prop);
        std::vector<std::string> longhands = s ? expandShorthand(*s, val) : std::vector<std::string>{};
        if (longhands.empty()) put(std::string(aliased_property(d.prop)), val, d.important);
        else
            for (size_t i = 0; i < longhands.size(); ++i) put(s->longhands[i], longhands[i], d.important);
    }
    return block;
}
bool css_block_set(std::vector<Decl>& block, const std::string& prop, const std::string& value, bool important) {
    bool custom = prop.rfind("--", 0) == 0;
    if (!custom && (!css_property_known(prop) || !css_value_valid(prop, value))) return false;
    std::string val = css_specified_value(prop, value);
    auto set = [&](const std::string& p, const std::string& v) {  // (CSSOM 6.7.4, set a CSS declaration: in place, else at the end)
        if (Decl* d = blockFind(block, p)) d->val = v, d->important = important;
        else block.push_back({p, v, important});
    };
    const Shorthand* s = custom ? nullptr : shorthandOf(prop);
    std::vector<std::string> longhands = s ? expandShorthand(*s, val) : std::vector<std::string>{};
    if (longhands.empty()) set(std::string(aliased_property(prop)), val);
    else
        for (size_t i = 0; i < longhands.size(); ++i) set(s->longhands[i], longhands[i]);
    return true;
}
void css_block_remove(std::vector<Decl>& block, const std::string& name) {
    std::string prop(aliased_property(name));
    const Shorthand* s = shorthandOf(prop);
    block.erase(std::remove_if(block.begin(), block.end(), [&](const Decl& d) {
        return d.prop == prop || (s && std::find(s->longhands.begin(), s->longhands.end(), d.prop) != s->longhands.end());
    }), block.end());
}
std::string css_block_value(const std::vector<Decl>& block, const std::string& name, bool* important) {
    std::string prop(aliased_property(name));
    std::vector<Decl>& b = const_cast<std::vector<Decl>&>(block);
    if (Decl* d = blockFind(b, prop)) {
        if (important) *important = d->important;
        return d->val;
    }
    const Shorthand* s = shorthandOf(prop);
    if (!s) return {};
    std::vector<std::string> v;
    int imp = -1;
    for (auto& l : s->longhands) {
        Decl* d = blockFind(b, l);
        if (!d || (imp >= 0 && imp != (int)d->important)) return {};
        imp = d->important;
        v.push_back(d->val);
    }
    if (important) *important = imp == 1;
    return composeShorthand(*s, v);
}
std::string css_block_text(const std::vector<Decl>& block) {
    std::vector<bool> done(block.size());
    std::string out;
    auto index = [&](const std::string& p) -> int {
        for (size_t i = 0; i < block.size(); ++i)
            if (block[i].prop == p) return (int)i;
        return -1;
    };
    for (size_t i = 0; i < block.size(); ++i) {
        if (done[i]) continue;
        const Decl& d = block[i];
        bool written = false;
        for (auto& s : shorthands()) {
            if (std::find(s.longhands.begin(), s.longhands.end(), d.prop) == s.longhands.end()) continue;
            std::vector<std::string> v;
            std::vector<int> at;
            for (auto& l : s.longhands) {
                int k = index(l);
                if (k < 0 || done[k] || block[k].important != d.important) break;
                at.push_back(k);
                v.push_back(block[k].val);
            }
            if (at.size() != s.longhands.size()) continue;
            std::string value = composeShorthand(s, v);
            if (value.empty()) continue;
            out += shorthandName(s) + ": " + value + (d.important ? " !important" : "") + "; ";
            for (int k : at) done[k] = true;
            written = true;
            break;
        }
        if (written) continue;
        out += d.prop + ": " + d.val + (d.important ? " !important" : "") + "; ";
        done[i] = true;
    }
    if (!out.empty()) out.pop_back();
    return out;
}

std::string css_specified_value(std::string_view prop, std::string_view value) {
    std::string raw(trim(value)), l = lower(raw);
    if (prop.substr(0, 2) == "--" || l.find("var(") != npos || l.find("env(") != npos) return raw;
    std::string text = withSimpleCalcs(tokensText(lower(prop), raw, valueTokens(raw)));
    std::string p = lower(prop);
    static const char* sides[] = {"margin", "padding", "inset", "border-width", "border-style", "border-color", "scroll-margin", "scroll-padding"};
    bool boxSides = false;
    for (const char* s : sides) boxSides |= p == s;
    if (boxSides && text.find(',') == npos) {  // (top, right, bottom, left, in as few as say the same)
        auto v = topLevelParts(text);
        if (v.size() >= 1 && v.size() <= 4) {
            std::string t = v[0], r = v.size() > 1 ? v[1] : t, b = v.size() > 2 ? v[2] : t, lft = v.size() > 3 ? v[3] : r;
            text = lft != r ? t + " " + r + " " + b + " " + lft : b != t ? t + " " + r + " " + b : r != t ? t + " " + r : t;
        }
    }
    if (p == "perspective-origin" || p == "-webkit-perspective-origin") {  // (both, the horizontal one first)
        auto v = topLevelParts(text);
        auto vertical = [](const std::string& t) { return t == "top" || t == "bottom"; };
        auto horizontal = [](const std::string& t) { return t == "left" || t == "right"; };
        if (v.size() == 1 && !in(v[0], {"inherit", "initial", "unset", "revert", "revert-layer"}))
            text = vertical(v[0]) ? "center " + v[0] : v[0] + " center";
        else if (v.size() == 2 && (vertical(v[0]) || horizontal(v[1])))
            text = v[1] + " " + v[0];
    }
    if (p == "flex") {  // (grow, shrink and basis: CSS Flexbox 7.1.1)
        auto v = topLevelParts(text);
        auto number = [](const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789.-+e") == npos; };
        if (v.size() == 1 && number(v[0])) text = v[0] + " 1 0%";
        else if (v.size() == 1 && !in(v[0], {"auto", "none", "inherit", "initial", "unset", "revert", "revert-layer"})) text = "1 1 " + v[0];
        else if (v.size() == 2 && number(v[0]) && number(v[1])) text = v[0] + " " + v[1] + " 0%";
        else if (v.size() == 2 && number(v[0])) text = v[0] + " 1 " + v[1];
        else if (text == "auto") text = "1 1 auto";
        else if (text == "none") text = "0 0 auto";
    }
    if ((p == "box-shadow" || p == "text-shadow") && text != "none") {  // (each: its colour first, inset last)
        auto items = commaItems(text);
        for (auto& item : items) {
            std::string colour, inset, lengths;
            for (auto& part : topLevelParts(item)) {
                if (part == "inset") inset = part;
                else if (lengthPart(part)) lengths += (lengths.empty() ? "" : " ") + part;
                else colour = part;
            }
            item = colour + (colour.empty() || lengths.empty() ? "" : " ") + lengths + (inset.empty() ? "" : " " + inset);
        }
        text = joinItems(items, ", ");
    }
    if (p == "transition-property" || p == "-webkit-transition-property") {  // (the names of properties in lower case, others as written)
        auto items = commaItems(text);
        for (auto& item : items)
            if (css_property_known(lower(item))) item = lower(item);
        text = joinItems(items, ", ");
    }
    if (p == "translate") {  // (a 0 z, then a 0 y, left out: CSS Transforms 2, 5)
        auto v = topLevelParts(text);
        if (v.size() == 3 && v[2] == "0px") v.pop_back();
        if (v.size() == 2 && v[1] == "0px") v.pop_back();
        text = joinItems(v, " ");
    }
    if (p == "scale") {  // (percentages as numbers; a z of 1, then a y as x, left out)
        auto v = topLevelParts(text);
        for (auto& part : v)
            if (part.size() > 1 && part.back() == '%' && lengthPart(part)) part = numberShort(std::strtod(part.c_str(), nullptr) / 100);
        if (v.size() == 3 && v[2] == "1") v.pop_back();
        if (v.size() == 2 && v[1] == v[0]) v.pop_back();
        text = joinItems(v, " ");
    }
    if (p == "rotate") {  // (the axis first: x or y for those axes, nothing for z, else three numbers)
        auto v = topLevelParts(text);
        auto isAngle = [](const std::string& part) {
            double rad;
            return angle_arg(part, rad, false);
        };
        if (v.size() >= 2 && isAngle(v[0]) && !isAngle(v[1])) std::rotate(v.begin(), v.begin() + 1, v.end());
        if (v.size() == 4 && v[3].find('(') == npos) {
            double a[3];
            bool numbers = true;
            for (int k = 0; k < 3; ++k) numbers = number_arg(v[k], a[k], false) && numbers;
            int axis = !numbers ? -1 : a[1] == 0 && a[2] == 0 && a[0] != 0 ? 0 : a[0] == 0 && a[2] == 0 && a[1] != 0 ? 1 : a[0] == 0 && a[1] == 0 && a[2] != 0 ? 2 : -1;
            if (axis >= 0) {
                std::string angle = v[3];
                if (a[axis] < 0) angle = angle[0] == '-' ? angle.substr(1) : "-" + angle;  // (about the axis the other way)
                v = axis == 2 ? std::vector<std::string>{angle} : std::vector<std::string>{axis == 0 ? "x" : "y", angle};
            }
        }
        if (v.size() == 2 && v[0] == "z") v.erase(v.begin());
        text = joinItems(v, " ");
    }
    if (p == "transition") {  // (each: what is not the initial value; all when that is all)
        auto items = commaItems(text);
        for (auto& item : items) {
            std::vector<std::string> kept;
            int times = 0;
            for (auto& part : topLevelParts(item)) {
                bool time = lengthPart(part) && (part.back() == 's');
                if (time && ++times == 2 && (part == "0s" || part == "0ms")) continue;  // (no delay)
                if (part == "all" || part == "ease" || part == "normal") continue;
                kept.push_back(part);
            }
            if (kept.size() == 1 && (kept[0] == "0s" || kept[0] == "0ms")) kept.clear();
            item = kept.empty() ? "all" : joinItems(kept, " ");
        }
        text = joinItems(items, ", ");
    }
    return text;
}

std::string computed_overflow(const Style& s, int axis) {
    auto scrolls = [](const std::string& v) { return v != "visible" && v != "clip"; };
    const std::string &mine = *style_keyword(s, axis ? "overflow-y" : "overflow-x"), &other = *style_keyword(s, axis ? "overflow-x" : "overflow-y");
    std::string v = mine == "overlay" ? "auto" : mine;
    if (!scrolls(mine) && scrolls(other)) return mine == "clip" ? "hidden" : "auto";
    return v;
}

namespace {
// What a value of a grammar this engine does not have computes to, as far as its tokens say (CSS Values 4, 5-7):
// lengths absolute, times in seconds and angles in degrees, and in a colour property the colours as rgb() (but
// currentcolor, which the element's colour gives when it is read). The rest stays as specified.
std::string computed_tokens(const std::string& text, float fs, bool colours) {
    auto toks = valueTokens(text);
    std::string out;
    size_t from = 0;  // (what comes before a token replaced is copied as it is)
    auto replace = [&](size_t start, size_t end, const std::string& with) {
        out += text.substr(from, start - from) + with;
        from = end;
    };
    for (size_t i = 0; i < toks.size(); ++i) {
        const ValueToken& t = toks[i];
        Len len;
        Color c;
        if (t.kind == ValueToken::Dimension) {
            std::string token = text.substr(t.start, t.end - t.start);
            double rad;
            if (t.unit == "s" || t.unit == "ms") replace(t.start, t.end, number_text(t.unit == "ms" ? t.number / 1000 : t.number) + "s");
            else if (parse_angle(token, rad)) replace(t.start, t.end, number_text(rad * 180 / 3.14159265358979323846) + "deg");
            else if (parse_len(token, fs, len, false) && len.u == Len::Px) replace(t.start, t.end, number_text(len.v) + "px");
        } else if (t.kind == ValueToken::Function) {
            size_t k = i + 1;  // (just after its closing parenthesis)
            for (int open = 1; k < toks.size() && open; ++k)
                if (toks[k].kind == ValueToken::Function) ++open;
                else if (toks[k].kind == ValueToken::Close) --open;
            size_t end = toks[k - 1].end;
            std::string whole = text.substr(t.start, end - t.start), name = lower(t.text);
            if (is_math_function(name) && parse_len(whole, fs, len, false) && len.u == Len::Px) replace(t.start, end, number_text(len.v) + "px");
            else if (colours && parse_color(whole, c)) replace(t.start, end, color_text(c));
            else if (name != "path" && name != "url") continue;  // (its arguments computed one by one)
            i = k - 1;
        } else if (colours && t.kind == ValueToken::Ident && lower(t.text) != "currentcolor" && parse_color(t.text, c))
            replace(t.start, t.end, color_text(c));
    }
    return out + text.substr(from);
}
// counter-reset, counter-set and counter-increment (CSS Lists 3, 4): none, or counter names each maybe with an
// integer, computed with the integer always (`dflt` when there is none); counter-reset names reversed counters too,
// whose number is worked out where they are used
bool counters_compute(const std::string& text, bool reset, int dflt, std::string& out) {
    auto T = tokens(text);
    if (T.size() == 1 && T[0] == "none") {
        out = T[0];
        return true;
    }
    out.clear();
    for (size_t i = 0; i < T.size(); ++i) {
        std::string item = T[i], name = item, n;
        bool reversed = reset && istarts(item, "reversed(") && item.back() == ')';
        if (reversed) name = std::string(trim(std::string_view(item).substr(9, item.size() - 10)));
        if (!type_compute(SyntaxPart{"custom-ident"}, name, 16, n) || name == "none") return false;
        float v;
        std::string_view unit;
        if (i + 1 < T.size() && parse_num(T[i + 1], v, unit) && unit.empty() && T[i + 1].find_first_of(".eE") == npos) {
            item += " " + number_text(v);
            ++i;
        } else if (!reversed)
            item += " " + std::to_string(dflt);
        out += (out.empty() ? "" : " ") + item;
    }
    return !T.empty();
}

bool kept_compute(const KeptValue& k, std::string_view value, float fs, std::string& out) {
    std::string_view name = k.name;
    std::string text = css_specified_value(name, value);
    if (!k.grammar) {
        // (the grid's are checked by the parsers that lay grids out, as written: 2.0 is no <integer>)
        GridTemplate grid;
        GridLine line;
        if (name == "grid-template-columns" || name == "grid-template-rows" ? !parse_track_list(value, fs, grid.cols)
            : name == "grid-template-areas"                                 ? !parse_areas(value, grid)
            : name == "grid-auto-columns" || name == "grid-auto-rows"      ? !parse_auto_tracks(value, fs, grid.autoCols)
            : istarts(name, "grid-row-") || istarts(name, "grid-column-")  ? !parse_grid_line(value, line)
                                                                            : false)
            return false;
        out = computed_tokens(text, fs, name.size() > 6 && name.substr(name.size() - 6) == "-color");
        return true;
    }
    if (k.grammar == std::string_view("<counters>")) return counters_compute(text, name == "counter-reset", name == "counter-increment", out);
    if (!grammar_compute(k.grammar, text, fs, out)) return false;
    if (name == "font-stretch") {  // (CSS Fonts 4, 2.3: the keywords as percentages)
        static const char* const widths[][2] = {{"ultra-condensed", "50%"}, {"extra-condensed", "62.5%"}, {"condensed", "75%"},
                                                {"semi-condensed", "87.5%"}, {"normal", "100%"}, {"semi-expanded", "112.5%"},
                                                {"expanded", "125%"}, {"extra-expanded", "150%"}, {"ultra-expanded", "200%"}};
        for (auto& w : widths)
            if (out == w[0]) out = w[1];
    } else if (istarts(name, "corner-")) {  // (CSS Borders 4, 5.4: as superellipse(), its parameter a number or ±infinity)
        static const char* const shapes[][2] = {{"round", "1"}, {"squircle", "2"}, {"square", "infinity"}, {"bevel", "0"},
                                                {"scoop", "-1"}, {"notch", "-infinity"}};
        std::string parameter;
        for (auto& s : shapes)
            if (out == s[0]) parameter = s[1];
        if (parameter.empty()) {
            parameter = lower(trim(std::string_view(out).substr(13, out.size() - 14)));
            float v;
            std::string_view unit;
            if (parameter != "infinity" && parameter != "-infinity") {
                if (!parse_num(parameter, v, unit) || !unit.empty()) return false;
                parameter = number_text(v);
            }
        }
        out = "superellipse(" + parameter + ")";
    } else if (name == "zoom") {  // (CSS Viewport 1: a number; normal is 1)
        float v;
        std::string_view unit;
        if (out == "normal") out = "1";
        else if (parse_num(out, v, unit) && unit == "%") out = number_text(v / 100);
    }
    return true;
}
}  // namespace

void inherit_style(Style& s, const Style& parent) { inherit(s, parent); }

const std::string* style_keyword(const Style& s, std::string_view prop) {
    const KeptKeyword* k = kept_keyword(prop);
    const KeptValue* kv = k ? nullptr : kept_value(prop);
    if (!k && !kv) return nullptr;
    const auto& slot = (k ? k->inherited : kv->inherited) ? s.inheritedKw : s.ownKw;
    if (slot) {
        auto it = slot->find(prop);
        if (it != slot->end()) return &it->second;
    }
    // (strings of the initial values, made once: pages are styled on more than one thread)
    static const auto initials = [] {
        std::unordered_map<std::string_view, std::string> m;
        for (const KeptKeyword& w : kKeptKeywords) m[w.name] = w.initial;
        for (const KeptValue& v : kKeptValues) m[v.name] = v.initial;
        return m;
    }();
    return &initials.at(k ? k->name : kv->name);
}

std::vector<std::vector<std::string>> subgrid_names(const GridTrackList& L, size_t lines) {
    std::vector<std::vector<std::string>> out(L.names.begin(), L.names.begin() + (L.autoAt >= 0 ? L.autoAt : (int)L.names.size()));
    if (L.autoAt >= 0) {
        size_t fixed = L.names.size(), each = L.autoNames.size();
        for (size_t r = 0; fixed + (r + 1) * each <= lines; ++r) out.insert(out.end(), L.autoNames.begin(), L.autoNames.end());
        out.insert(out.end(), L.names.begin() + L.autoAt, L.names.end());
    }
    if (out.size() > lines) out.resize(lines);
    return out;
}

std::unique_ptr<Style> pseudo_style_without_rules(const Style& parent, uint8_t kind) {
    auto s = std::make_unique<Style>();
    inherit(*s, parent);
    s->alpha = parent.alpha;
    s->display = kind == 4 ? Display::Block : kind == 5 ? Display::InlineBlock : Display::Inline;
    if (kind == 8) {  // (::selection: what its rules gave, kept on the element)
        if (parent.selColor.a >= 0) s->color = parent.selColor;
        if (parent.selBg.a >= 0) s->bg = parent.selBg;
    }
    return s;
}

}  // namespace tb
