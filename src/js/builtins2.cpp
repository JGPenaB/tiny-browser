// Standard library, part 2: String, JSON, Promise, Date, iterators, generators, Map/Set and friends.
#include <windows.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "builtins.h"
#include "icu_bridge.h"
#include "regex.h"

namespace tb::js {

static void needFn2(Vm& vm, Value f) {
    if (!vm.isCallable(f)) vm.throwError(Err::TypeError, vm.callSite(f) + u" is not a function");
}
static double clampIndex(Vm& vm, Value v, double len, double def) {  // negative values count from the end
    if (v.isUndef()) return def;
    double d = vm.toInteger(v);
    if (d < 0) return std::max(0.0, d + len);
    return std::min(d, len);
}
static double clamp0(double d, double len) { return d < 0 ? 0 : d > len ? len : d; }

// ---------------------------------------------------------------------------- String
static JSString* thisStr(CallInfo& ci, const char* method) {
    Value t = ci.thisv;
    if (t.isString()) return t.asString();
    if (t.isNullish()) ci.vm.throwError(Err::TypeError, "String.prototype.%s called on null or undefined", method);
    if (t.isObject() && t.asObject()->cls == Cls::String) return ((JSPrimitive*)t.asObject())->prim.asString();
    return ci.vm.toString(t);
}

// The first steps shared by match, matchAll, replace, replaceAll, search and split: `this` must not be undefined
// or null, and an object argument may take over the whole operation through one of the well-known symbols.
static void requireCoercible(CallInfo& ci, const char* method) {
    if (ci.thisv.isNullish()) ci.vm.throwError(Err::TypeError, "String.prototype.%s called on null or undefined", method);
}
static bool patternMethod(CallInfo& ci, Value pattern, Symbol* sym, Value second, int argc, Value& out) {
    Vm& vm = ci.vm;
    if (!pattern.isObject()) return false;
    Value m = vm.get(pattern, PropKey::of(sym));
    if (m.isNullish()) return false;
    if (!vm.isCallable(m)) vm.throwError(Err::TypeError, vm.callSite(m) + u" is not a function");
    Value args[2] = {ci.thisv, second};
    out = vm.call(m, pattern, args, argc);
    return true;
}
// RegExpCreate(pattern, flags), then the method the symbol names on the new object
static Value viaNewRegExp(Vm& vm, Value pattern, const char* flags, Symbol* sym, JSString* s) {
    Value args[2] = {pattern.isUndef() ? pattern : V(vm.toString(pattern)), vm.strv(flags)};
    Value rx = vm.construct(vm.regexpCtor, args, 2, vm.regexpCtor);
    if (regexpIsPristine(vm, rx)) {
        if (sym == vm.symMatch) return regexpMatch(vm, rx, s);
        if (sym == vm.symSearch) return regexpSearch(vm, rx, s);
    }
    Value arg = V(s);
    return vm.call(vm.get(rx, PropKey::of(sym)), rx, &arg, 1);
}
// replaceAll and matchAll refuse a regular expression that is not global
static void requireGlobal(Vm& vm, Value pattern, const char* method) {
    if (!isRegExpLike(vm, pattern)) return;
    Value flags = vm.get(pattern, "flags");
    if (flags.isNullish()) vm.throwError(Err::TypeError, "The flags of the regular expression are %s", flags.isNull() ? "null" : "undefined");
    if (vm.toStr16(flags).find(u'g') == std::u16string::npos) vm.throwError(Err::TypeError, "%s must be called with a global RegExp", method);
}

JSFN(stringCtor) {
    Vm& vm = ci.vm;
    Value v = ci.arg(0);
    JSString* s;
    if (ci.argc == 0) s = vm.a.empty;
    else if (v.isSymbol() && !ci.isConstruct()) s = vm.str(u"Symbol(" + (((Symbol*)v.asCell())->desc ? ((Symbol*)v.asCell())->desc->s : std::u16string()) + u")");
    else s = vm.toString(v);
    return ci.isConstruct() ? wrapPrimitive(ci, V(s), Cls::String, vm.stringProto) : V(s);
}
JSFN(strToString) {  // toString and valueOf: only for strings and String objects (ThisStringValue)
    Value t = ci.thisv;
    if (t.isString()) return t;
    if (t.isObject() && t.asObject()->cls == Cls::String) return ((JSPrimitive*)t.asObject())->prim;
    ci.vm.throwError(Err::TypeError, "String.prototype.%s requires that 'this' be a String", ci.callee->name ? utf16to8(ci.callee->name->s).c_str() : "toString");
}
JSFN(strCharAt) {
    JSString* s = thisStr(ci, "charAt");
    double i = ci.vm.toInteger(ci.arg(0));
    if (i < 0 || i >= (double)s->s.size()) return V(ci.vm.a.empty);
    return ci.vm.strv(std::u16string(1, s->s[(size_t)i]));
}
JSFN(strCharCodeAt) {
    JSString* s = thisStr(ci, "charCodeAt");
    double i = ci.vm.toInteger(ci.arg(0));
    if (i < 0 || i >= (double)s->s.size()) return Value::dbl(NAN);
    return Value::i32(s->s[(size_t)i]);
}
JSFN(strCodePointAt) {
    JSString* s = thisStr(ci, "codePointAt");
    double d = ci.vm.toInteger(ci.arg(0));
    if (d < 0 || d >= (double)s->s.size()) return Value::undef();
    size_t i = (size_t)d;
    char16_t c = s->s[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s->s.size() && s->s[i + 1] >= 0xDC00 && s->s[i + 1] <= 0xDFFF)
        return Value::i32(0x10000 + ((c - 0xD800) << 10) + (s->s[i + 1] - 0xDC00));
    return Value::i32(c);
}
// isWellFormed and toWellFormed (22.1.3.10, 22.1.3.31): whether the string has a lone surrogate, and the string with
// each one replaced by U+FFFD
static bool loneSurrogateAt(const std::u16string& s, size_t& i) {  // (i steps over a pair)
    char16_t c = s[i];
    if (c >= 0xD800 && c <= 0xDBFF) {
        if (i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            ++i;
            return false;
        }
        return true;
    }
    return c >= 0xDC00 && c <= 0xDFFF;
}
JSFN(strIsWellFormed) {
    const std::u16string& s = thisStr(ci, "isWellFormed")->s;
    for (size_t i = 0; i < s.size(); ++i)
        if (loneSurrogateAt(s, i)) return Value::boolean(false);
    return Value::boolean(true);
}
JSFN(strToWellFormed) {
    JSString* str = thisStr(ci, "toWellFormed");
    const std::u16string& s = str->s;
    std::u16string out;
    size_t from = 0;
    for (size_t i = 0; i < s.size(); ++i)
        if (size_t at = i; loneSurrogateAt(s, i)) {
            out.append(s, from, at - from);
            out += u'\uFFFD';
            from = at + 1;
        }
    if (from == 0) return V(str);
    out.append(s, from, std::u16string::npos);
    return ci.vm.strv(std::move(out));
}
JSFN(strAt) {
    JSString* s = thisStr(ci, "at");
    double len = (double)s->s.size(), i = ci.vm.toInteger(ci.arg(0));
    if (i < 0) i += len;
    if (i < 0 || i >= len) return Value::undef();
    return ci.vm.strv(std::u16string(1, s->s[(size_t)i]));
}
JSFN(strIndexOf) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "indexOf");
    JSString* pat = vm.toString(ci.arg(0));
    double from = clamp0(vm.toInteger(ci.arg(1)), (double)s->s.size());
    size_t r = s->s.find(pat->s, (size_t)from);
    return r == std::u16string::npos ? Value::i32(-1) : Value::num((double)r);
}
JSFN(strLastIndexOf) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "lastIndexOf");
    JSString* pat = vm.toString(ci.arg(0));
    double n = vm.toNumber(ci.arg(1));
    size_t from = std::isnan(n) ? std::u16string::npos : (size_t)clamp0(std::trunc(n), (double)s->s.size());
    size_t r = s->s.rfind(pat->s, from);
    return r == std::u16string::npos ? Value::i32(-1) : Value::num((double)r);
}
JSFN(strIncludes) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "includes");
    if (isRegExpLike(vm, ci.arg(0))) vm.throwError(Err::TypeError, "First argument to String.prototype.includes must not be a regular expression");
    JSString* pat = vm.toString(ci.arg(0));
    double from = clamp0(vm.toInteger(ci.arg(1)), (double)s->s.size());
    return Value::boolean(s->s.find(pat->s, (size_t)from) != std::u16string::npos);
}
JSFN(strStartsWith) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "startsWith");
    if (isRegExpLike(vm, ci.arg(0))) vm.throwError(Err::TypeError, "First argument to String.prototype.startsWith must not be a regular expression");
    JSString* pat = vm.toString(ci.arg(0));
    size_t pos = (size_t)clamp0(vm.toInteger(ci.arg(1)), (double)s->s.size());
    return Value::boolean(pos + pat->s.size() <= s->s.size() && s->s.compare(pos, pat->s.size(), pat->s) == 0);
}
JSFN(strEndsWith) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "endsWith");
    if (isRegExpLike(vm, ci.arg(0))) vm.throwError(Err::TypeError, "First argument to String.prototype.endsWith must not be a regular expression");
    JSString* pat = vm.toString(ci.arg(0));
    size_t end = ci.arg(1).isUndef() ? s->s.size() : (size_t)clamp0(vm.toInteger(ci.arg(1)), (double)s->s.size());
    if (pat->s.size() > end) return Value::boolean(false);
    return Value::boolean(s->s.compare(end - pat->s.size(), pat->s.size(), pat->s) == 0);
}
JSFN(strSlice) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "slice");
    double len = (double)s->s.size();
    size_t a = (size_t)clampIndex(vm, ci.arg(0), len, 0), b = (size_t)clampIndex(vm, ci.arg(1), len, len);
    if (a >= b) return V(vm.a.empty);
    if (a == 0 && b == s->s.size()) return V(s);
    return vm.strv(s->s.substr(a, b - a));
}
JSFN(strSubstring) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "substring");
    double len = (double)s->s.size();
    size_t a = (size_t)clamp0(vm.toInteger(ci.arg(0)), len), b = ci.arg(1).isUndef() ? (size_t)len : (size_t)clamp0(vm.toInteger(ci.arg(1)), len);
    if (a > b) std::swap(a, b);
    return vm.strv(s->s.substr(a, b - a));
}
JSFN(strSubstr) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "substr");
    double len = (double)s->s.size(), start = vm.toInteger(ci.arg(0));
    if (start < 0) start = std::max(0.0, len + start);
    start = std::min(start, len);
    double count = ci.arg(1).isUndef() ? len - start : clamp0(vm.toInteger(ci.arg(1)), len - start);
    return vm.strv(s->s.substr((size_t)start, (size_t)count));
}
// String.prototype.toUpperCase and toLowerCase (22.1.3.28, 22.1.3.30): Unicode Default Case Conversion, which is what
// ICU's root locale does, with the mappings that change the length (german sharp s to SS) and the final sigma
static Value caseMap(CallInfo& ci, bool upper, const char* name) {
    JSString* s = thisStr(ci, name);
    const std::u16string& in = s->s;
    bool ascii = true, changes = false;
    for (char16_t c : in) {
        if (c > 127) {
            ascii = false;
            break;
        }
        if (upper ? (c >= 'a' && c <= 'z') : (c >= 'A' && c <= 'Z')) changes = true;
    }
    if (ascii) {
        if (!changes) return V(s);
        std::u16string out = in;
        for (auto& c : out) {
            if (upper && c >= 'a' && c <= 'z') c -= 32;
            else if (!upper && c >= 'A' && c <= 'Z') c += 32;
        }
        return ci.vm.strv(std::move(out));
    }
    std::u16string out;
    if (!icuChangeCase(in, "", upper, out)) ci.vm.throwError(Err::Error, "the case mapping failed");
    return ci.vm.strv(std::move(out));
}
JSFN(strToLowerCase) { return caseMap(ci, false, "toLowerCase"); }
JSFN(strToUpperCase) { return caseMap(ci, true, "toUpperCase"); }
static Value trimImpl(CallInfo& ci, int mode, const char* name) {  // 1 start, 2 end, 3 both
    JSString* s = thisStr(ci, name);
    size_t a = 0, b = s->s.size();
    if (mode & 1)
        while (a < b && isJsSpace(s->s[a])) ++a;
    if (mode & 2)
        while (b > a && isJsSpace(s->s[b - 1])) --b;
    if (a == 0 && b == s->s.size()) return V(s);
    return ci.vm.strv(s->s.substr(a, b - a));
}
JSFN(strTrim) { return trimImpl(ci, 3, "trim"); }
JSFN(strTrimStart) { return trimImpl(ci, 1, "trimStart"); }
JSFN(strTrimEnd) { return trimImpl(ci, 2, "trimEnd"); }
static Value padImpl(CallInfo& ci, bool atStart, const char* name) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, name);
    double target = vm.toInteger(ci.arg(0));
    std::u16string fill = ci.arg(1).isUndef() ? std::u16string(u" ") : vm.toStr16(ci.arg(1));
    if (target <= (double)s->s.size() || fill.empty()) return V(s);
    if (target > 268435456.0) vm.throwError(Err::RangeError, "Invalid string length");
    size_t need = (size_t)target - s->s.size();
    std::u16string pad;
    while (pad.size() < need) pad += fill;
    pad.resize(need);
    return vm.strv(atStart ? pad + s->s : s->s + pad);
}
JSFN(strPadStart) { return padImpl(ci, true, "padStart"); }
JSFN(strPadEnd) { return padImpl(ci, false, "padEnd"); }
JSFN(strRepeat) {
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "repeat");
    double n = vm.toInteger(ci.arg(0));
    if (n < 0 || !std::isfinite(n)) vm.throwError(Err::RangeError, "Invalid count value");
    if (n * (double)s->s.size() > 268435456.0) vm.throwError(Err::RangeError, "Invalid string length");
    std::u16string out;
    out.reserve((size_t)n * s->s.size());
    for (size_t i = 0; i < (size_t)n; ++i) out += s->s;
    return vm.strv(std::move(out));
}
JSFN(strConcat) {
    Vm& vm = ci.vm;
    std::u16string out = thisStr(ci, "concat")->s;
    for (int i = 0; i < ci.argc; ++i) out += vm.toStr16(ci.args[i]);
    return vm.strv(std::move(out));
}
JSFN(strSplit) {
    Vm& vm = ci.vm;
    requireCoercible(ci, "split");
    Value sep = ci.arg(0), viaSymbol;
    if (isRegExp(sep) && regexpIsPristine(vm, sep)) {
        JSString* subject = thisStr(ci, "split");
        return regexpSplit(vm, sep, subject, ci.arg(1).isUndef() ? 0xFFFFFFFFu : vm.toUint32(ci.arg(1)));
    }
    if (patternMethod(ci, sep, vm.symSplit, ci.arg(1), 2, viaSymbol)) return viaSymbol;
    JSString* s = thisStr(ci, "split");
    uint32_t limit = ci.arg(1).isUndef() ? 0xFFFFFFFFu : vm.toUint32(ci.arg(1));
    std::u16string d = vm.toStr16(sep);  // 22.1.3.23 step 6: before the limit is looked at
    JSArray* out = vm.newArray();
    if (limit == 0) return V(out);
    if (sep.isUndef()) {
        out->elems.push_back(V(s));
        return V(out);
    }
    const std::u16string& str = s->s;
    if (d.empty()) {
        for (size_t i = 0; i < str.size() && out->elems.size() < limit; ++i) out->elems.push_back(vm.strv(std::u16string(1, str[i])));
        return V(out);
    }
    size_t from = 0;
    for (;;) {
        size_t p = str.find(d, from);
        if (p == std::u16string::npos) break;
        out->elems.push_back(vm.strv(str.substr(from, p - from)));
        if (out->elems.size() >= limit) return V(out);
        from = p + d.size();
    }
    out->elems.push_back(vm.strv(str.substr(from)));
    return V(out);
}

std::u16string expandReplacement(const std::u16string& tpl, const std::u16string& subject, size_t mStart, size_t mEnd,
                                 const std::vector<int>* caps, const std::vector<std::pair<std::u16string, int>>* names) {
    std::u16string out;
    size_t ngroups = caps ? caps->size() / 2 : 1;
    auto group = [&](size_t g) {
        int s = (*caps)[g * 2], e = (*caps)[g * 2 + 1];
        if (s >= 0 && e >= s) out.append(subject, (size_t)s, (size_t)(e - s));
    };
    for (size_t i = 0; i < tpl.size(); ++i) {
        char16_t c = tpl[i];
        if (c != '$' || i + 1 >= tpl.size()) {
            out += c;
            continue;
        }
        char16_t n = tpl[i + 1];
        if (n == '$') {
            out += u'$';
            ++i;
        } else if (n == '&') {
            out.append(subject, mStart, mEnd - mStart);
            ++i;
        } else if (n == '`') {
            out.append(subject, 0, mStart);
            ++i;
        } else if (n == '\'') {
            out.append(subject, mEnd, std::u16string::npos);
            ++i;
        } else if (n >= '0' && n <= '9') {
            size_t g = n - '0', used = 1;
            if (i + 2 < tpl.size() && tpl[i + 2] >= '0' && tpl[i + 2] <= '9') {
                size_t g2 = g * 10 + (tpl[i + 2] - '0');
                if (g2 >= 1 && g2 < ngroups) {
                    g = g2;
                    used = 2;
                }
            }
            if (g >= 1 && g < ngroups) {
                group(g);
                i += used;
            } else
                out += c;
        } else if (n == '<' && names && !names->empty()) {
            size_t close = tpl.find(u'>', i + 2);
            if (close == std::u16string::npos) {
                out += c;
                continue;
            }
            std::u16string name = tpl.substr(i + 2, close - i - 2);
            for (auto& p : *names)
                if (p.first == name) group((size_t)p.second);
            i = close;
        } else
            out += c;
    }
    return out;
}

static Value replaceImpl(CallInfo& ci, bool all) {
    Vm& vm = ci.vm;
    requireCoercible(ci, all ? "replaceAll" : "replace");
    Value pat = ci.arg(0), rep = ci.arg(1), viaSymbol;
    if (isRegExp(pat) && regexpIsPristine(vm, pat)) {
        if (all) requireGlobal(vm, pat, "replaceAll");
        return regexpReplace(vm, pat, thisStr(ci, "replace"), rep, all);
    }
    if (pat.isObject()) {
        if (all) requireGlobal(vm, pat, "replaceAll");
        if (patternMethod(ci, pat, vm.symReplace, rep, 2, viaSymbol)) return viaSymbol;
    }
    JSString* str = thisStr(ci, all ? "replaceAll" : "replace");
    std::u16string pattern = vm.toStr16(pat);
    bool fn = vm.isCallable(rep);
    std::u16string repl = fn ? std::u16string() : vm.toStr16(rep);
    const std::u16string& s = str->s;
    std::u16string out;
    auto emit = [&](size_t pos) {
        if (fn) {
            Value args[3] = {vm.strv(pattern), Value::num((double)pos), V(str)};
            out += vm.toStr16(vm.call(rep, Value::undef(), args, 3));
        } else
            out += expandReplacement(repl, s, pos, pos + pattern.size(), nullptr, nullptr);
    };
    if (pattern.empty()) {
        emit(0);
        if (!all) return vm.strv(out + s);
        for (size_t i = 0; i < s.size(); ++i) {
            out += s[i];
            emit(i + 1);
        }
        return vm.strv(std::move(out));
    }
    size_t from = 0;
    for (;;) {
        size_t p = s.find(pattern, from);
        if (p == std::u16string::npos) break;
        out.append(s, from, p - from);
        emit(p);
        from = p + pattern.size();
        if (!all) break;
    }
    if (from == 0) return V(str);
    out.append(s, from, std::u16string::npos);
    return vm.strv(std::move(out));
}
JSFN(strReplace) { return replaceImpl(ci, false); }
JSFN(strReplaceAll) { return replaceImpl(ci, true); }

JSFN(strMatch) {
    Vm& vm = ci.vm;
    requireCoercible(ci, "match");
    Value rx = ci.arg(0), viaSymbol;
    if (isRegExp(rx) && regexpIsPristine(vm, rx)) return regexpMatch(vm, rx, thisStr(ci, "match"));
    if (patternMethod(ci, rx, vm.symMatch, Value::undef(), 1, viaSymbol)) return viaSymbol;
    return viaNewRegExp(vm, rx, "", vm.symMatch, thisStr(ci, "match"));
}
JSFN(strMatchAll) {
    Vm& vm = ci.vm;
    requireCoercible(ci, "matchAll");
    Value rx = ci.arg(0), viaSymbol;
    if (rx.isObject()) {
        requireGlobal(vm, rx, "String.prototype.matchAll");
        if (patternMethod(ci, rx, vm.symMatchAll, Value::undef(), 1, viaSymbol)) return viaSymbol;
    }
    return viaNewRegExp(vm, rx, "g", vm.symMatchAll, thisStr(ci, "matchAll"));
}
JSFN(strSearch) {
    Vm& vm = ci.vm;
    requireCoercible(ci, "search");
    Value rx = ci.arg(0), viaSymbol;
    if (isRegExp(rx) && regexpIsPristine(vm, rx)) return regexpSearch(vm, rx, thisStr(ci, "search"));
    if (patternMethod(ci, rx, vm.symSearch, Value::undef(), 1, viaSymbol)) return viaSymbol;
    return viaNewRegExp(vm, rx, "", vm.symSearch, thisStr(ci, "search"));
}
JSFN(strLocaleCompare) {  // ECMA-402 20.1.1: through Intl.Collator
    JSString* s = thisStr(ci, "localeCompare");
    JSString* o = ci.vm.toString(ci.arg(0));
    return callIntl(ci.vm, "localeCompare", {V(s), V(o), ci.arg(1), ci.arg(2)});
}
JSFN(strToLocaleLowerCase) { return callIntl(ci.vm, "changeCase", {V(thisStr(ci, "toLocaleLowerCase")), ci.arg(0), Value::boolean(false)}); }  // 20.1.2
JSFN(strToLocaleUpperCase) { return callIntl(ci.vm, "changeCase", {V(thisStr(ci, "toLocaleUpperCase")), ci.arg(0), Value::boolean(true)}); }  // 20.1.3
JSFN(strNormalize) {  // 22.1.3.15, with the operating system's normalization tables
    Vm& vm = ci.vm;
    JSString* s = thisStr(ci, "normalize");
    NORM_FORM form = NormalizationC;
    if (!ci.arg(0).isUndef()) {
        const std::u16string& f = vm.toStr16(ci.arg(0));
        if (f == u"NFC") form = NormalizationC;
        else if (f == u"NFD") form = NormalizationD;
        else if (f == u"NFKC") form = NormalizationKC;
        else if (f == u"NFKD") form = NormalizationKD;
        else vm.throwError(Err::RangeError, "The normalization form should be one of NFC, NFD, NFKC, NFKD");
    }
    if (s->s.empty()) return V(s);
    bool ascii = true;
    for (char16_t c : s->s)
        if (c >= 128) {
            ascii = false;
            break;
        }
    if (ascii) return V(s);
    std::u16string out;
    int guess = NormalizeString(form, (LPCWSTR)s->s.data(), (int)s->s.size(), nullptr, 0);
    for (int tries = 0; tries < 4 && guess > 0; ++tries) {
        out.resize((size_t)guess);
        int n = NormalizeString(form, (LPCWSTR)s->s.data(), (int)s->s.size(), (LPWSTR)out.data(), guess);
        if (n > 0) {
            out.resize((size_t)n);
            return vm.strv(std::move(out));
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        guess = -n;
    }
    return V(s);  // text the system cannot normalise (a lone surrogate) is returned as it is
}
JSFN(strIterator) { return V(ci.vm.newIter(Cls::StringIter, V(thisStr(ci, "[Symbol.iterator]")), 0)); }
JSFN(strFromCharCode) {
    std::u16string out;
    for (int i = 0; i < ci.argc; ++i) out += (char16_t)(ci.vm.toUint32(ci.args[i]) & 0xFFFF);
    return ci.vm.strv(std::move(out));
}
JSFN(strFromCodePoint) {
    Vm& vm = ci.vm;
    std::u16string out;
    for (int i = 0; i < ci.argc; ++i) {
        double d = vm.toNumber(ci.args[i]);
        if (!(d >= 0 && d <= 0x10FFFF) || d != std::floor(d)) vm.throwError(Err::RangeError, "Invalid code point");
        uint32_t cp = (uint32_t)d;
        if (cp < 0x10000) {
            out += (char16_t)cp;
        } else {
            cp -= 0x10000;
            out += (char16_t)(0xD800 + (cp >> 10));
            out += (char16_t)(0xDC00 + (cp & 0x3FF));
        }
    }
    return vm.strv(std::move(out));
}
JSFN(strRaw) {
    Vm& vm = ci.vm;
    Value raw = vm.get(ci.arg(0), vm.a.raw);
    uint32_t n = vm.lengthOf(raw);
    std::u16string out;
    for (uint32_t i = 0; i < n; ++i) {
        out += vm.toStr16(vm.get(raw, PropKey::index(i)));
        if (i + 1 < n && (int)i + 1 < ci.argc) out += vm.toStr16(ci.args[i + 1]);
    }
    return vm.strv(std::move(out));
}

void setupString(Vm& vm) {
    JSNative* c = makeCtor(vm, "String", stringCtor, 1, vm.stringProto);
    vm.defFn(c, "fromCharCode", strFromCharCode, 1);
    vm.defFn(c, "fromCodePoint", strFromCodePoint, 1);
    vm.defFn(c, "raw", strRaw, 1);
    struct {
        const char* name;
        NativeFn fn;
        int len;
    } fns[] = {
        {"toString", strToString, 0}, {"valueOf", strToString, 0}, {"charAt", strCharAt, 1}, {"charCodeAt", strCharCodeAt, 1},
        {"codePointAt", strCodePointAt, 1}, {"at", strAt, 1}, {"indexOf", strIndexOf, 1}, {"lastIndexOf", strLastIndexOf, 1},
        {"includes", strIncludes, 1}, {"startsWith", strStartsWith, 1}, {"endsWith", strEndsWith, 1}, {"slice", strSlice, 2},
        {"substring", strSubstring, 2}, {"substr", strSubstr, 2}, {"toLowerCase", strToLowerCase, 0},
        {"toUpperCase", strToUpperCase, 0}, {"toLocaleLowerCase", strToLocaleLowerCase, 0}, {"toLocaleUpperCase", strToLocaleUpperCase, 0},
        {"trim", strTrim, 0}, {"trimStart", strTrimStart, 0}, {"trimEnd", strTrimEnd, 0}, {"padStart", strPadStart, 1}, {"padEnd", strPadEnd, 1}, {"repeat", strRepeat, 1},
        {"concat", strConcat, 1}, {"split", strSplit, 2}, {"replace", strReplace, 2}, {"replaceAll", strReplaceAll, 2},
        {"match", strMatch, 1}, {"matchAll", strMatchAll, 1}, {"search", strSearch, 1}, {"localeCompare", strLocaleCompare, 1},
        {"normalize", strNormalize, 0}, {"isWellFormed", strIsWellFormed, 0}, {"toWellFormed", strToWellFormed, 0},
    };
    for (auto& f : fns) vm.defFn(vm.stringProto, f.name, f.fn, f.len);
    // B.2.2.15 and B.2.2.16: trimLeft and trimRight are the very functions trimStart and trimEnd
    vm.def(vm.stringProto, "trimLeft", vm.get(V(vm.stringProto), "trimStart"));
    vm.def(vm.stringProto, "trimRight", vm.get(V(vm.stringProto), "trimEnd"));
    defSym(vm, vm.stringProto, vm.symIterator, strIterator, "[Symbol.iterator]", 0);
}

// ---------------------------------------------------------------------------- JSON
// What JSON.parse made of one value of the text: the value, where it stood, and the same for what it contains
// (the JSON Parse Record of the JSON.parse source text access proposal).
struct JsonRecord {
    Value value;
    size_t start = 0, end = 0;
    std::vector<JsonRecord> elements;
    std::vector<std::pair<PropKey, JsonRecord>> entries;
};
struct JsonParser {
    Vm& vm;
    const std::u16string& s;
    size_t i = 0;
    int depth = 0;
    std::vector<Value>* keep = nullptr;  // every recorded value, so that none is collected while its record is in use
    // The SyntaxErrors are worded as V8 words them (ECMA-262 leaves the text to implementations): what was expected,
    // at a position counted in UTF-16 code units, with its line (\n, \r and \r\n end one) and column
    [[noreturn]] void fail(const char* what) {
        int line = 1;
        size_t lineStart = 0;
        for (size_t k = 0; k < i; ++k) {
            if (s[k] != '\n' && s[k] != '\r') continue;
            if (s[k] == '\r' && k + 1 < i && s[k + 1] == '\n') ++k;
            ++line;
            lineStart = k + 1;
        }
        vm.throwError(Err::SyntaxError, "%s at position %d (line %d column %d)", what, (int)i, line, (int)(i - lineStart + 1));
    }
    // A character that cannot be where it is: the end of the text, a number or a string by name, anything else quoted
    // with the text around it (the whole text when it is shorter than 21, else up to ten characters on each side)
    [[noreturn]] void unexpected() {
        if (i >= s.size()) vm.throwError(Err::SyntaxError, "Unexpected end of JSON input");
        char16_t c = s[i];
        if (c == '-' || (c >= '0' && c <= '9')) fail("Unexpected number in JSON");
        if (c == '"') fail("Unexpected string in JSON");
        for (std::u16string_view special : {u"[object Object]", u"undefined", u"Infinity", u"NaN"})  // what JSON.parse of {}, undefined, ... reads
            if (s == special) vm.throwError(Err::SyntaxError, u"\"" + s + u"\" is not valid JSON");
        const size_t around = 10, n = s.size();
        std::u16string msg = u"Unexpected token '";
        msg += c;
        msg += u"', ";
        if (n < 2 * around + 1) msg += u"\"" + s + u"\"";
        else if (i < around) msg += u"\"" + s.substr(0, i + around) + u"\"...";
        else if (i < n - around) msg += u"...\"" + s.substr(i - around, 2 * around) + u"\"...";
        else msg += u"...\"" + s.substr(i - around) + u"\"";
        vm.throwError(Err::SyntaxError, msg + u" is not valid JSON");
    }
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    void literal(std::u16string_view word) {
        for (char16_t c : word) {
            if (i >= s.size() || s[i] != c) unexpected();
            ++i;
        }
    }
    std::u16string string() {
        ++i;
        std::u16string out;
        for (;;) {
            if (i >= s.size()) fail("Unterminated string in JSON");
            char16_t c = s[i];
            if (c == '"') {
                ++i;
                break;
            }
            if (c < 0x20) fail("Bad control character in string literal in JSON");
            ++i;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size()) unexpected();
            char16_t e = s[i++];
            switch (e) {
                case '"':
                case '\\':
                case '/': out += e; break;
                case 'b': out += u'\b'; break;
                case 'f': out += u'\f'; break;
                case 'n': out += u'\n'; break;
                case 'r': out += u'\r'; break;
                case 't': out += u'\t'; break;
                case 'u': {
                    unsigned v = 0;
                    for (int k = 0; k < 4; ++k) {
                        char16_t h = i < s.size() ? s[i] : 0;
                        int d = h >= '0' && h <= '9' ? h - '0' : (h | 0x20) >= 'a' && (h | 0x20) <= 'f' ? (h | 0x20) - 'a' + 10 : -1;
                        if (d < 0) fail("Bad Unicode escape in JSON");
                        v = v * 16 + d;
                        ++i;
                    }
                    out += (char16_t)v;
                    break;
                }
                default:
                    --i;
                    fail("Bad escaped character in JSON");
            }
        }
        return out;
    }
    Value number() {
        size_t st = i;
        auto digit = [&] { return i < s.size() && s[i] >= '0' && s[i] <= '9'; };
        if (s[i] == '-') {
            ++i;
            if (!digit()) fail("No number after minus sign in JSON");
        }
        if (s[i] == '0') {
            ++i;
            if (digit()) unexpected();  // a leading zero
        } else {
            while (digit()) ++i;
        }
        if (i < s.size() && s[i] == '.') {
            ++i;
            if (!digit()) fail("Unterminated fractional number in JSON");
            while (digit()) ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (!digit()) fail("Exponent part is missing a number in JSON");
            while (digit()) ++i;
        }
        if (i - st < 10) {  // short integers skip strtod
            bool neg = s[st] == '-', plain = true;
            int32_t v = 0;
            for (size_t k = st + (neg ? 1 : 0); k < i; ++k) {
                if (s[k] < '0' || s[k] > '9') {
                    plain = false;
                    break;
                }
                v = v * 10 + (s[k] - '0');
            }
            if (plain && !(neg && v == 0)) return Value::i32(neg ? -v : v);
        }
        std::string t;
        for (size_t k = st; k < i; ++k) t += (char)s[k];
        return Value::num(strtod(t.c_str(), nullptr));
    }
    Value value(JsonRecord* rec = nullptr) {
        ws();
        if (i >= s.size()) unexpected();
        size_t st = i;
        Value v = scan(rec);
        if (rec) {
            rec->value = v;
            rec->start = st;
            rec->end = i;
            if (keep) keep->push_back(v);
        }
        return v;
    }
    Value scan(JsonRecord* rec) {
        char16_t c = s[i];
        if (c == '{') return object(rec);
        if (c == '[') return array(rec);
        if (c == '"') return vm.strv(string());
        if (c == '-' || (c >= '0' && c <= '9')) return number();
        if (c == 't') {
            literal(u"true");
            return Value::boolean(true);
        }
        if (c == 'f') {
            literal(u"false");
            return Value::boolean(false);
        }
        if (c == 'n') {
            literal(u"null");
            return Value::null();
        }
        unexpected();
    }
    Value array(JsonRecord* rec) {
        if (++depth > 1200) vm.throwError(Err::RangeError, "JSON nesting is too deep");
        ++i;
        JSArray* a = vm.newArray();
        ws();
        if (i < s.size() && s[i] == ']') {
            ++i;
        } else {
            for (;;) {
                JsonRecord* child = nullptr;
                if (rec) {
                    rec->elements.emplace_back();
                    child = &rec->elements.back();
                }
                a->elems.push_back(value(child));
                ws();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    break;
                }
                fail("Expected ',' or ']' after array element in JSON");
            }
        }
        --depth;
        return V(a);
    }
    Value object(JsonRecord* rec) {
        if (++depth > 1200) vm.throwError(Err::RangeError, "JSON nesting is too deep");
        ++i;
        JSObject* o = vm.newObject();
        ws();
        if (i < s.size() && s[i] == '}') {
            ++i;
        } else {
            for (bool first = true;; first = false) {
                ws();
                if (i >= s.size() || s[i] != '"') fail(first ? "Expected property name or '}' in JSON" : "Expected double-quoted property name in JSON");
                std::u16string key = string();
                ws();
                if (i >= s.size() || s[i] != ':') fail("Expected ':' after property name in JSON");
                ++i;
                PropKey pk = vm.toKey(V(vm.atom(std::u16string_view(key))));
                JsonRecord* child = nullptr;
                if (rec) {  // the last of several entries with one name is the one that counts
                    for (auto& e : rec->entries)
                        if (e.first == pk) child = &e.second;
                    if (child) *child = JsonRecord{};
                    else {
                        rec->entries.emplace_back(pk, JsonRecord{});
                        child = &rec->entries.back().second;
                    }
                }
                Value v = value(child);
                vm.defineOwn(o, pk, v, PF_ALL);
                ws();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    ++i;
                    break;
                }
                fail("Expected ',' or '}' after property value in JSON");
            }
        }
        --depth;
        return V(o);
    }
};

static Value internalize(Vm& vm, Value holder, PropKey key, Value reviver, const JsonRecord* rec, const std::u16string& text) {
    Value val = vm.get(holder, key);
    JSObject* context = vm.newObject();
    Value contextValue = V(context);
    if (rec && !vm.sameValue(rec->value, val)) rec = nullptr;  // something changed it since it was parsed
    if (rec && !val.isObject()) context->add(PropKey::of(vm.atom("source")), vm.strv(text.substr(rec->start, rec->end - rec->start)), PF_ALL);
    if (val.isObject()) {
        JSObject* o = val.asObject();
        if (vm.isArray(val)) {
            uint32_t len = vm.lengthOf(val);
            for (uint32_t n = 0; n < len; ++n) {
                PropKey k = PropKey::index(n);
                Value nv = internalize(vm, val, k, reviver, rec && n < rec->elements.size() ? &rec->elements[n] : nullptr, text);
                if (nv.isUndef()) vm.del(o, k);
                else vm.defineElement(o, k, nv, PF_ALL);
            }
        } else {
            std::vector<PropKey> all, keys;
            vm.ownKeys(o, all, true, false, false);
            for (PropKey k : all) {
                Prop own{};
                if (vm.getOwn(o, k, own) && (own.flags & PF_E)) keys.push_back(k);
            }
            for (PropKey k : keys) {
                const JsonRecord* entry = nullptr;
                if (rec)
                    for (auto& e : rec->entries)
                        if (e.first == k) entry = &e.second;
                Value nv = internalize(vm, val, k, reviver, entry, text);
                if (nv.isUndef()) vm.del(o, k);
                else vm.defineElement(o, k, nv, PF_ALL);
            }
        }
    }
    Value args[3] = {vm.keyToValue(key), val, contextValue};
    return vm.call(reviver, holder, args, 3);
}
JSFN(jsonParse) {
    Vm& vm = ci.vm;
    JSString* text = vm.toString(ci.arg(0));
    Value textValue = V(text);
    JsonParser p{vm, text->s};
    if (!vm.isCallable(ci.arg(1))) {
        Value v = p.value();
        p.ws();
        if (p.i < text->s.size()) p.fail("Unexpected non-whitespace character after JSON");
        return v;
    }
    std::vector<Value> keep;
    RootScope rs(vm, keep);
    keep.push_back(textValue);
    p.keep = &keep;
    JsonRecord root;
    Value v = p.value(&root);
    p.ws();
    if (p.i < text->s.size()) p.fail("Unexpected non-whitespace character after JSON");
    JSObject* holder = vm.newObject();
    Value holderValue = V(holder);
    holder->add(PropKey::of(vm.a.empty), v, PF_ALL);
    return internalize(vm, holderValue, PropKey::of(vm.a.empty), ci.arg(1), &root, text->s);
}
// JSON.rawJSON and JSON.isRawJSON (the JSON.parse source text access proposal)
JSFN(jsonRawJSON) {
    Vm& vm = ci.vm;
    JSString* text = vm.toString(ci.arg(0));
    Value textValue = V(text);
    const std::u16string& s = text->s;
    auto blank = [](char16_t c) { return c == 9 || c == 10 || c == 13 || c == 32; };
    if (s.empty() || blank(s.front()) || blank(s.back())) vm.throwError(Err::SyntaxError, "Invalid value for JSON.rawJSON");
    if (s.front() == '{' || s.front() == '[') vm.throwError(Err::SyntaxError, "JSON.rawJSON cannot hold an object or an array");
    JsonParser p{vm, s};
    p.value();
    if (p.i < s.size()) p.fail("Unexpected non-whitespace character after JSON");
    JSObject* o = vm.newObject(nullptr, Cls::RawJSON);
    Value keep = V(o);
    o->add(PropKey::of(vm.atom("rawJSON")), textValue, PF_ALL);
    vm.setIntegrity(o, true);
    return keep;
}
JSFN(jsonIsRawJSON) { return Value::boolean(ci.arg(0).isObject() && ci.arg(0).asObject()->cls == Cls::RawJSON); }

struct JsonWriter {
    Vm& vm;
    std::u16string out, gap;
    Value replacer;
    bool hasList = false;
    std::vector<PropKey> list;
    std::vector<JSObject*> stack;
    void quote(const std::u16string& s) {
        out += u'"';
        for (size_t i = 0; i < s.size(); ++i) {
            char16_t c = s[i];
            switch (c) {
                case '"': out += u"\\\""; break;
                case '\\': out += u"\\\\"; break;
                case '\b': out += u"\\b"; break;
                case '\f': out += u"\\f"; break;
                case '\n': out += u"\\n"; break;
                case '\r': out += u"\\r"; break;
                case '\t': out += u"\\t"; break;
                default: {
                    bool loneHigh = c >= 0xD800 && c <= 0xDBFF && !(i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF);
                    bool loneLow = c >= 0xDC00 && c <= 0xDFFF && !(i > 0 && s[i - 1] >= 0xD800 && s[i - 1] <= 0xDBFF);
                    if (c < 0x20 || loneHigh || loneLow) {
                        char b[8];
                        snprintf(b, sizeof b, "\\u%04x", (unsigned)c);
                        for (char* p = b; *p; ++p) out += (char16_t)*p;
                    } else
                        out += c;
                }
            }
        }
        out += u'"';
    }
    bool write(Value holder, PropKey key, Value v, const std::u16string& indent) {
        if (v.isObject() || v.isBigInt()) {
            Value tj = vm.get(v, vm.a.toJSON);
            if (vm.isCallable(tj)) {
                Value k = vm.keyToValue(key);
                v = vm.call(tj, v, &k, 1);
            }
        }
        if (!replacer.isUndef()) {
            Value args[2] = {vm.keyToValue(key), v};
            v = vm.call(replacer, holder, args, 2);
        }
        if (v.isObject()) {
            JSObject* o = v.asObject();
            if (o->cls == Cls::RawJSON) {
                out += vm.toStr16(vm.get(v, "rawJSON"));
                return true;
            }
            if (o->cls == Cls::Number) v = Value::num(vm.toNumber(v));
            else if (o->cls == Cls::String) v = V(vm.toString(v));
            else if (o->cls == Cls::Boolean || o->cls == Cls::BigInt) v = ((JSPrimitive*)o)->prim;
        }
        if (v.isBigInt()) vm.throwError(Err::TypeError, "Do not know how to serialize a BigInt");
        if (v.isNull()) {
            out += u"null";
            return true;
        }
        if (v.isBool()) {
            out += v.isTrue() ? u"true" : u"false";
            return true;
        }
        if (v.isNumber()) {
            double d = v.number();
            out += std::isfinite(d) ? vm.numberToString(d)->s : std::u16string(u"null");
            return true;
        }
        if (v.isString()) {
            quote(v.asString()->s);
            return true;
        }
        if (!v.isObject() || vm.isCallable(v)) return false;
        JSObject* o = v.asObject();
        for (JSObject* seen : stack)
            if (seen == o) vm.throwError(Err::TypeError, "Converting circular structure to JSON");
        if (stack.size() > 1200) vm.throwError(Err::RangeError, "JSON nesting is too deep");
        stack.push_back(o);
        std::u16string inner = indent + gap;
        if (vm.isArray(v)) {
            uint32_t n = vm.lengthOf(v);
            out += u'[';
            for (uint32_t i = 0; i < n; ++i) {
                if (i) out += u',';
                if (!gap.empty()) {
                    out += u'\n';
                    out += inner;
                }
                if (!write(v, PropKey::index(i), vm.get(v, PropKey::index(i)), inner)) out += u"null";
            }
            if (n && !gap.empty()) {
                out += u'\n';
                out += indent;
            }
            out += u']';
        } else {
            std::vector<PropKey> keys;
            if (hasList) keys = list;
            else vm.ownKeys(o, keys, true, false, true);
            out += u'{';
            bool any = false;
            for (PropKey k : keys) {
                Value pv = vm.getObj(o, k, v);
                size_t mark = out.size();
                if (any) out += u',';
                if (!gap.empty()) {
                    out += u'\n';
                    out += inner;
                }
                quote(vm.toStr16(vm.keyToValue(k)));
                out += gap.empty() ? u":" : u": ";
                if (write(v, k, pv, inner)) any = true;
                else out.resize(mark);
            }
            if (any && !gap.empty()) {
                out += u'\n';
                out += indent;
            }
            out += u'}';
        }
        stack.pop_back();
        return true;
    }
};
JSFN(jsonStringify) {
    Vm& vm = ci.vm;
    JsonWriter w{vm};
    Value rep = ci.arg(1), space = ci.arg(2);
    if (vm.isCallable(rep)) {
        w.replacer = rep;
    } else if (rep.isObject() && vm.isArray(rep)) {
        w.hasList = true;
        uint32_t len = vm.lengthOf(rep);
        for (uint32_t n = 0; n < len; ++n) {
            Value e = vm.get(rep, PropKey::index(n));
            bool wrapped = e.isObject() && (e.asObject()->cls == Cls::Number || e.asObject()->cls == Cls::String);
            if (!e.isString() && !e.isNumber() && !wrapped) continue;
            PropKey k = vm.toKey(V(vm.toString(e)));
            if (std::find(w.list.begin(), w.list.end(), k) == w.list.end()) w.list.push_back(k);
        }
    }
    if (space.isObject() && space.asObject()->cls == Cls::Number) space = Value::num(vm.toNumber(space));
    else if (space.isObject() && space.asObject()->cls == Cls::String) space = V(vm.toString(space));
    if (space.isNumber()) w.gap.assign((size_t)std::min(10.0, std::max(0.0, std::trunc(space.number()))), u' ');
    else if (space.isString()) w.gap = space.asString()->s.substr(0, 10);
    JSObject* holder = vm.newObject();
    holder->add(PropKey::of(vm.a.empty), ci.arg(0), PF_ALL);
    if (!w.write(V(holder), PropKey::of(vm.a.empty), ci.arg(0), std::u16string())) return Value::undef();
    return vm.strv(std::move(w.out));
}
void setupJSON(Vm& vm) {
    JSObject* json = vm.newObject();
    vm.def(vm.global, "JSON", V(json));
    vm.defFn(json, "parse", jsonParse, 2);
    vm.defFn(json, "stringify", jsonStringify, 3);
    vm.defFn(json, "rawJSON", jsonRawJSON, 1);
    vm.defFn(json, "isRawJSON", jsonIsRawJSON, 1);
    vm.defineOwn(json, PropKey::of(vm.symToStringTag), vm.strv("JSON"), PF_C);
}

// ---------------------------------------------------------------------------- Promise
static JSPromise* thisPromise(CallInfo& ci, const char* method) {
    if (!ci.thisv.isObject() || ci.thisv.asObject()->cls != Cls::Promise)
        ci.vm.throwError(Err::TypeError, "Method Promise.prototype.%s called on incompatible receiver", method);
    return (JSPromise*)ci.thisv.asObject();
}
JSFN(promiseCtorFn) {
    Vm& vm = ci.vm;
    if (!ci.isConstruct()) vm.throwError(Err::TypeError, "Promise constructor cannot be invoked without 'new'");
    Value ex = ci.arg(0);
    if (!vm.isCallable(ex)) vm.throwError(Err::TypeError, "Promise resolver %s is not a function", utf16to8(vm.inspect(ex, 0)).c_str());
    JSPromise* p = vm.newPromise();
    p->proto = vm.protoFromNewTarget(ci.newTarget, vm.promiseProto);
    Value fns[2];
    makeResolvingFunctions(vm, p, fns);
    try {
        vm.call(ex, Value::undef(), fns, 2);
    } catch (JSThrow&) {
        Value e = vm.pending;
        vm.pending = Value::undef();
        vm.call(fns[1], Value::undef(), &e, 1);
    }
    return V(p);
}
JSFN(promiseThenFn) {  // 27.2.5.4
    Vm& vm = ci.vm;
    JSPromise* p = thisPromise(ci, "then");
    Value ctor = vm.speciesConstructor(p, vm.promiseCtor);
    if (ctor == vm.promiseCtor) return V(vm.promiseThen(p, ci.arg(0), ci.arg(1), true));
    Vm::PromiseCapability cap = vm.newPromiseCapability(ctor);
    vm.promiseThenWith(p, ci.arg(0), ci.arg(1), cap.resolve, cap.reject);
    return cap.promise;
}
JSFN(promiseCatchFn) {
    Value args[2] = {Value::undef(), ci.arg(0)};
    return ci.vm.invoke(ci.thisv, "then", args, 2);
}
JSFN(promiseResolveFn) {
    if (!ci.thisv.isObject()) ci.vm.throwError(Err::TypeError, "Promise.resolve called on a non-object");
    return ci.vm.promiseResolveWith(ci.thisv, ci.arg(0));
}
JSFN(promiseRejectFn) {
    Vm::PromiseCapability cap = ci.vm.newPromiseCapability(ci.thisv);
    Value r = ci.arg(0);
    ci.vm.call(cap.reject, Value::undef(), &r, 1);
    return cap.promise;
}
JSFN(promiseWithResolvers) {
    Vm& vm = ci.vm;
    Vm::PromiseCapability cap = vm.newPromiseCapability(ci.thisv);
    JSObject* o = vm.newObject();
    vm.def(o, "promise", cap.promise, PF_ALL);
    vm.def(o, "resolve", cap.resolve, PF_ALL);
    vm.def(o, "reject", cap.reject, PF_ALL);
    return V(o);
}
JSFN(promiseSpecies) { return ci.thisv; }

// all, allSettled, any, race and finally are written in JavaScript (builtins_js.h).
void setupPromise(Vm& vm) {
    vm.promiseProto = vm.newObject();
    JSNative* c = makeCtor(vm, "Promise", promiseCtorFn, 1, vm.promiseProto);
    vm.promiseCtor = V(c);
    vm.defFn(vm.promiseProto, "then", promiseThenFn, 2);
    vm.defFn(vm.promiseProto, "catch", promiseCatchFn, 1);
    vm.defineOwn(vm.promiseProto, PropKey::of(vm.symToStringTag), vm.strv("Promise"), PF_C);
    vm.defFn(c, "resolve", promiseResolveFn, 1);
    vm.defFn(c, "reject", promiseRejectFn, 1);
    vm.defFn(c, "withResolvers", promiseWithResolvers, 0);
    vm.defineAccessor(c, PropKey::of(vm.symSpecies), V(vm.newNative(promiseSpecies, "get [Symbol.species]", 0)), Value::undef(), PF_C);
}

// ---------------------------------------------------------------------------- Date
static const double kMsPerDay = 86400000.0;
static const char* kDayNames[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* kMonthNames[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static double daysFromCivil(double y, int m, int d) {  // m: 1..12
    y -= m <= 2;
    double era = std::floor(y / 400);
    double yoe = y - era * 400;
    double doy = std::floor((153.0 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1;
    double doe = yoe * 365 + std::floor(yoe / 4) - std::floor(yoe / 100) + doy;
    return era * 146097 + doe - 719468;
}
static void civilFromDays(double z, double& y, int& m, int& d) {
    z += 719468;
    double era = std::floor(z / 146097);
    double doe = z - era * 146097;
    double yoe = std::floor((doe - std::floor(doe / 1460) + std::floor(doe / 36524) - std::floor(doe / 146096)) / 365);
    y = yoe + era * 400;
    double doy = doe - (365 * yoe + std::floor(yoe / 4) - std::floor(yoe / 100));
    double mp = std::floor((5 * doy + 2) / 153);
    d = (int)(doy - std::floor((153 * mp + 2) / 5) + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y += 1;
}
struct DateParts {
    double year;
    int month, day, hour, min, sec, ms, wday;  // month: 0..11
};
static DateParts partsOf(double t) {
    DateParts p{};
    double days = std::floor(t / kMsPerDay), rem = t - days * kMsPerDay;
    int m = 1;
    civilFromDays(days, p.year, m, p.day);
    p.month = m - 1;
    p.hour = (int)(rem / 3600000);
    rem -= p.hour * 3600000.0;
    p.min = (int)(rem / 60000);
    rem -= p.min * 60000.0;
    p.sec = (int)(rem / 1000);
    p.ms = (int)(rem - p.sec * 1000.0);
    double wd = std::fmod(days + 4, 7);
    if (wd < 0) wd += 7;
    p.wday = (int)wd;
    return p;
}
static double makeTime(double y, double mon, double day, double h, double mi, double s, double ms) {
    if (!std::isfinite(y) || !std::isfinite(mon) || !std::isfinite(day) || !std::isfinite(h) || !std::isfinite(mi) || !std::isfinite(s) || !std::isfinite(ms)) return NAN;
    y = std::trunc(y), mon = std::trunc(mon), day = std::trunc(day), h = std::trunc(h), mi = std::trunc(mi), s = std::trunc(s), ms = std::trunc(ms);
    double ym = y + std::floor(mon / 12);
    int mn = (int)(mon - std::floor(mon / 12) * 12);
    if (std::fabs(ym) > 400000) return NAN;
    return (daysFromCivil(ym, mn + 1, 1) + (day - 1)) * kMsPerDay + h * 3600000.0 + mi * 60000.0 + s * 1000.0 + ms;
}
static double timeClip(double t) {
    if (!std::isfinite(t) || std::fabs(t) > 8.64e15) return NAN;
    return std::trunc(t) + 0.0;
}
static double nowMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t v = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (double)((v - 116444736000000000ull) / 10000);
}
// Milliseconds to add to a UTC time to get local wall-clock time.
static double localOffset(double utcMs) {
    double ticks = (utcMs + 11644473600000.0) * 10000.0;
    if (std::isfinite(utcMs) && ticks > 0 && ticks < 9.0e18) {
        uint64_t v = (uint64_t)ticks;
        FILETIME ft{(DWORD)v, (DWORD)(v >> 32)}, lf;
        SYSTEMTIME utc, loc;
        if (FileTimeToSystemTime(&ft, &utc) && SystemTimeToTzSpecificLocalTime(nullptr, &utc, &loc) && SystemTimeToFileTime(&loc, &lf)) {
            uint64_t lv = ((uint64_t)lf.dwHighDateTime << 32) | lf.dwLowDateTime;
            return std::round(((double)(int64_t)(lv - v)) / 600000000.0) * 60000.0;
        }
    }
    TIME_ZONE_INFORMATION tz;
    GetTimeZoneInformation(&tz);
    return -(double)tz.Bias * 60000.0;
}
static double localToUtc(double local) {
    if (!std::isfinite(local)) return NAN;
    double guess = local - localOffset(local);
    return local - localOffset(guess);
}

static std::string formatDate(double t, int kind) {  // 0 toString, 1 date, 2 time, 3 ISO, 4 UTC, 5 locale date, 6 locale time, 7 locale
    if (std::isnan(t)) return "Invalid Date";
    char buf[128];
    if (kind == 3 || kind == 4) {
        DateParts p = partsOf(t);
        if (kind == 4) {
            snprintf(buf, sizeof buf, "%s, %02d %s %s%04d %02d:%02d:%02d GMT", kDayNames[p.wday], p.day, kMonthNames[p.month], p.year < 0 ? "-" : "", (int)std::fabs(p.year), p.hour, p.min, p.sec);
        } else if (p.year >= 0 && p.year <= 9999) {
            snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", (int)p.year, p.month + 1, p.day, p.hour, p.min, p.sec, p.ms);
        } else {
            snprintf(buf, sizeof buf, "%c%06d-%02d-%02dT%02d:%02d:%02d.%03dZ", p.year < 0 ? '-' : '+', (int)std::fabs(p.year), p.month + 1, p.day, p.hour, p.min, p.sec, p.ms);
        }
        return buf;
    }
    double off = localOffset(t);
    DateParts p = partsOf(t + off);
    int om = (int)(std::fabs(off) / 60000);
    char zone[16];
    snprintf(zone, sizeof zone, "GMT%c%02d%02d", off < 0 ? '-' : '+', om / 60, om % 60);
    int h12 = p.hour % 12 == 0 ? 12 : p.hour % 12;
    switch (kind) {
        case 1: snprintf(buf, sizeof buf, "%s %s %02d %s%04d", kDayNames[p.wday], kMonthNames[p.month], p.day, p.year < 0 ? "-" : "", (int)std::fabs(p.year)); break;
        case 2: snprintf(buf, sizeof buf, "%02d:%02d:%02d %s", p.hour, p.min, p.sec, zone); break;
        case 5: snprintf(buf, sizeof buf, "%d/%d/%d", p.month + 1, p.day, (int)p.year); break;
        case 6: snprintf(buf, sizeof buf, "%d:%02d:%02d %s", h12, p.min, p.sec, p.hour < 12 ? "AM" : "PM"); break;
        case 7: snprintf(buf, sizeof buf, "%d/%d/%d, %d:%02d:%02d %s", p.month + 1, p.day, (int)p.year, h12, p.min, p.sec, p.hour < 12 ? "AM" : "PM"); break;
        default:
            snprintf(buf, sizeof buf, "%s %s %02d %s%04d %02d:%02d:%02d %s", kDayNames[p.wday], kMonthNames[p.month], p.day, p.year < 0 ? "-" : "", (int)std::fabs(p.year), p.hour,
                     p.min, p.sec, zone);
    }
    return buf;
}

// Date.parse (21.4.3.2). A string in the Date Time String Format (21.4.1.32) is read as that format has it. Any other
// string is left to each implementation; these are read by the rules Chrome's parser has, since pages pass it whatever
// Chrome takes: "2024/01/15", "Jan 15, 2024 10:00 PM", "Thu, 15 Jan 2024 10:00:00 GMT+0100 (CET)", "2024-01-15 10:00" ...
// The string is cut into numbers, words, symbols and spaces; text in parentheses is skipped.
namespace {
enum class DateWord { Garbage, Month, AmPm, Zone, TimeSeparator };
struct DateToken {
    enum Kind { End, Invalid, Number, Symbol, Word, Space, Other } kind = End;
    int value = 0;   // a number's value (of its first nine significant digits); a month, hour offset or zone offset
    int length = 0;  // the digits of a number, the characters of a word
    char16_t symbol = 0;
    DateWord word = DateWord::Garbage;
    bool is(char16_t c) const { return kind == Symbol && symbol == c; }
    bool sign() const { return is('+') || is('-'); }
    bool digits(int n) const { return kind == Number && length == n; }
    bool z() const { return kind == Word && word == DateWord::Zone && length == 1; }
};
class DateScanner {
public:
    explicit DateScanner(const std::u16string& text) : s(text.substr(0, text.find(u'\0'))) { ahead = scan(); }  // a NUL ends the string
    const DateToken& peek() const { return ahead; }
    DateToken next() {
        DateToken t = ahead;
        ahead = scan();
        return t;
    }
    bool skip(char16_t c) {
        if (!ahead.is(c)) return false;
        next();
        return true;
    }

private:
    std::u16string s;
    size_t i = 0;
    DateToken ahead;
    static bool isDigit(char16_t c) { return c >= '0' && c <= '9'; }
    // A word runs on through any character from 'A' up but white space; U+2028 and U+2029 are in words, as in Chrome.
    static bool wordChar(char16_t c) { return c >= 'A' && (c == 0x2028 || c == 0x2029 || !isJsSpace(c)); }
    DateToken scan() {
        DateToken t;
        if (i >= s.size()) return t;
        char16_t c = s[i];
        size_t start = i;
        if (isDigit(c)) {
            while (i < s.size() && s[i] == '0') ++i;
            for (int significant = 0; i < s.size() && isDigit(s[i]); ++i)
                if (significant++ < 9) t.value = t.value * 10 + (s[i] - '0');
            t.kind = DateToken::Number;
            t.length = (int)(i - start);
        } else if (c == ':' || c == '-' || c == '+' || c == '.' || c == ')') {
            ++i;
            t.kind = DateToken::Symbol;
            t.symbol = c;
        } else if (wordChar(c)) {
            char prefix[4] = {};
            while (i < s.size() && wordChar(s[i])) {
                if (i - start < 3) prefix[i - start] = s[i] < 128 ? (char)(s[i] | 0x20) : '\x7f';
                ++i;
            }
            t.kind = DateToken::Word;
            t.length = (int)(i - start);
            static const struct {
                const char* name;
                DateWord word;
                int value;
            } words[] = {{"jan", DateWord::Month, 1}, {"feb", DateWord::Month, 2}, {"mar", DateWord::Month, 3}, {"apr", DateWord::Month, 4},
                         {"may", DateWord::Month, 5}, {"jun", DateWord::Month, 6}, {"jul", DateWord::Month, 7}, {"aug", DateWord::Month, 8},
                         {"sep", DateWord::Month, 9}, {"oct", DateWord::Month, 10}, {"nov", DateWord::Month, 11}, {"dec", DateWord::Month, 12},
                         {"am", DateWord::AmPm, 0}, {"pm", DateWord::AmPm, 12}, {"ut", DateWord::Zone, 0}, {"utc", DateWord::Zone, 0},
                         {"z", DateWord::Zone, 0}, {"gmt", DateWord::Zone, 0}, {"cdt", DateWord::Zone, -5}, {"cst", DateWord::Zone, -6},
                         {"edt", DateWord::Zone, -4}, {"est", DateWord::Zone, -5}, {"mdt", DateWord::Zone, -6}, {"mst", DateWord::Zone, -7},
                         {"pdt", DateWord::Zone, -7}, {"pst", DateWord::Zone, -8}, {"t", DateWord::TimeSeparator, 0}};
            for (auto& w : words)  // by their first three letters; a month may be spelled out ("March", "Sept"), the others not
                if (strcmp(prefix, w.name) == 0) {
                    if (t.length <= 3 || w.word == DateWord::Month) t.word = w.word, t.value = w.value;
                    break;
                }
        } else if (isJsSpace(c)) {
            while (i < s.size() && isJsSpace(s[i]) && !wordChar(s[i])) ++i;
            t.kind = DateToken::Space;
        } else {
            if (c == '(')
                for (int depth = 0; i < s.size();) {
                    depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
                    ++i;
                    if (depth <= 0) break;
                }
            else
                ++i;
            t.kind = DateToken::Other;
        }
        return t;
    }
};
bool dateIsDay(int n) { return n >= 1 && n <= 31; }
bool dateIsMonth(int n) { return n >= 1 && n <= 12; }
int dateMilliseconds(const DateToken& t) {  // the first three digits of a fraction
    int v = t.value, length = std::min(t.length, 9);
    if (length == 1) return v * 100;
    if (length == 2) return v * 10;
    for (; length > 3; --length) v /= 10;
    return v;
}
struct DateFields {  // what has been read: up to three numbers of the date, a month by name, up to four of the time, the zone
    int day[3] = {}, dayCount = 0, namedMonth = 0;
    bool isoDate = false;
    int time[4] = {}, timeCount = 0, hourOffset = -1;
    int zoneSign = 0, zoneHour = -1, zoneMinute = -1;  // zoneSign 0: no zone was given

    bool addDay(int n) { return dayCount < 3 ? (day[dayCount++] = n, true) : false; }
    bool addTime(int n) { return timeCount < 4 ? (time[timeCount++] = n, true) : false; }
    void addLastTime(int n) {
        if (addTime(n))
            while (timeCount < 4) time[timeCount++] = 0;
    }
    bool timeExpects(int n) const { return (timeCount == 1 || timeCount == 2) ? n <= 59 : timeCount == 3 && n <= 999; }
    void setZone(int hours) {
        zoneSign = hours < 0 ? -1 : 1;
        zoneHour = std::abs(hours);
        zoneMinute = 0;
    }
    bool zoneExpectsMinute(int n) const { return zoneHour >= 0 && zoneMinute < 0 && n <= 59; }
    bool zoneIsUtc() const { return zoneHour == 0 && zoneMinute == 0; }
};
// The Date Time String Format: [+-yyyyyy | yyyy][-MM[-DD]][THH:mm[:ss[.s...]][Z | +-HH:mm | +-HHmm]]. What follows a
// date that is not the format's ("2024-01-15 10:00", "2024-1-5") goes on to the other rules: the token returned.
DateToken parseIsoDate(DateScanner& in, DateFields& f) {
    const DateToken invalid{DateToken::Invalid};
    if (in.peek().sign()) {
        DateToken sign = in.next();
        if (!in.peek().digits(6)) return sign;
        int year = in.next().value;
        if (sign.symbol == '-' && year == 0) return sign;  // -000000 is not a year (21.4.1.32.1)
        f.addDay(sign.symbol == '-' ? -year : year);
    } else if (in.peek().digits(4)) {
        f.addDay(in.next().value);
    } else {
        return in.next();
    }
    if (in.skip('-')) {
        if (!in.peek().digits(2) || !dateIsMonth(in.peek().value)) return in.next();
        f.addDay(in.next().value);
        if (in.skip('-')) {
            if (!in.peek().digits(2) || !dateIsDay(in.peek().value)) return in.next();
            f.addDay(in.next().value);
        }
    }
    if (!(in.peek().kind == DateToken::Word && in.peek().word == DateWord::TimeSeparator)) {
        if (in.peek().kind != DateToken::End) return in.next();
    } else {
        in.next();
        auto twoDigits = [&](int most) { return in.peek().digits(2) && in.peek().value <= most; };
        if (!twoDigits(24)) return invalid;
        bool hour24 = in.peek().value == 24;  // 24:00 is the end of the day; nothing later in that hour
        f.addTime(in.next().value);
        if (!in.skip(':') || !twoDigits(hour24 ? 0 : 59)) return invalid;
        f.addTime(in.next().value);
        if (in.skip(':')) {
            if (!twoDigits(hour24 ? 0 : 59)) return invalid;
            f.addTime(in.next().value);
            if (in.skip('.')) {
                if (in.peek().kind != DateToken::Number || (hour24 && in.peek().value > 0)) return invalid;
                f.addTime(dateMilliseconds(in.next()));
            }
        }
        if (in.peek().z()) {
            in.next();
            f.setZone(0);
        } else if (in.peek().sign()) {
            f.zoneSign = in.next().is('-') ? -1 : 1;
            if (in.peek().digits(4)) {
                int hhmm = in.next().value;
                if (hhmm / 100 > 23 || hhmm % 100 > 59) return invalid;
                f.zoneHour = hhmm / 100, f.zoneMinute = hhmm % 100;
            } else {
                if (!twoDigits(23)) return invalid;
                f.zoneHour = in.next().value;
                if (!in.skip(':') || !twoDigits(59)) return invalid;
                f.zoneMinute = in.next().value;
            }
        }
        if (in.peek().kind != DateToken::End) return invalid;
    }
    if (f.zoneSign == 0 && f.timeCount == 0) f.setZone(0);  // a date alone is UTC; a date and time without a zone is local
    f.isoDate = true;
    return DateToken{};
}
}  // namespace

static double parseDate(const std::u16string& text) {
    DateScanner in(text);
    DateFields f;
    DateToken token = parseIsoDate(in, f);
    if (token.kind == DateToken::Invalid) return NAN;
    // Otherwise: "n:" is a time field and "n.m" seconds and their fraction; a number of a date may be followed by '-';
    // a sign after a time or a UTC zone starts an offset (+hh, +hhmm or +hh:mm); words other than months, AM, PM and
    // zones may come only before the first number, and not right before it.
    bool numberSeen = f.dayCount > 0;
    for (; token.kind != DateToken::End; token = in.next()) {
        if (token.kind == DateToken::Number) {
            numberSeen = true;
            int n = token.value;
            if (in.skip(':')) {
                if (in.skip(':')) {  // "n::" is n and zero minutes
                    if (f.timeCount) return NAN;
                    f.addTime(n), f.addTime(0);
                } else {
                    if (!f.addTime(n)) return NAN;
                    in.skip('.');
                }
            } else if (in.skip('.') && f.timeExpects(n)) {
                f.addTime(n);
                if (in.peek().kind != DateToken::Number) return NAN;
                f.addLastTime(dateMilliseconds(in.next()));
            } else if (f.zoneExpectsMinute(n)) {
                f.zoneMinute = n;
            } else if (f.timeExpects(n)) {
                f.addLastTime(n);
                const DateToken& after = in.peek();
                if (after.kind != DateToken::End && after.kind != DateToken::Space && !after.z() && !after.sign()) return NAN;
            } else {
                if (!f.addDay(n)) return NAN;
                in.skip('-');
            }
        } else if (token.kind == DateToken::Word) {
            if (token.word == DateWord::AmPm && f.timeCount) {
                f.hourOffset = token.value;
            } else if (token.word == DateWord::Month) {
                f.namedMonth = token.value;
                in.skip('-');
            } else if (token.word == DateWord::Zone && numberSeen) {
                f.setZone(token.value);
            } else if (numberSeen || in.peek().kind == DateToken::Number) {
                return NAN;
            }
        } else if (token.sign() && (f.zoneIsUtc() || f.timeCount)) {
            f.zoneSign = token.is('-') ? -1 : 1;
            int n = 0, length = 0;
            if (in.peek().kind == DateToken::Number) {
                DateToken d = in.next();
                n = d.value, length = d.length;
            }
            numberSeen = true;
            if (in.peek().is(':')) f.zoneHour = n, f.zoneMinute = -1;
            else if (length == 1 || length == 2) f.zoneHour = n, f.zoneMinute = 0;
            else if (length == 3 || length == 4) f.zoneHour = n / 100, f.zoneMinute = n % 100;
            else return NAN;
        } else if ((token.sign() || token.is(')')) && numberSeen) {
            return NAN;
        }
    }
    // The date: the numbers default to 1. With no month name, the first is the year when it cannot be a day (y/m/d),
    // else the month (m/d/y); with one, the first is the day when it can be (d y), else the year (y d).
    if (f.dayCount == 0) return NAN;
    while (f.dayCount < 3) f.day[f.dayCount++] = 1;
    int year = 0, month, day;
    if (f.namedMonth == 0) {
        bool ymd = f.isoDate || !dateIsDay(f.day[0]);
        year = ymd ? f.day[0] : f.day[2], month = ymd ? f.day[1] : f.day[0], day = ymd ? f.day[2] : f.day[1];
    } else {
        bool dy = dateIsDay(f.day[0]);
        month = f.namedMonth, day = dy ? f.day[0] : f.day[1], year = dy ? f.day[1] : f.day[0];
    }
    if (!f.isoDate && year >= 0 && year <= 99) year += year < 50 ? 2000 : 1900;
    if (!dateIsMonth(month) || !dateIsDay(day)) return NAN;
    // The time: fields default to 0; 24:00 is the end of the day.
    while (f.timeCount < 4) f.time[f.timeCount++] = 0;
    int hour = f.time[0];
    if (f.hourOffset >= 0) {
        if (hour > 12) return NAN;
        hour = hour % 12 + f.hourOffset;
    }
    bool hour24 = hour == 24 && f.time[1] == 0 && f.time[2] == 0 && f.time[3] == 0;
    if (!hour24 && (hour > 23 || f.time[1] > 59 || f.time[2] > 59 || f.time[3] > 999)) return NAN;
    double t = makeTime(year, month - 1, day, hour, f.time[1], f.time[2], f.time[3]);
    if (f.zoneSign == 0) return timeClip(localToUtc(t));
    uint32_t offset = std::max(f.zoneHour, 0) * 3600u + std::max(f.zoneMinute, 0) * 60u;  // seconds, in Chrome's arithmetic
    if (offset > 1073741823u) return NAN;
    return timeClip(t - f.zoneSign * (double)offset * 1000);
}

static JSPrimitive* thisDate(CallInfo& ci) {
    if (!ci.thisv.isObject() || ci.thisv.asObject()->cls != Cls::Date) ci.vm.throwError(Err::TypeError, "this is not a Date object.");
    return (JSPrimitive*)ci.thisv.asObject();
}
JSFN(dateCtor) {
    Vm& vm = ci.vm;
    if (!ci.isConstruct()) return vm.strv(formatDate(nowMs(), 0));
    double t;
    if (ci.argc == 0) {
        t = nowMs();
    } else if (ci.argc == 1) {
        Value v = ci.args[0];
        if (v.isObject() && v.asObject()->cls == Cls::Date) {
            t = ((JSPrimitive*)v.asObject())->prim.number();
        } else {
            v = vm.toPrimitive(v, 0);
            t = v.isString() ? parseDate(v.asString()->s) : timeClip(vm.toNumber(v));
        }
    } else {
        double f[7] = {0, 0, 1, 0, 0, 0, 0};
        for (int i = 0; i < 7 && i < ci.argc; ++i) f[i] = vm.toNumber(ci.args[i]);
        if (std::isfinite(f[0]) && std::trunc(f[0]) >= 0 && std::trunc(f[0]) <= 99) f[0] = 1900 + std::trunc(f[0]);
        t = timeClip(localToUtc(makeTime(f[0], f[1], f[2], f[3], f[4], f[5], f[6])));
    }
    return wrapPrimitive(ci, Value::num(t), Cls::Date, vm.dateProto);
}
JSFN(dateNow) { return Value::num(nowMs()); }
JSFN(dateParse) { return Value::num(parseDate(ci.vm.toStr16(ci.arg(0)))); }
JSFN(dateUTC) {
    double f[7] = {NAN, 0, 1, 0, 0, 0, 0};
    for (int i = 0; i < 7 && i < ci.argc; ++i) f[i] = ci.vm.toNumber(ci.args[i]);
    if (std::isfinite(f[0]) && std::trunc(f[0]) >= 0 && std::trunc(f[0]) <= 99) f[0] = 1900 + std::trunc(f[0]);
    return Value::num(timeClip(makeTime(f[0], f[1], f[2], f[3], f[4], f[5], f[6])));
}
JSFN(dateGet) {
    int code = ci.callee->data.asInt();
    double t = thisDate(ci)->prim.number();
    if (code == 100) return Value::num(t);
    if (std::isnan(t)) return Value::dbl(NAN);
    if (code == 101) return Value::num(-localOffset(t) / 60000.0);
    if (code < 16) t += localOffset(t);
    DateParts p = partsOf(t);
    switch (code & 15) {
        case 0: return Value::num(p.year);
        case 1: return Value::i32(p.month);
        case 2: return Value::i32(p.day);
        case 3: return Value::i32(p.wday);
        case 4: return Value::i32(p.hour);
        case 5: return Value::i32(p.min);
        case 6: return Value::i32(p.sec);
        case 7: return Value::i32(p.ms);
        default: return Value::num(p.year - 1900);
    }
}
JSFN(dateSet) {
    Vm& vm = ci.vm;
    int code = ci.callee->data.asInt();
    JSPrimitive* d = thisDate(ci);
    double t = d->prim.number();
    if (code == 100) {
        d->prim = Value::num(timeClip(vm.toNumber(ci.arg(0))));
        return d->prim;
    }
    bool utc = code >= 16;
    int field = code & 15;  // 0 year, 1 month, 2 day, 3 hours, 4 minutes, 5 seconds, 6 milliseconds
    static const int maxArgs[] = {3, 2, 1, 4, 3, 2, 1};
    double args[4] = {NAN, NAN, NAN, NAN};
    int given = std::min(ci.argc, maxArgs[field]);
    for (int i = 0; i < given; ++i) args[i] = vm.toNumber(ci.args[i]);
    bool fromNaN = std::isnan(t);  // only a year can be given to an invalid date: it then starts from +0, taken as it is
    if (fromNaN) {
        if (field != 0) return Value::dbl(NAN);
        t = 0;
    }
    DateParts p = partsOf(utc || fromNaN ? t : t + localOffset(t));
    double f[7] = {p.year, (double)p.month, (double)p.day, (double)p.hour, (double)p.min, (double)p.sec, (double)p.ms};
    for (int i = 0; i < given; ++i) f[field + i] = args[i];
    if (given == 0) f[field] = NAN;
    double nt = makeTime(f[0], f[1], f[2], f[3], f[4], f[5], f[6]);
    if (!utc) nt = localToUtc(nt);
    d->prim = Value::num(timeClip(nt));
    return d->prim;
}
JSFN(dateSetYear) {  // B.2.3.2
    Vm& vm = ci.vm;
    JSPrimitive* d = thisDate(ci);
    double t = d->prim.number(), y = vm.toNumber(ci.arg(0));
    if (std::isnan(y)) {
        d->prim = Value::dbl(NAN);
        return d->prim;
    }
    double year = std::trunc(y);
    if (year >= 0 && year <= 99) year += 1900;
    DateParts p = partsOf(std::isnan(t) ? 0 : t + localOffset(t));
    d->prim = Value::num(timeClip(localToUtc(makeTime(year, p.month, p.day, p.hour, p.min, p.sec, p.ms))));
    return d->prim;
}
JSFN(dateToPrimitive) {  // 21.4.4.45
    Vm& vm = ci.vm;
    if (!ci.thisv.isObject()) vm.throwError(Err::TypeError, "Date.prototype[Symbol.toPrimitive] called on a non-object");
    Value hint = ci.arg(0);
    bool string = hint.isString() && (hint.asString()->s == u"string" || hint.asString()->s == u"default");
    if (!string && !(hint.isString() && hint.asString()->s == u"number")) vm.throwError(Err::TypeError, "Invalid hint: %s", utf16to8(vm.inspect(hint, 0)).c_str());
    return vm.ordinaryToPrimitive(ci.thisv, string ? 2 : 1);
}
JSFN(dateFormat) {
    Vm& vm = ci.vm;
    int kind = ci.callee->data.asInt();
    double t = thisDate(ci)->prim.number();
    if (kind == 3 && std::isnan(t)) vm.throwError(Err::RangeError, "Invalid time value");
    if (kind >= 5) {  // ECMA-402 21.4.4.39-41: through Intl.DateTimeFormat
        static const char* required[] = {"date", "time", "any"};
        static const char* defaults[] = {"date", "time", "all"};
        return callIntl(vm, "dateToLocaleString", {Value::num(t), ci.arg(0), ci.arg(1), vm.strv(required[kind - 5]), vm.strv(defaults[kind - 5])});
    }
    return vm.strv(formatDate(t, kind));
}
JSFN(dateToJSON) {
    Value tv = ci.vm.toPrimitive(ci.thisv, 1);
    if (tv.isNumber() && !std::isfinite(tv.number())) return Value::null();
    return ci.vm.invoke(ci.thisv, "toISOString");
}

void setupDate(Vm& vm) {
    JSPrimitive* proto = vm.alloc<JSPrimitive>();
    proto->proto = vm.objectProto;
    proto->prim = Value::dbl(NAN);
    vm.dateProto = proto;
    JSNative* c = makeCtor(vm, "Date", dateCtor, 7, proto);
    vm.defFn(c, "now", dateNow, 0);
    vm.defFn(c, "parse", dateParse, 1);
    vm.defFn(c, "UTC", dateUTC, 7);
    struct {
        const char* name;
        int code;
    } getters[] = {{"getTime", 100}, {"valueOf", 100}, {"getTimezoneOffset", 101}, {"getFullYear", 0}, {"getMonth", 1}, {"getDate", 2},
                   {"getDay", 3}, {"getHours", 4}, {"getMinutes", 5}, {"getSeconds", 6}, {"getMilliseconds", 7}, {"getYear", 8},
                   {"getUTCFullYear", 16}, {"getUTCMonth", 17}, {"getUTCDate", 18}, {"getUTCDay", 19}, {"getUTCHours", 20},
                   {"getUTCMinutes", 21}, {"getUTCSeconds", 22}, {"getUTCMilliseconds", 23}};
    for (auto& g : getters) vm.defFn(proto, g.name, dateGet, 0)->data = Value::i32(g.code);
    struct {
        const char* name;
        int code, len;
    } setters[] = {{"setTime", 100, 1}, {"setFullYear", 0, 3}, {"setMonth", 1, 2}, {"setDate", 2, 1}, {"setHours", 3, 4}, {"setMinutes", 4, 3},
                   {"setSeconds", 5, 2}, {"setMilliseconds", 6, 1}, {"setUTCFullYear", 16, 3}, {"setUTCMonth", 17, 2}, {"setUTCDate", 18, 1},
                   {"setUTCHours", 19, 4}, {"setUTCMinutes", 20, 3}, {"setUTCSeconds", 21, 2}, {"setUTCMilliseconds", 22, 1}};
    for (auto& s : setters) vm.defFn(proto, s.name, dateSet, s.len)->data = Value::i32(s.code);
    struct {
        const char* name;
        int kind;
    } formats[] = {{"toString", 0}, {"toDateString", 1}, {"toTimeString", 2}, {"toISOString", 3}, {"toUTCString", 4},
                   {"toLocaleDateString", 5}, {"toLocaleTimeString", 6}, {"toLocaleString", 7}};
    for (auto& f : formats) vm.defFn(proto, f.name, dateFormat, 0)->data = Value::i32(f.kind);
    vm.def(proto, "toGMTString", vm.get(V(proto), vm.atom("toUTCString")));  // B.2.3.3: the same function object
    vm.defFn(proto, "setYear", dateSetYear, 1);
    vm.defineOwn(proto, PropKey::of(vm.symToPrimitive), V(vm.newNative(dateToPrimitive, "[Symbol.toPrimitive]", 1)), PF_C);
    vm.defFn(proto, "toJSON", dateToJSON, 1);
}

// ---------------------------------------------------------------------------- iterators and generators
JSFN(returnThis) { return ci.thisv; }
JSFN(builtinIterNext) {
    Vm& vm = ci.vm;
    Cls c = ci.thisv.isObject() ? ci.thisv.asObject()->cls : Cls::Object;
    if (c != Cls::ArrayIter && c != Cls::MapIter && c != Cls::SetIter && c != Cls::StringIter) vm.throwError(Err::TypeError, "next method called on incompatible receiver");
    Value out;
    if (vm.iterStep((JSIter*)ci.thisv.asObject(), out)) return vm.makeIterResult(out, false);
    return vm.makeIterResult(Value::undef(), true);
}
static Value generatorResume(CallInfo& ci, int mode) {
    Vm& vm = ci.vm;
    JSGenerator* g = ci.thisv.isObject() && ci.thisv.asObject()->cls == Cls::Generator ? (JSGenerator*)ci.thisv.asObject() : nullptr;
    if (!g || g->isAsync) vm.throwError(Err::TypeError, "Generator method called on incompatible receiver");
    bool done = false;
    Value v = vm.resumeGenerator(g, ci.arg(0), mode, done);
    if (!done && g->delegating) return v;  // yield* hands on the inner iterator's own result object
    return vm.makeIterResult(v, done);
}
JSFN(generatorNext) { return generatorResume(ci, 0); }
JSFN(generatorThrow) { return generatorResume(ci, 1); }
JSFN(generatorReturn) { return generatorResume(ci, 2); }

// ---------------------------------------------------------------------------- Map, Set, WeakMap, WeakSet
static Value normKey(Value k) { return (k.isDouble() && k.asDouble() == 0) ? Value::i32(0) : k; }
static void mapCompact(JSMap* m) {
    m->removed.clear();
    size_t w = 0;
    for (size_t r = 0; r < m->entries.size(); ++r) {
        if (m->entries[r].first.isEmpty()) {
            m->removed.push_back((uint32_t)r);
            continue;
        }
        if (w != r) m->entries[w] = m->entries[r];
        ++w;
    }
    m->entries.resize(w);
    m->lookup.clear();
    for (size_t i = 0; i < w; ++i) m->lookup[m->entries[i].first] = (uint32_t)i;
    m->epoch++;
}
static void mapPut(JSMap* m, Value k, Value v) {
    k = normKey(k);
    auto it = m->lookup.find(k);
    if (it != m->lookup.end()) {
        m->entries[it->second].second = v;
        return;
    }
    if (m->entries.size() > 32 && m->entries.size() > m->live * 2) mapCompact(m);
    m->lookup[k] = (uint32_t)m->entries.size();
    m->entries.push_back({k, v});
    m->live++;
}
static JSMap* thisMap(CallInfo& ci) {
    Cls cls = (Cls)ci.callee->data.asInt();
    if (!ci.thisv.isObject() || ci.thisv.asObject()->cls != cls) {
        const char* type = cls == Cls::Map ? "Map" : cls == Cls::Set ? "Set" : cls == Cls::WeakMap ? "WeakMap" : "WeakSet";
        ci.vm.throwIncompatibleReceiver(type, ci);
    }
    return (JSMap*)ci.thisv.asObject();
}
// CanBeHeldWeakly (9.14): objects, and symbols that are not in the global symbol registry
static void weakCheck(Vm& vm, Cls cls, Value key) {
    if (cls != Cls::WeakMap && cls != Cls::WeakSet) return;
    bool ok = key.isObject();
    if (key.isSymbol()) {
        ok = true;
        for (auto& kv : vm.symbolRegistry)
            if (kv.second == key.asCell()) ok = false;
    }
    if (!ok) vm.throwError(Err::TypeError, "Invalid value used as weak collection key");
}
JSFN(mapSet);
JSFN(setAdd);
// Map, Set, WeakMap, WeakSet ( iterable ) (24.1.1.1 and friends): entries go in through the object's own set or add
// method, and the iterator is closed when one of them cannot be added.
JSFN(collectionCtor) {
    Vm& vm = ci.vm;
    Cls cls = (Cls)ci.callee->data.asInt();
    bool keyed = cls == Cls::Map || cls == Cls::WeakMap;
    if (!ci.isConstruct()) vm.throwError(Err::TypeError, "Constructor %s requires 'new'", ci.callee->name ? utf16to8(ci.callee->name->s).c_str() : "");
    JSMap* m = vm.alloc<JSMap>();
    m->cls = cls;
    m->proto = vm.protoFromNewTarget(ci.newTarget, ci.callee->data2.asObject());
    Value src = ci.arg(0), self = V(m);
    if (src.isNullish()) return self;
    Value adder = vm.get(self, keyed ? "set" : "add");
    if (!vm.isCallable(adder)) vm.throwError(Err::TypeError, "The %s method is not a function", keyed ? "set" : "add");
    bool builtin = adder.asObject()->cls == Cls::Native && ((JSNative*)adder.asObject())->fn == (keyed ? mapSet : setAdd);
    auto addOne = [&](Value e) {
        if (!keyed) {
            if (builtin) {
                weakCheck(vm, cls, e);
                mapPut(m, e, e);
            } else
                vm.call(adder, self, &e, 1);
            return;
        }
        if (!e.isObject()) vm.throwError(Err::TypeError, "Iterator value %s is not an entry object", utf16to8(vm.inspect(e, 0)).c_str());
        Value kv[2];
        kv[0] = vm.get(e, PropKey::index(0));
        kv[1] = vm.get(e, PropKey::index(1));
        if (builtin) {
            weakCheck(vm, cls, kv[0]);
            mapPut(m, kv[0], kv[1]);
        } else
            vm.call(adder, self, kv, 2);
    };
    if (vm.plainArray(src)) {
        JSArray* arr = (JSArray*)src.asObject();
        for (size_t i = 0; i < arr->elems.size(); ++i) {
            Value e = arr->elems[i];
            addOne(e.isEmpty() ? Value::undef() : e);
        }
        return self;
    }
    Value method = vm.get(src, PropKey::of(vm.symIterator));
    if (!vm.isCallable(method)) vm.throwNotIterable(src, nullptr);
    Value itv = vm.call(method, src, nullptr, 0);
    if (!itv.isObject()) vm.throwError(Err::TypeError, "Result of the Symbol.iterator method is not an object");
    Value next = vm.get(itv, vm.a.next);
    for (;;) {
        Value r = vm.call(next, itv, nullptr, 0);
        if (!r.isObject()) vm.throwError(Err::TypeError, "Iterator result is not an object");
        if (vm.toBool(vm.get(r, vm.a.done))) break;
        Value e = vm.get(r, vm.a.value);
        try {
            addOne(e);
        } catch (JSThrow&) {  // IteratorClose with a throw completion: the first error is the one reported
            Value error = vm.pending;
            vm.pending = Value::undef();
            try {
                Value ret = vm.get(itv, vm.a.return_);
                if (!ret.isNullish()) vm.call(ret, itv, nullptr, 0);
            } catch (JSThrow&) {
                vm.pending = Value::undef();
            }
            vm.rethrow(error);
        }
    }
    return self;
}
JSFN(mapGet) {
    JSMap* m = thisMap(ci);
    auto it = m->lookup.find(normKey(ci.arg(0)));
    return it == m->lookup.end() ? Value::undef() : m->entries[it->second].second;
}
JSFN(mapGetOrInsert) {  // Map and WeakMap getOrInsert and getOrInsertComputed (data2: 1 computed)
    Vm& vm = ci.vm;
    JSMap* m = thisMap(ci);
    bool computed = ci.callee->data2.asInt() == 1;
    Value key = normKey(ci.arg(0)), value = ci.arg(1);
    if (computed && !vm.isCallable(value)) vm.throwError(Err::TypeError, "The callback is not a function");
    weakCheck(vm, m->cls, key);
    auto it = m->lookup.find(key);
    if (it != m->lookup.end()) return m->entries[it->second].second;
    if (computed) value = vm.call(value, Value::undef(), &key, 1);  // the callback may have changed the map
    mapPut(m, key, value);
    return value;
}
JSFN(mapSet) {
    JSMap* m = thisMap(ci);
    weakCheck(ci.vm, m->cls, ci.arg(0));
    mapPut(m, ci.arg(0), ci.arg(1));
    return ci.thisv;
}
JSFN(setAdd) {
    JSMap* m = thisMap(ci);
    weakCheck(ci.vm, m->cls, ci.arg(0));
    mapPut(m, ci.arg(0), ci.arg(0));
    return ci.thisv;
}
JSFN(mapHas) {
    JSMap* m = thisMap(ci);
    return Value::boolean(m->lookup.find(normKey(ci.arg(0))) != m->lookup.end());
}
JSFN(mapDelete) {
    JSMap* m = thisMap(ci);
    auto it = m->lookup.find(normKey(ci.arg(0)));
    if (it == m->lookup.end()) return Value::boolean(false);
    m->entries[it->second] = {Value::empty(), Value::undef()};
    m->lookup.erase(it);
    m->live--;
    return Value::boolean(true);
}
JSFN(mapClear) {
    JSMap* m = thisMap(ci);
    m->entries.clear();
    m->lookup.clear();
    m->removed.clear();
    m->live = 0;
    m->epoch += 2;
    return Value::undef();
}
JSFN(mapSize) { return Value::num((double)thisMap(ci)->live); }
JSFN(mapForEach) {
    Vm& vm = ci.vm;
    JSMap* m = thisMap(ci);
    needFn2(vm, ci.arg(0));
    JSIter* it = vm.newIter(m->cls == Cls::Map ? Cls::MapIter : Cls::SetIter, ci.thisv, 2);
    Value pair;
    while (vm.iterStep(it, pair)) {
        JSArray* p = (JSArray*)pair.asObject();
        Value args[3] = {p->elems[1], p->elems[0], ci.thisv};
        vm.call(ci.arg(0), ci.arg(1), args, 3);
    }
    return Value::undef();
}
JSFN(mapIterate) {
    JSMap* m = thisMap(ci);
    return V(ci.vm.newIter(m->cls == Cls::Map ? Cls::MapIter : Cls::SetIter, ci.thisv, (uint8_t)ci.callee->data2.asInt()));
}

void Vm::setupCollections() {
    Vm& vm = *this;
    // iterator prototypes
    iteratorProto = newObject();
    defSym(vm, iteratorProto, symIterator, returnThis, "[Symbol.iterator]", 0);
    auto iterProto = [&](const char* tag) {
        JSObject* p = newObject(iteratorProto);
        defFn(p, "next", builtinIterNext, 0);
        defineOwn(p, PropKey::of(symToStringTag), strv(tag), PF_C);
        return p;
    };
    arrayIterProto = iterProto("Array Iterator");
    arrayIterNextFn = get(V(arrayIterProto), a.next);
    mapIterProto = iterProto("Map Iterator");
    setIterProto = iterProto("Set Iterator");
    stringIterProto = iterProto("String Iterator");
    generatorProto = newObject(iteratorProto);
    defFn(generatorProto, "next", generatorNext, 1);
    defFn(generatorProto, "throw", generatorThrow, 1);
    defFn(generatorProto, "return", generatorReturn, 1);
    defineOwn(generatorProto, PropKey::of(symToStringTag), strv("Generator"), PF_C);

    // keyed collections
    struct {
        const char* name;
        Cls cls;
        JSObject** slot;
    } kinds[] = {{"Map", Cls::Map, &mapProto}, {"Set", Cls::Set, &setProto}, {"WeakMap", Cls::WeakMap, &weakMapProto}, {"WeakSet", Cls::WeakSet, &weakSetProto}};
    for (auto& k : kinds) {
        JSObject* proto = newObject();
        *k.slot = proto;
        JSNative* c = makeCtor(vm, k.name, collectionCtor, 0, proto);
        Value tag = Value::i32((int)k.cls);
        c->data = tag;
        c->data2 = V(proto);
        bool keyed = k.cls == Cls::Map || k.cls == Cls::WeakMap, weak = k.cls == Cls::WeakMap || k.cls == Cls::WeakSet;
        auto method = [&](const char* name, NativeFn fn, int len) {
            JSNative* n = defFn(proto, name, fn, len);
            n->data = tag;
            return n;
        };
        if (keyed) {
            method("get", mapGet, 1);
            method("set", mapSet, 2);
            method("getOrInsert", mapGetOrInsert, 2)->data2 = Value::i32(0);
            method("getOrInsertComputed", mapGetOrInsert, 2)->data2 = Value::i32(1);
        } else
            method("add", setAdd, 1);
        method("has", mapHas, 1);
        method("delete", mapDelete, 1);
        defineOwn(proto, PropKey::of(symToStringTag), strv(k.name), PF_C);
        if (weak) continue;
        method("clear", mapClear, 0);
        method("forEach", mapForEach, 1);
        defineAccessor(c, PropKey::of(symSpecies), V(newNative(promiseSpecies, "get [Symbol.species]", 0)), Value::undef(), PF_C);
        JSNative* size = newNative(mapSize, "get size", 0);
        size->data = tag;
        defineAccessor(proto, PropKey::of(atom("size")), V(size), Value::undef(), PF_C);
        JSNative* entries = method("entries", mapIterate, 0);
        entries->data2 = Value::i32(2);
        JSNative* values = method("values", mapIterate, 0);
        values->data2 = Value::i32(0);
        if (keyed) method("keys", mapIterate, 0)->data2 = Value::i32(1);
        else def(proto, "keys", V(values));  // Set.prototype.keys is the values function itself
        defineOwn(proto, PropKey::of(symIterator), V(keyed ? entries : values), PF_W | PF_C);
    }

    // WeakRef and FinalizationRegistry are written in JavaScript (builtins_js.h).
}

}  // namespace tb::js
