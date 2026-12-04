// The HTML parser of the HTML Standard (WHATWG HTML, section 13.2): the tokenizer's state machine (13.2.5) and tree
// construction with its insertion modes (13.2.6), and the fragment parsing algorithm (13.4) used by innerHTML.
//
// The document is parsed whole before any script runs, so script elements are inserted but not run here, and
// document.write() has its own path. Element and attribute names are kept in lower case, as the rest of the engine
// looks them up; Node::ns says which namespace an element is in.
#include <algorithm>
#include <cstring>
#include <deque>
#include <unordered_map>

#include "html.h"

namespace tb {
namespace {

// ------------------------------------------------------------------ named character references (13.5)
struct NamedRef {
    const char* name;
    uint32_t cp1, cp2;
};
const NamedRef kNamedRefs[] = {
#include "html_entities.inc"
};
const std::unordered_map<std::string_view, const NamedRef*>& namedRefs() {
    static const auto* map = [] {
        auto* m = new std::unordered_map<std::string_view, const NamedRef*>();
        for (const NamedRef& r : kNamedRefs) (*m)[r.name] = &r;
        return m;
    }();
    return *map;
}
size_t longestNamedRef() {
    static size_t n = [] {
        size_t m = 0;
        for (const NamedRef& r : kNamedRefs) m = std::max(m, strlen(r.name));
        return m;
    }();
    return n;
}
// Numeric references to C1 controls stand for these (13.2.5.80): what windows-1252 has at those bytes
const uint32_t kC1[32] = {0x20AC, 0x81,   0x201A, 0x192,  0x201E, 0x2026, 0x2020, 0x2021, 0x2C6,  0x2030, 0x160,
                          0x2039, 0x152,  0x8D,   0x17D,  0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                          0x2013, 0x2014, 0x2DC,  0x2122, 0x161,  0x203A, 0x153,  0x9D,   0x17E,  0x178};

inline bool isWs(char c) { return c == '\t' || c == '\n' || c == '\f' || c == ' ' || c == '\r'; }
inline bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool isDigit(char c) { return c >= '0' && c <= '9'; }
inline bool isAlnum(char c) { return isAlpha(c) || isDigit(c); }
inline bool isHex(char c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
inline char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
const char kReplacement[] = "\xEF\xBF\xBD";  // U+FFFD

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
    return true;
}
bool startsIgnoreCase(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && equalsIgnoreCase(s.substr(0, prefix.size()), prefix);
}

// ------------------------------------------------------------------ tokens and the tokenizer (13.2.5)
struct Token {
    enum Kind { Doctype, StartTag, EndTag, Comment, Characters, Eof, Pause } kind = Characters;  // (Pause: no more input yet)
    std::string name, data;  // tag or DOCTYPE name; comment or character data
    std::vector<std::pair<std::string, std::string>> attrs;
    bool selfClosing = false;
    bool forceQuirks = false, hasPublic = false, hasSystem = false;
    std::string publicId, systemId;
    const std::string* attr(std::string_view n) const {
        for (auto& a : attrs)
            if (a.first == n) return &a.second;
        return nullptr;
    }
};

class Tokenizer {
public:
    enum State {
        Data, RCData, RawText, ScriptData, PlainText, TagOpen, EndTagOpen, TagName, RCDataLt, RCDataEndTagOpen,
        RCDataEndTagName, RawTextLt, RawTextEndTagOpen, RawTextEndTagName, ScriptDataLt, ScriptDataEndTagOpen,
        ScriptDataEndTagName, ScriptDataEscapeStart, ScriptDataEscapeStartDash, ScriptDataEscaped,
        ScriptDataEscapedDash, ScriptDataEscapedDashDash, ScriptDataEscapedLt, ScriptDataEscapedEndTagOpen,
        ScriptDataEscapedEndTagName, ScriptDataDoubleEscapeStart, ScriptDataDoubleEscaped,
        ScriptDataDoubleEscapedDash, ScriptDataDoubleEscapedDashDash, ScriptDataDoubleEscapedLt,
        ScriptDataDoubleEscapeEnd, BeforeAttrName, AttrName, AfterAttrName, BeforeAttrValue, AttrValueDq,
        AttrValueSq, AttrValueUnq, AfterAttrValueQuoted, SelfClosingStartTag, BogusComment, MarkupDeclOpen,
        CommentStart, CommentStartDash, CommentState, CommentLt, CommentLtBang, CommentLtBangDash,
        CommentLtBangDashDash, CommentEndDash, CommentEnd, CommentEndBang, DoctypeState, BeforeDoctypeName,
        DoctypeName, AfterDoctypeName, AfterDoctypePublicKw, BeforeDoctypePublicId, DoctypePublicIdDq,
        DoctypePublicIdSq, AfterDoctypePublicId, BetweenDoctypePublicAndSystem, AfterDoctypeSystemKw,
        BeforeDoctypeSystemId, DoctypeSystemIdDq, DoctypeSystemIdSq, AfterDoctypeSystemId, BogusDoctype, CData,
        CDataBracket, CDataEnd
    };

    explicit Tokenizer(std::string_view input, bool closed = true) : closed_(closed) { feed(input); }

    // Input inserted at the insertion point, or at the end when there is none (document.write(): HTML 8.4.3).
    // Preprocessed as the input stream is (13.2.3.5): CR LF and lone CR become LF, also across two inputs.
    void feed(std::string_view input) {
        std::string s;
        s.reserve(input.size());
        for (size_t i = 0; i < input.size(); ++i) {
            char c = input[i];
            if (pendingCR_) {
                pendingCR_ = false;
                if (c == '\n') continue;
            }
            if (c == '\r') {
                s += '\n';
                if (i + 1 == input.size()) pendingCR_ = !closed_;
                else if (input[i + 1] == '\n') ++i;
            } else
                s += c;
        }
        if (insertAt_ == npos) in_ += s;
        else {
            in_.insert(insertAt_, s);
            insertAt_ += s.size();
        }
    }
    // The end of the input (an explicit EOF: document.close()); until then the tokenizer stops where the input
    // stops, and at the insertion point if there is one, as a script-created parser does
    void close() { closed_ = true; }
    static constexpr size_t npos = std::string::npos;
    size_t insertionPoint() const { return insertAt_; }
    void setInsertionPoint(size_t at) { insertAt_ = at; }
    size_t position() const { return i_; }

    State state = Data;
    std::string lastStartTag;
    bool allowCData = false;  // the tree builder's adjusted current node is not in the HTML namespace

    // The line of the input the tokenizer has reached, counted as it goes, and the column (from 1, in UTF-16 units,
    // as scripts count them): where a script's text starts
    uint32_t line() {
        for (size_t end = std::min(i_, in_.size()); lineAt_ < end; ++lineAt_)
            if (in_[lineAt_] == '\n') {
                ++line_;
                lineStart_ = lineAt_ + 1;
            }
        return line_;
    }
    uint32_t column() {
        line();
        uint32_t units = 1;
        for (size_t k = lineStart_; k < lineAt_; ++k) {
            unsigned char c = (unsigned char)in_[k];
            units += (c & 0xC0) != 0x80;  // (a character's first byte; one of four bytes is two units)
            units += c >= 0xF0;
        }
        return units;
    }

    // The next token; character tokens come as runs. Returns an Eof token at the end, and a Pause token where the
    // input stops before it ends.
    Token next() {
        while (out_.empty()) {
            if (mustWait()) {
                flushChars();
                if (out_.empty()) return Token{Token::Pause};
                break;
            }
            step();
        }
        Token t = std::move(out_.front());
        out_.pop_front();
        return t;
    }

private:
    std::string in_;
    size_t i_ = 0;
    size_t lineAt_ = 0, lineStart_ = 0;  // (line(): how far lines are counted, how many there were, where the last starts)
    uint32_t line_ = 1;
    std::deque<Token> out_;
    std::string chars_;  // character data not emitted yet
    Token cur_;
    std::pair<std::string, std::string> attr_;
    bool inAttr_ = false;
    std::string temp_;  // the temporary buffer
    bool eofEmitted_ = false;
    bool closed_ = true, pendingCR_ = false;
    size_t insertAt_ = npos;

    // Whether to stop for more input: at the insertion point, or at the end of input not closed yet; and before what
    // could read differently once more comes (a character reference, "<!--", "<!DOCTYPE", "PUBLIC", "SYSTEM")
    bool mustWait() const {
        if (eofEmitted_ || (closed_ && insertAt_ == npos)) return false;
        size_t stop = insertAt_ == npos ? in_.size() : std::min(insertAt_, in_.size());
        if (i_ >= stop) return !(closed_ && i_ >= in_.size());
        size_t left = stop - i_;
        if ((state == MarkupDeclOpen && left < 7) || (state == AfterDoctypeName && left < 6)) return true;
        if (in_[i_] == '&' && (state == Data || state == RCData || state == AttrValueDq || state == AttrValueSq || state == AttrValueUnq)) {
            size_t j = i_ + 1;
            while (j < stop && (isAlnum(in_[j]) || in_[j] == '#')) ++j;
            return j == stop;
        }
        return false;
    }

    static constexpr int kEof = -1;
    int peek(size_t ahead = 0) const { return i_ + ahead < in_.size() ? (unsigned char)in_[i_ + ahead] : kEof; }
    int consume() { return i_ < in_.size() ? (unsigned char)in_[i_++] : (++i_, kEof); }
    void reconsume() { --i_; }

    void emitChar(char c) { chars_ += c; }
    void emitChars(std::string_view s) { chars_ += s; }
    void flushChars() {
        if (chars_.empty()) return;
        Token t;
        t.kind = Token::Characters;
        t.data = std::move(chars_);
        chars_.clear();
        out_.push_back(std::move(t));
    }
    void emit(Token&& t) {
        flushChars();
        if (t.kind == Token::StartTag) lastStartTag = t.name;
        if (t.kind == Token::EndTag) {
            t.attrs.clear();
            t.selfClosing = false;
        }
        out_.push_back(std::move(t));
    }
    void emitCurrent() { emit(std::move(cur_)); }
    void emitEof() {
        Token t;
        t.kind = Token::Eof;
        emit(std::move(t));
    }
    void newTag(Token::Kind k) {
        cur_ = Token{};
        cur_.kind = k;
    }
    void newComment(std::string data = {}) {
        cur_ = Token{};
        cur_.kind = Token::Comment;
        cur_.data = std::move(data);
    }
    void newDoctype() {
        cur_ = Token{};
        cur_.kind = Token::Doctype;
    }
    void startAttr() {
        finishAttr();
        attr_ = {};
        inAttr_ = true;
    }
    // A name the tag already has is dropped (13.2.5.33)
    void finishAttr() {
        if (!inAttr_) return;
        inAttr_ = false;
        for (auto& a : cur_.attrs)
            if (a.first == attr_.first) return;
        cur_.attrs.push_back(std::move(attr_));
    }
    void emitTag() {
        finishAttr();
        emitCurrent();
    }
    bool appropriateEndTag() const { return cur_.kind == Token::EndTag && !lastStartTag.empty() && cur_.name == lastStartTag; }
    void appendUtf8(std::string& s, uint32_t cp) {
        if (cp < 0x80) s += char(cp);
        else if (cp < 0x800) s += char(0xC0 | (cp >> 6)), s += char(0x80 | (cp & 0x3F));
        else if (cp < 0x10000) s += char(0xE0 | (cp >> 12)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
        else
            s += char(0xF0 | (cp >> 18)), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)),
                s += char(0x80 | (cp & 0x3F));
    }

    // The character reference state (13.2.5.72 to 13.2.5.80), entered after '&'. What it gives goes to the
    // attribute value being read or out as characters.
    void charRef(bool inAttribute) {
        std::string& to = inAttribute ? attr_.second : chars_;
        int c = peek();
        if (c != kEof && isAlnum((char)c)) {
            // the longest name in the table that the input starts with
            size_t maxLen = std::min(longestNamedRef(), in_.size() - i_);
            const NamedRef* found = nullptr;
            size_t len = 0;
            for (size_t n = maxLen; n > 0; --n) {
                auto it = namedRefs().find(std::string_view(in_).substr(i_, n));
                if (it != namedRefs().end()) {
                    found = it->second;
                    len = n;
                    break;
                }
            }
            if (!found) {  // the ambiguous ampersand state: what follows is read as it is
                to += '&';
                return;
            }
            bool semicolon = in_[i_ + len - 1] == ';';
            int after = i_ + len < in_.size() ? (unsigned char)in_[i_ + len] : kEof;
            if (inAttribute && !semicolon && after != kEof && (after == '=' || isAlnum((char)after))) {
                to += '&';  // for historical reasons, left as written
                return;
            }
            i_ += len;
            appendUtf8(to, found->cp1);
            if (found->cp2) appendUtf8(to, found->cp2);
            return;
        }
        if (c != '#') {
            to += '&';
            return;
        }
        size_t start = i_;
        ++i_;
        bool hex = false;
        if (peek() == 'x' || peek() == 'X') {
            hex = true;
            ++i_;
        }
        if (peek() == kEof || !(hex ? isHex((char)peek()) : isDigit((char)peek()))) {
            i_ = start;  // no digits: "&#" or "&#x" stays as it is
            to += '&';
            return;
        }
        uint64_t v = 0;
        while (peek() != kEof && (hex ? isHex((char)peek()) : isDigit((char)peek()))) {
            char d = (char)consume();
            int dv = isDigit(d) ? d - '0' : lowerAscii(d) - 'a' + 10;
            if (v <= 0x10FFFF) v = v * (hex ? 16 : 10) + dv;
        }
        if (peek() == ';') ++i_;
        uint32_t cp = (uint32_t)v;
        if (v == 0 || v > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        else if (cp >= 0x80 && cp <= 0x9F)
            cp = kC1[cp - 0x80];
        appendUtf8(to, cp);
    }

    void step() {
        if (eofEmitted_) {
            emitEof();
            return;
        }
        int c = consume();
        switch (state) {
            case Data:
                if (c == '&') charRef(false);
                else if (c == '<') state = TagOpen;
                else if (c == kEof) eof();
                else emitChar((char)c);  // U+0000 too: the tree builder decides
                break;
            case RCData:
                if (c == '&') charRef(false);
                else if (c == '<') state = RCDataLt;
                else if (c == 0) emitChars(kReplacement);
                else if (c == kEof) eof();
                else emitChar((char)c);
                break;
            case RawText:
            case ScriptData:
                if (c == '<') state = state == RawText ? RawTextLt : ScriptDataLt;
                else if (c == 0) emitChars(kReplacement);
                else if (c == kEof) eof();
                else emitChar((char)c);
                break;
            case PlainText:
                if (c == 0) emitChars(kReplacement);
                else if (c == kEof) eof();
                else emitChar((char)c);
                break;
            case TagOpen:
                if (c == '!') state = MarkupDeclOpen;
                else if (c == '/') state = EndTagOpen;
                else if (c != kEof && isAlpha((char)c)) {
                    newTag(Token::StartTag);
                    reconsume();
                    state = TagName;
                } else if (c == '?') {
                    newComment();
                    reconsume();
                    state = BogusComment;
                } else {
                    emitChar('<');
                    reconsume();
                    state = Data;
                }
                break;
            case EndTagOpen:
                if (c != kEof && isAlpha((char)c)) {
                    newTag(Token::EndTag);
                    reconsume();
                    state = TagName;
                } else if (c == '>') state = Data;
                else if (c == kEof) {
                    emitChars("</");
                    eof();
                } else {
                    newComment();
                    reconsume();
                    state = BogusComment;
                }
                break;
            case TagName:
                if (c != kEof && isWs((char)c)) state = BeforeAttrName;
                else if (c == '/') state = SelfClosingStartTag;
                else if (c == '>') {
                    state = Data;
                    emitTag();
                } else if (c == 0) cur_.name += kReplacement;
                else if (c == kEof) eof();
                else cur_.name += lowerAscii((char)c);
                break;
            case RCDataLt:
            case RawTextLt:
            case ScriptDataLt: {
                State text = state == RCDataLt ? RCData : state == RawTextLt ? RawText : ScriptData;
                if (c == '/') {
                    temp_.clear();
                    state = state == RCDataLt ? RCDataEndTagOpen : state == RawTextLt ? RawTextEndTagOpen : ScriptDataEndTagOpen;
                } else if (state == ScriptDataLt && c == '!') {
                    state = ScriptDataEscapeStart;
                    emitChars("<!");
                } else {
                    emitChar('<');
                    reconsume();
                    state = text;
                }
                break;
            }
            case RCDataEndTagOpen:
            case RawTextEndTagOpen:
            case ScriptDataEndTagOpen:
            case ScriptDataEscapedEndTagOpen: {
                State text = state == RCDataEndTagOpen ? RCData : state == RawTextEndTagOpen ? RawText : state == ScriptDataEndTagOpen ? ScriptData : ScriptDataEscaped;
                State name = state == RCDataEndTagOpen ? RCDataEndTagName : state == RawTextEndTagOpen ? RawTextEndTagName : state == ScriptDataEndTagOpen ? ScriptDataEndTagName : ScriptDataEscapedEndTagName;
                if (c != kEof && isAlpha((char)c)) {
                    newTag(Token::EndTag);
                    reconsume();
                    state = name;
                } else {
                    emitChars("</");
                    reconsume();
                    state = text;
                }
                break;
            }
            case RCDataEndTagName:
            case RawTextEndTagName:
            case ScriptDataEndTagName:
            case ScriptDataEscapedEndTagName: {
                State text = state == RCDataEndTagName ? RCData : state == RawTextEndTagName ? RawText : state == ScriptDataEndTagName ? ScriptData : ScriptDataEscaped;
                if (c != kEof && isWs((char)c) && appropriateEndTag()) state = BeforeAttrName;
                else if (c == '/' && appropriateEndTag()) state = SelfClosingStartTag;
                else if (c == '>' && appropriateEndTag()) {
                    state = Data;
                    emitTag();
                } else if (c != kEof && isAlpha((char)c)) {
                    cur_.name += lowerAscii((char)c);
                    temp_ += (char)c;
                } else {
                    emitChars("</");
                    emitChars(temp_);
                    reconsume();
                    state = text;
                }
                break;
            }
            case ScriptDataEscapeStart:
            case ScriptDataEscapeStartDash:
                if (c == '-') {
                    state = state == ScriptDataEscapeStart ? ScriptDataEscapeStartDash : ScriptDataEscapedDashDash;
                    emitChar('-');
                } else {
                    reconsume();
                    state = ScriptData;
                }
                break;
            case ScriptDataEscaped:
            case ScriptDataDoubleEscaped:
                if (c == '-') {
                    state = state == ScriptDataEscaped ? ScriptDataEscapedDash : ScriptDataDoubleEscapedDash;
                    emitChar('-');
                } else if (c == '<') {
                    if (state == ScriptDataDoubleEscaped) emitChar('<');
                    state = state == ScriptDataEscaped ? ScriptDataEscapedLt : ScriptDataDoubleEscapedLt;
                } else if (c == 0) emitChars(kReplacement);
                else if (c == kEof) eof();
                else emitChar((char)c);
                break;
            case ScriptDataEscapedDash:
            case ScriptDataDoubleEscapedDash: {
                bool dbl = state == ScriptDataDoubleEscapedDash;
                if (c == '-') {
                    state = dbl ? ScriptDataDoubleEscapedDashDash : ScriptDataEscapedDashDash;
                    emitChar('-');
                } else if (c == '<') {
                    if (dbl) emitChar('<');
                    state = dbl ? ScriptDataDoubleEscapedLt : ScriptDataEscapedLt;
                } else if (c == 0) {
                    state = dbl ? ScriptDataDoubleEscaped : ScriptDataEscaped;
                    emitChars(kReplacement);
                } else if (c == kEof) eof();
                else {
                    state = dbl ? ScriptDataDoubleEscaped : ScriptDataEscaped;
                    emitChar((char)c);
                }
                break;
            }
            case ScriptDataEscapedDashDash:
            case ScriptDataDoubleEscapedDashDash: {
                bool dbl = state == ScriptDataDoubleEscapedDashDash;
                if (c == '-') emitChar('-');
                else if (c == '<') {
                    if (dbl) emitChar('<');
                    state = dbl ? ScriptDataDoubleEscapedLt : ScriptDataEscapedLt;
                } else if (c == '>') {
                    state = ScriptData;
                    emitChar('>');
                } else if (c == 0) {
                    state = dbl ? ScriptDataDoubleEscaped : ScriptDataEscaped;
                    emitChars(kReplacement);
                } else if (c == kEof) eof();
                else {
                    state = dbl ? ScriptDataDoubleEscaped : ScriptDataEscaped;
                    emitChar((char)c);
                }
                break;
            }
            case ScriptDataEscapedLt:
                if (c == '/') {
                    temp_.clear();
                    state = ScriptDataEscapedEndTagOpen;
                } else if (c != kEof && isAlpha((char)c)) {
                    temp_.clear();
                    emitChar('<');
                    reconsume();
                    state = ScriptDataDoubleEscapeStart;
                } else {
                    emitChar('<');
                    reconsume();
                    state = ScriptDataEscaped;
                }
                break;
            case ScriptDataDoubleEscapeStart:
            case ScriptDataDoubleEscapeEnd: {
                bool start = state == ScriptDataDoubleEscapeStart;
                if (c != kEof && (isWs((char)c) || c == '/' || c == '>')) {
                    state = (temp_ == "script") == start ? ScriptDataDoubleEscaped : ScriptDataEscaped;
                    emitChar((char)c);
                } else if (c != kEof && isAlpha((char)c)) {
                    temp_ += lowerAscii((char)c);
                    emitChar((char)c);
                } else {
                    reconsume();
                    state = start ? ScriptDataEscaped : ScriptDataDoubleEscaped;
                }
                break;
            }
            case ScriptDataDoubleEscapedLt:
                if (c == '/') {
                    temp_.clear();
                    state = ScriptDataDoubleEscapeEnd;
                    emitChar('/');
                } else {
                    reconsume();
                    state = ScriptDataDoubleEscaped;
                }
                break;
            case BeforeAttrName:
                if (c != kEof && isWs((char)c)) break;
                if (c == '/' || c == '>' || c == kEof) {
                    reconsume();
                    state = AfterAttrName;
                } else if (c == '=') {
                    startAttr();
                    attr_.first = "=";
                    state = AttrName;
                } else {
                    startAttr();
                    reconsume();
                    state = AttrName;
                }
                break;
            case AttrName:
                if (c == kEof || isWs((char)c) || c == '/' || c == '>') {
                    reconsume();
                    state = AfterAttrName;
                } else if (c == '=') state = BeforeAttrValue;
                else if (c == 0) attr_.first += kReplacement;
                else attr_.first += lowerAscii((char)c);
                break;
            case AfterAttrName:
                if (c != kEof && isWs((char)c)) break;
                if (c == '/') state = SelfClosingStartTag;
                else if (c == '=') state = BeforeAttrValue;
                else if (c == '>') {
                    state = Data;
                    emitTag();
                } else if (c == kEof) eof();
                else {
                    startAttr();
                    reconsume();
                    state = AttrName;
                }
                break;
            case BeforeAttrValue:
                if (c != kEof && isWs((char)c)) break;
                if (c == '"') state = AttrValueDq;
                else if (c == '\'') state = AttrValueSq;
                else if (c == '>') {
                    state = Data;
                    emitTag();
                } else {
                    reconsume();
                    state = AttrValueUnq;
                }
                break;
            case AttrValueDq:
            case AttrValueSq:
                if (c == (state == AttrValueDq ? '"' : '\'')) state = AfterAttrValueQuoted;
                else if (c == '&') charRef(true);
                else if (c == 0) attr_.second += kReplacement;
                else if (c == kEof) eof();
                else attr_.second += (char)c;
                break;
            case AttrValueUnq:
                if (c != kEof && isWs((char)c)) state = BeforeAttrName;
                else if (c == '&') charRef(true);
                else if (c == '>') {
                    state = Data;
                    emitTag();
                } else if (c == 0) attr_.second += kReplacement;
                else if (c == kEof) eof();
                else attr_.second += (char)c;
                break;
            case AfterAttrValueQuoted:
                if (c != kEof && isWs((char)c)) state = BeforeAttrName;
                else if (c == '/') state = SelfClosingStartTag;
                else if (c == '>') {
                    state = Data;
                    emitTag();
                } else if (c == kEof) eof();
                else {
                    reconsume();
                    state = BeforeAttrName;
                }
                break;
            case SelfClosingStartTag:
                if (c == '>') {
                    cur_.selfClosing = true;
                    state = Data;
                    emitTag();
                } else if (c == kEof) eof();
                else {
                    reconsume();
                    state = BeforeAttrName;
                }
                break;
            case BogusComment:
                if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else if (c == 0) cur_.data += kReplacement;
                else cur_.data += (char)c;
                break;
            case MarkupDeclOpen: {
                reconsume();
                std::string_view rest = std::string_view(in_).substr(std::min(i_, in_.size()));
                if (rest.substr(0, 2) == "--") {
                    i_ += 2;
                    newComment();
                    state = CommentStart;
                } else if (startsIgnoreCase(rest, "doctype")) {
                    i_ += 7;
                    state = DoctypeState;
                } else if (rest.substr(0, 7) == "[CDATA[") {
                    i_ += 7;
                    if (allowCData) state = CData;
                    else {
                        newComment("[CDATA[");
                        state = BogusComment;
                    }
                } else {
                    newComment();
                    state = BogusComment;
                }
                break;
            }
            case CommentStart:
                if (c == '-') state = CommentStartDash;
                else if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else {
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentStartDash:
                if (c == '-') state = CommentEnd;
                else if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else {
                    cur_.data += '-';
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentState:
                if (c == '<') {
                    cur_.data += '<';
                    state = CommentLt;
                } else if (c == '-') state = CommentEndDash;
                else if (c == 0) cur_.data += kReplacement;
                else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else cur_.data += (char)c;
                break;
            case CommentLt:
                if (c == '!') {
                    cur_.data += '!';
                    state = CommentLtBang;
                } else if (c == '<') cur_.data += '<';
                else {
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentLtBang:
                if (c == '-') state = CommentLtBangDash;
                else {
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentLtBangDash:
                if (c == '-') state = CommentLtBangDashDash;
                else {
                    reconsume();
                    state = CommentEndDash;
                }
                break;
            case CommentLtBangDashDash:
                reconsume();
                state = CommentEnd;
                break;
            case CommentEndDash:
                if (c == '-') state = CommentEnd;
                else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else {
                    cur_.data += '-';
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentEnd:
                if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == '!') state = CommentEndBang;
                else if (c == '-') cur_.data += '-';
                else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else {
                    cur_.data += "--";
                    reconsume();
                    state = CommentState;
                }
                break;
            case CommentEndBang:
                if (c == '-') {
                    cur_.data += "--!";
                    state = CommentEndDash;
                } else if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    emitCurrent();
                    eof();
                } else {
                    cur_.data += "--!";
                    reconsume();
                    state = CommentState;
                }
                break;
            case DoctypeState:
                if (c != kEof && isWs((char)c)) state = BeforeDoctypeName;
                else if (c == kEof) {
                    newDoctype();
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    reconsume();
                    state = BeforeDoctypeName;
                }
                break;
            case BeforeDoctypeName:
                if (c != kEof && isWs((char)c)) break;
                newDoctype();
                if (c == '>') {
                    cur_.forceQuirks = true;
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    if (c == 0) cur_.name = kReplacement;
                    else cur_.name = lowerAscii((char)c);
                    state = DoctypeName;
                }
                break;
            case DoctypeName:
                if (c != kEof && isWs((char)c)) state = AfterDoctypeName;
                else if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == 0) cur_.name += kReplacement;
                else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else cur_.name += lowerAscii((char)c);
                break;
            case AfterDoctypeName:
                if (c != kEof && isWs((char)c)) break;
                if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    reconsume();
                    std::string_view rest = std::string_view(in_).substr(i_);
                    if (startsIgnoreCase(rest, "public")) {
                        i_ += 6;
                        state = AfterDoctypePublicKw;
                    } else if (startsIgnoreCase(rest, "system")) {
                        i_ += 6;
                        state = AfterDoctypeSystemKw;
                    } else {
                        ++i_;
                        cur_.forceQuirks = true;
                        reconsume();
                        state = BogusDoctype;
                    }
                }
                break;
            case AfterDoctypePublicKw:
            case AfterDoctypeSystemKw:
            case BeforeDoctypePublicId:
            case BeforeDoctypeSystemId: {
                bool pub = state == AfterDoctypePublicKw || state == BeforeDoctypePublicId;
                bool kw = state == AfterDoctypePublicKw || state == AfterDoctypeSystemKw;
                if (c != kEof && isWs((char)c)) {
                    if (kw) state = pub ? BeforeDoctypePublicId : BeforeDoctypeSystemId;
                } else if (c == '"' || c == '\'') {
                    (pub ? cur_.hasPublic : cur_.hasSystem) = true;
                    (pub ? cur_.publicId : cur_.systemId).clear();
                    state = pub ? (c == '"' ? DoctypePublicIdDq : DoctypePublicIdSq) : (c == '"' ? DoctypeSystemIdDq : DoctypeSystemIdSq);
                } else if (c == '>') {
                    cur_.forceQuirks = true;
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    cur_.forceQuirks = true;
                    reconsume();
                    state = BogusDoctype;
                }
                break;
            }
            case DoctypePublicIdDq:
            case DoctypePublicIdSq:
            case DoctypeSystemIdDq:
            case DoctypeSystemIdSq: {
                bool pub = state == DoctypePublicIdDq || state == DoctypePublicIdSq;
                char quote = (state == DoctypePublicIdDq || state == DoctypeSystemIdDq) ? '"' : '\'';
                std::string& id = pub ? cur_.publicId : cur_.systemId;
                if (c == quote) state = pub ? AfterDoctypePublicId : AfterDoctypeSystemId;
                else if (c == 0) id += kReplacement;
                else if (c == '>') {
                    cur_.forceQuirks = true;
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else id += (char)c;
                break;
            }
            case AfterDoctypePublicId:
            case BetweenDoctypePublicAndSystem:
                if (c != kEof && isWs((char)c)) {
                    if (state == AfterDoctypePublicId) state = BetweenDoctypePublicAndSystem;
                } else if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == '"' || c == '\'') {
                    cur_.hasSystem = true;
                    cur_.systemId.clear();
                    state = c == '"' ? DoctypeSystemIdDq : DoctypeSystemIdSq;
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    cur_.forceQuirks = true;
                    reconsume();
                    state = BogusDoctype;
                }
                break;
            case AfterDoctypeSystemId:
                if (c != kEof && isWs((char)c)) break;
                if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    cur_.forceQuirks = true;
                    emitCurrent();
                    eof();
                } else {
                    reconsume();
                    state = BogusDoctype;
                }
                break;
            case BogusDoctype:
                if (c == '>') {
                    state = Data;
                    emitCurrent();
                } else if (c == kEof) {
                    emitCurrent();
                    eof();
                }
                break;
            case CData:
                if (c == ']') state = CDataBracket;
                else if (c == kEof) eof();
                else emitChar((char)c);
                break;
            case CDataBracket:
                if (c == ']') state = CDataEnd;
                else {
                    emitChar(']');
                    reconsume();
                    state = CData;
                }
                break;
            case CDataEnd:
                if (c == ']') emitChar(']');
                else if (c == '>') state = Data;
                else {
                    emitChars("]]");
                    reconsume();
                    state = CData;
                }
                break;
        }
    }
    void eof() {
        eofEmitted_ = true;
        emitEof();
    }
};

// ------------------------------------------------------------------ tree construction (13.2.6)
enum class Mode {
    Initial, BeforeHtml, BeforeHead, InHead, InHeadNoscript, AfterHead, InBody, Text, InTable, InTableText,
    InCaption, InColumnGroup, InTableBody, InRow, InCell, InTemplate, AfterBody,
    InFrameset, AfterFrameset, AfterAfterBody, AfterAfterFrameset
};

constexpr uint8_t HTML = 0, SVG = 1, MATHML = 2;
constexpr size_t kMaxDepth = 384;  // deeper elements are inserted beside the deepest one, as browsers do

bool among(std::string_view n, std::initializer_list<std::string_view> l) {
    for (auto x : l)
        if (x == n) return true;
    return false;
}

class TreeBuilder {
public:
    TreeBuilder(std::string_view src, Document& d, bool scripting) : tok_(src), doc_(d), scripting_(scripting) {}
    // A parser a script feeds, building in a document a host keeps (HTML 8.4.3): its input comes from write(), and
    // the host is told of every change it makes
    TreeBuilder(Document& d, ParseSink& sink) : tok_("", false), doc_(d), scripting_(true), sink_(&sink) {}
    ~TreeBuilder() {
        if (sink_)
            for (auto& n : detached_) sink_->detached(std::move(n));
    }
    Tokenizer& tokenizer() { return tok_; }

    // The parser of a document parsed whole already, continued at a script in it: what the script writes goes right
    // after the script, with the script's ancestors as the stack of open elements (as when the parser had just run
    // it) and what came after each of them in the document still after it. A head's script writes into the body
    // the document already has, at its start.
    void continueAfter(Node* script) {
        for (Node* n = script->parent; n && n->type == Node::T::Element; n = n->parent) open_.insert(open_.begin(), n);
        for (Node* child = script; child->parent && child->parent->type == Node::T::Element; child = child->parent) {
            size_t i = indexOf(child);
            anchors_[child->parent] = i + 1 < child->parent->kids.size() ? child->parent->kids[i + 1].get() : nullptr;
        }
        head_ = doc_.head;
        existingBody_ = doc_.body;
        quirks_ = doc_.quirks;
        for (Node* n = script->parent; n; n = n->parent)
            if (isHtml(n, "form")) {
                form_ = n;
                break;
            }
        if (open_.empty()) mode_ = Mode::Initial;
        else resetInsertionMode();
    }

    // Parses what input there is: Pause when it is used up, Eof at its end, or a script element whose end tag was
    // just reached, for the host to run (the parser stops there: HTML 13.2.6.4.8, an end tag whose tag name is
    // "script")
    enum class Stop { Pause, Eof, Script };
    Stop runSome(Node** script) {
        for (;;) {
            tok_.allowCData = !open_.empty() && adjustedCurrent()->ns != HTML;
            Token t = tok_.next();
            if (t.kind == Token::Pause) return Stop::Pause;
            bool done = t.kind == Token::Eof;
            dispatch(t);
            if (done) return Stop::Eof;
            if (scriptDone_) {
                *script = scriptDone_;
                scriptDone_ = nullptr;
                return Stop::Script;
            }
        }
    }

    void run() {
        tok_.allowCData = !open_.empty() && adjustedCurrent()->ns != HTML;
        for (;;) {
            Token t = tok_.next();
            bool done = t.kind == Token::Eof;
            dispatch(t);
            if (done) break;
            tok_.allowCData = !open_.empty() && adjustedCurrent()->ns != HTML;
        }
        fillSelectedContent(doc_.root.get());
    }

    // The fragment parsing algorithm (13.4): the context element decides the tokenizer state and insertion mode
    void setFragmentContext(const Node* context, bool quirks) {
        context_ = context;
        quirks_ = quirks;
        if (context->ns == HTML) {
            const std::string& n = context->name;
            if (among(n, {"title", "textarea"})) tok_.state = Tokenizer::RCData;
            else if (among(n, {"style", "xmp", "iframe", "noembed", "noframes"})) tok_.state = Tokenizer::RawText;
            else if (n == "noscript" && scripting_) tok_.state = Tokenizer::RawText;
            else if (n == "script") tok_.state = Tokenizer::ScriptData;
            else if (n == "plaintext") tok_.state = Tokenizer::PlainText;
        }
        Node* html = append(doc_.root.get(), element("html", HTML));
        open_.push_back(html);
        if (context->ns == HTML && context->name == "template") templateModes_.push_back(Mode::InTemplate);
        resetInsertionMode();
        for (const Node* n = context; n; n = n->parent)
            if (n->ns == HTML && n->name == "form") {
                form_ = const_cast<Node*>(n);
                break;
            }
    }

    bool quirks() const { return quirks_; }
    bool doctypeHasIds = false;  // the DOCTYPE token had a public or system identifier (for the tree tests' dump)

private:
    Tokenizer tok_;
    Document& doc_;
    bool scripting_;
    ParseSink* sink_ = nullptr;
    Node* scriptDone_ = nullptr;                   // (runSome: the script element whose end tag came)
    std::unordered_map<Node*, Node*> anchors_;     // (continueAfter: what is inserted into one of these goes before)
    Node* existingBody_ = nullptr;                 // (continueAfter: the body the document has)
    Mode mode_ = Mode::Initial, original_ = Mode::Initial;
    std::vector<Mode> templateModes_;
    std::vector<Node*> open_;  // the stack of open elements: [0] is the bottom (html)
    struct Formatting {
        Node* el;  // null: a marker
        std::string name;
        std::vector<std::pair<std::string, std::string>> attrs;
    };
    std::vector<Formatting> active_;
    Node* head_ = nullptr;
    Node* form_ = nullptr;
    bool framesetOk_ = true, fosterParenting_ = false, ignoreNextLF_ = false, quirks_ = false;
    std::string pendingTableText_;
    const Node* context_ = nullptr;
    std::vector<std::unique_ptr<Node>> detached_;  // elements taken off the tree while the algorithm still names them

    // A select's <selectedcontent> shows a copy of its selected option's content (HTML 4.10.7, "maybe clone an option
    // into selectedcontent", run as the parser pops each option). Done once the tree is built, which comes to the same:
    // the selected option is the last one with the selected attribute, else the first one not disabled.
    static void fillSelectedContent(Node* root) {
        std::vector<Node*> st{root};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->content) st.push_back(n->content.get());
            for (auto& k : n->kids) st.push_back(k.get());
            if (!isHtml(n, "select") || n->attr("multiple")) continue;
            Node* target = nullptr;
            Node *firstEnabled = nullptr, *lastSelected = nullptr;
            std::vector<Node*> walk;
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) walk.push_back(it->get());
            while (!walk.empty()) {
                Node* d = walk.back();
                walk.pop_back();
                if (isHtml(d, "select")) continue;  // a nested select keeps its own
                if (!target && isHtml(d, "selectedcontent")) target = d;
                if (isHtml(d, "option")) {
                    bool disabled = d->attr("disabled") || (d->parent && isHtml(d->parent, "optgroup") && d->parent->attr("disabled"));
                    if (!firstEnabled && !disabled) firstEnabled = d;
                    if (d->attr("selected")) lastSelected = d;
                }
                for (auto it = d->kids.rbegin(); it != d->kids.rend(); ++it) walk.push_back(it->get());
            }
            Node* option = lastSelected ? lastSelected : firstEnabled;
            if (!target || !option) continue;
            target->kids.clear();
            for (auto& k : option->kids) append(target, cloneTree(k.get()));
        }
    }
    static std::unique_ptr<Node> cloneTree(const Node* src) {
        auto n = std::make_unique<Node>();
        n->type = src->type;
        n->name = src->name;
        n->text = src->text;
        n->ns = src->ns;
        n->attrs = src->attrs;
        if (src->content) n->content = cloneTree(src->content.get());
        for (auto& k : src->kids) append(n.get(), cloneTree(k.get()));
        return n;
    }

    // ---- nodes
    static std::unique_ptr<Node> element(std::string_view name, uint8_t ns) {
        auto n = std::make_unique<Node>();
        n->type = Node::T::Element;
        n->name = std::string(name);
        n->ns = ns;
        if (ns == HTML && name == "template") {
            n->content = std::make_unique<Node>();
            n->content->type = Node::T::Element;
            n->content->name = "#document-fragment";
        }
        return n;
    }
    static Node* append(Node* parent, std::unique_ptr<Node> n) { return parent->append(std::move(n)); }  // (not in the tree yet)
    // Into the tree: told to the host of a document a script feeds
    Node* appendChild(Node* parent, std::unique_ptr<Node> n) { return insertAt({parent, placeIndex(parent)}, std::move(n)); }
    size_t placeIndex(Node* parent) const {  // (continueAfter: before the anchor of one of the script's ancestors)
        auto a = anchors_.find(parent);
        if (a == anchors_.end() || !a->second || a->second->parent != parent) return parent->kids.size();
        return indexOf(a->second);
    }
    void addAttribute(Node* el, const std::pair<std::string, std::string>& a) {
        if (sink_) sink_->attributeAdded(el, a.first, a.second);
        else el->attrs.push_back(a);
    }
    static size_t indexOf(const Node* n) {
        auto& k = n->parent->kids;
        for (size_t i = 0; i < k.size(); ++i)
            if (k[i].get() == n) return i;
        return k.size();
    }
    std::unique_ptr<Node> detach(Node* n) {
        Node* p = n->parent;
        if (!p) return nullptr;
        size_t i = indexOf(n);
        if (sink_) sink_->removing(p, i);
        std::unique_ptr<Node> u = std::move(p->kids[i]);
        p->kids.erase(p->kids.begin() + i);
        u->parent = nullptr;
        return u;
    }
    // A template's insertion place is its contents; a declarative shadow root on the stack is a place itself
    static Node* contentsOf(Node* n) { return n->content ? n->content.get() : n; }
    static bool isTemplate(const Node* n) { return (n->ns == HTML && n->name == "template") || n->isShadowRoot(); }
    static bool isHtml(const Node* n, std::string_view name) { return n->ns == HTML && n->name == name; }
    static bool isHtmlAmong(const Node* n, std::initializer_list<std::string_view> names) { return n->ns == HTML && among(n->name, names); }

    Node* current() const { return open_.back(); }
    // The adjusted current node (13.2.4.1): the context element in place of the html element of a fragment
    const Node* adjustedCurrent() const { return context_ && open_.size() == 1 ? context_ : open_.back(); }

    struct Place {
        Node* parent;
        size_t index;
    };
    // The appropriate place for inserting a node (13.2.6.1), with foster parenting
    Place appropriatePlace(Node* overrideTarget = nullptr) {
        Node* target = overrideTarget ? overrideTarget : current();
        if (open_.size() >= kMaxDepth && !overrideTarget) target = open_[kMaxDepth - 1];
        Place p{target, placeIndex(target)};
        if (fosterParenting_ && isHtmlAmong(target, {"table", "tbody", "tfoot", "thead", "tr"})) {
            long lastTemplate = -1, lastTable = -1;
            for (long i = (long)open_.size() - 1; i >= 0; --i) {
                if (lastTemplate < 0 && isTemplate(open_[i])) lastTemplate = i;
                if (lastTable < 0 && isHtml(open_[i], "table")) lastTable = i;
            }
            if (lastTemplate >= 0 && (lastTable < 0 || lastTemplate > lastTable)) {
                Node* c = contentsOf(open_[lastTemplate]);
                return {c, c->kids.size()};
            }
            if (lastTable < 0) return {open_[0], placeIndex(open_[0])};
            Node* table = open_[lastTable];
            if (table->parent) return {table->parent, indexOf(table)};
            Node* prev = open_[lastTable - 1];
            return {prev, placeIndex(prev)};
        }
        if (isTemplate(target)) {
            Node* c = contentsOf(target);
            return {c, c->kids.size()};
        }
        return p;
    }
    Node* insertAt(Place p, std::unique_ptr<Node> n) {
        n->parent = p.parent;
        p.parent->kids.insert(p.parent->kids.begin() + p.index, std::move(n));
        if (sink_) sink_->inserted(p.parent, p.index);
        return p.parent->kids[p.index].get();
    }
    // Insert an element for a token (13.2.6.1) in a namespace, pushed onto the stack of open elements
    Node* insertElement(const Token& t, uint8_t ns = HTML, bool push = true) {
        auto e = element(t.name, ns);
        e->attrs = t.attrs;
        Node* n = insertAt(appropriatePlace(), std::move(e));
        if (push) open_.push_back(n);
        return n;
    }
    Node* insertElement(std::string_view name) {
        Token t;
        t.kind = Token::StartTag;
        t.name = std::string(name);
        return insertElement(t);
    }
    void insertComment(const Token& t, Node* at = nullptr) {
        auto n = std::make_unique<Node>();
        n->type = Node::T::Comment;
        n->text = t.data;
        if (at) appendChild(at, std::move(n));
        else insertAt(appropriatePlace(), std::move(n));
    }
    // Insert characters (13.2.6.1): onto the text node before the insertion place, or as a new one
    void insertText(std::string_view s) {
        if (s.empty()) return;
        Place p = appropriatePlace();
        if (p.parent->type == Node::T::Document) return;
        if (p.index > 0 && p.parent->kids[p.index - 1]->type == Node::T::Text) {
            p.parent->kids[p.index - 1]->text += s;
            if (sink_) sink_->textAppended(p.parent->kids[p.index - 1].get());
            return;
        }
        auto n = std::make_unique<Node>();
        n->type = Node::T::Text;
        n->text = std::string(s);
        insertAt(p, std::move(n));
    }

    // ---- the stack of open elements (13.2.4.3)
    bool inScope(std::string_view name, int kind = 0) const {  // 0 default, 1 list item, 2 button, 3 table, 4 select
        for (size_t i = open_.size(); i-- > 0;) {
            const Node* n = open_[i];
            if (n->ns == HTML && n->name == name) return true;
            if (kind == 4) {
                if (!isHtmlAmong(n, {"optgroup", "option"})) return false;
                continue;
            }
            if (kind == 3) {
                if (isHtmlAmong(n, {"html", "table"}) || isTemplate(n)) return false;
                continue;
            }
            if (isScopeBoundary(n)) return false;
            if (kind == 1 && isHtmlAmong(n, {"ol", "ul"})) return false;
            if (kind == 2 && isHtml(n, "button")) return false;
        }
        return false;
    }
    bool inScopeAny(std::initializer_list<std::string_view> names, int kind = 0) const {
        for (auto n : names)
            if (inScope(n, kind)) return true;
        return false;
    }
    bool inScopeNode(const Node* target) const {
        for (size_t i = open_.size(); i-- > 0;) {
            if (open_[i] == target) return true;
            if (isScopeBoundary(open_[i])) return false;
        }
        return false;
    }
    static bool isScopeBoundary(const Node* n) {
        if (n->ns == HTML) return among(n->name, {"applet", "caption", "html", "table", "td", "th", "marquee", "object", "select"}) || isTemplate(n);
        if (n->ns == MATHML) return among(n->name, {"mi", "mo", "mn", "ms", "mtext", "annotation-xml"});
        return among(n->name, {"foreignobject", "desc", "title"});
    }
    static bool isSpecial(const Node* n) {
        if (n->isShadowRoot()) return true;
        if (n->ns == HTML)
            return among(n->name, {"address", "applet", "area", "article", "aside", "base", "basefont", "bgsound", "blockquote", "body", "br",
                                   "button", "caption", "center", "col", "colgroup", "dd", "details", "dir", "div", "dl", "dt", "embed",
                                   "fieldset", "figcaption", "figure", "footer", "form", "frame", "frameset", "h1", "h2", "h3", "h4", "h5",
                                   "h6", "head", "header", "hgroup", "hr", "html", "iframe", "img", "input", "keygen", "li", "link",
                                   "listing", "main", "marquee", "menu", "meta", "nav", "noembed", "noframes", "noscript", "object", "ol",
                                   "p", "param", "plaintext", "pre", "script", "search", "section", "select", "source", "style",
                                   "summary", "table", "tbody", "td", "template", "textarea", "tfoot", "th", "thead", "title", "tr",
                                   "track", "ul", "wbr", "xmp"});
        if (n->ns == MATHML) return among(n->name, {"mi", "mo", "mn", "ms", "mtext", "annotation-xml"});
        return among(n->name, {"foreignobject", "desc", "title"});
    }
    void popUntil(std::string_view name) {  // pops up to and including the HTML element of that name
        while (!open_.empty()) {
            Node* n = open_.back();
            open_.pop_back();
            if (n->ns == HTML && n->name == name) return;
        }
    }
    void popUntilAny(std::initializer_list<std::string_view> names) {
        while (!open_.empty()) {
            Node* n = open_.back();
            open_.pop_back();
            if (isHtmlAmong(n, names)) return;
        }
    }
    void popUntilNode(const Node* target) {
        while (!open_.empty()) {
            Node* n = open_.back();
            open_.pop_back();
            if (n == target) return;
        }
    }
    void popUntilTemplate() {
        while (!open_.empty()) {
            Node* n = open_.back();
            open_.pop_back();
            if (isTemplate(n)) return;
        }
    }
    bool templateOnStack() const {
        for (Node* n : open_)
            if (isTemplate(n)) return true;
        return false;
    }
    void removeFromStack(const Node* n) {
        auto it = std::find(open_.begin(), open_.end(), n);
        if (it != open_.end()) open_.erase(it);
    }
    void generateImpliedEndTags(std::string_view except = {}) {
        while (isHtmlAmong(current(), {"dd", "dt", "li", "optgroup", "option", "p", "rb", "rp", "rt", "rtc"}) && current()->name != except)
            open_.pop_back();
    }
    void generateAllImpliedEndTags() {
        while (isHtmlAmong(current(), {"caption", "colgroup", "dd", "dt", "li", "optgroup", "option", "p", "rb", "rp", "rt", "rtc",
                                       "tbody", "td", "tfoot", "th", "thead", "tr"}))
            open_.pop_back();
    }
    void closeP() {
        generateImpliedEndTags("p");
        popUntil("p");
    }
    void closePInButtonScope() {
        if (inScope("p", 2)) closeP();
    }
    void clearStackBackTo(std::initializer_list<std::string_view> names) {
        while (!(isHtmlAmong(current(), names) || isTemplate(current()) || isHtml(current(), "html"))) open_.pop_back();
    }

    // ---- the list of active formatting elements (13.2.4.3)
    void pushFormatting(Node* el, const Token& t) {
        int same = 0;
        size_t earliest = active_.size();
        for (size_t i = active_.size(); i-- > 0;) {
            const Formatting& f = active_[i];
            if (!f.el) break;
            if (f.name != t.name || f.el->ns != el->ns || f.attrs.size() != t.attrs.size()) continue;
            bool sameAttrs = true;
            for (auto& a : t.attrs) {
                bool found = false;
                for (auto& b : f.attrs)
                    if (a == b) found = true;
                sameAttrs &= found;
            }
            if (sameAttrs) {
                ++same;
                earliest = i;
            }
        }
        if (same >= 3) active_.erase(active_.begin() + earliest);  // the Noah's Ark clause
        active_.push_back({el, t.name, t.attrs});
    }
    void pushMarker() { active_.push_back({nullptr, {}, {}}); }
    void clearFormattingToMarker() {
        while (!active_.empty()) {
            bool marker = !active_.back().el;
            active_.pop_back();
            if (marker) return;
        }
    }
    long formattingIndex(const Node* el) const {
        for (size_t i = active_.size(); i-- > 0;)
            if (active_[i].el == el) return (long)i;
        return -1;
    }
    bool onStack(const Node* el) const { return std::find(open_.begin(), open_.end(), el) != open_.end(); }
    void reconstructFormatting() {
        if (active_.empty()) return;
        size_t i = active_.size() - 1;
        if (!active_[i].el || onStack(active_[i].el)) return;
        while (i > 0) {
            --i;
            if (!active_[i].el || onStack(active_[i].el)) {
                ++i;
                break;
            }
        }
        for (; i < active_.size(); ++i) {
            Token t;
            t.kind = Token::StartTag;
            t.name = active_[i].name;
            t.attrs = active_[i].attrs;
            active_[i].el = insertElement(t);
        }
    }

    // The adoption agency algorithm (13.2.6.4.7). Returns false when the token is to be treated as "any other end tag".
    bool adoptionAgency(const std::string& subject) {
        if (isHtml(current(), subject) && formattingIndex(current()) < 0) {
            open_.pop_back();
            return true;
        }
        for (int outer = 0; outer < 8; ++outer) {
            long fi = -1;
            for (size_t i = active_.size(); i-- > 0;) {
                if (!active_[i].el) break;
                if (active_[i].name == subject) {
                    fi = (long)i;
                    break;
                }
            }
            if (fi < 0) return false;
            Formatting fe = active_[fi];
            Node* formatting = fe.el;
            auto stackIt = std::find(open_.begin(), open_.end(), formatting);
            if (stackIt == open_.end()) {
                active_.erase(active_.begin() + fi);
                return true;
            }
            if (!inScopeNode(formatting)) return true;
            size_t fs = stackIt - open_.begin();
            Node* furthest = nullptr;
            size_t furthestIndex = 0;
            for (size_t i = fs + 1; i < open_.size(); ++i)
                if (isSpecial(open_[i])) {
                    furthest = open_[i];
                    furthestIndex = i;
                    break;
                }
            if (!furthest) {
                open_.resize(fs);
                active_.erase(active_.begin() + fi);
                return true;
            }
            Node* commonAncestor = open_[fs - 1];
            size_t bookmark = (size_t)fi;
            Node* node = furthest;
            Node* last = furthest;
            size_t nodeIndex = furthestIndex;
            for (int inner = 1;; ++inner) {
                --nodeIndex;
                node = open_[nodeIndex];
                if (node == formatting) break;
                long ni = formattingIndex(node);
                if (inner > 3 && ni >= 0) {
                    active_.erase(active_.begin() + ni);
                    if ((size_t)ni < bookmark) --bookmark;
                    if (ni < fi) --fi;
                    ni = -1;
                }
                if (ni < 0) {
                    open_.erase(open_.begin() + nodeIndex);
                    continue;
                }
                auto fresh = element(active_[ni].name, HTML);
                fresh->attrs = active_[ni].attrs;
                Node* raw = fresh.get();
                detached_.push_back(std::move(fresh));
                active_[ni].el = raw;
                open_[nodeIndex] = raw;
                node = raw;
                if (last == furthest) bookmark = (size_t)ni + 1;
                std::unique_ptr<Node> moved = last->parent ? detach(last) : takeDetached(last);
                appendChild(node, std::move(moved));
                last = node;
            }
            std::unique_ptr<Node> lastOwned = last->parent ? detach(last) : takeDetached(last);
            insertAt(appropriatePlace(commonAncestor), std::move(lastOwned));
            auto fresh = element(fe.name, HTML);
            fresh->attrs = fe.attrs;
            Node* raw = fresh.get();
            while (!furthest->kids.empty()) {
                std::unique_ptr<Node> k = detach(furthest->kids.front().get());
                appendChild(raw, std::move(k));
            }
            appendChild(furthest, std::move(fresh));
            active_.erase(active_.begin() + fi);
            if (bookmark > (size_t)fi) --bookmark;
            active_.insert(active_.begin() + std::min(bookmark, active_.size()), Formatting{raw, fe.name, fe.attrs});
            open_.erase(std::find(open_.begin(), open_.end(), formatting));
            auto fit = std::find(open_.begin(), open_.end(), furthest);
            open_.insert(fit + 1, raw);
        }
        return true;
    }
    std::unique_ptr<Node> takeDetached(Node* n) {
        for (auto it = detached_.begin(); it != detached_.end(); ++it)
            if (it->get() == n) {
                std::unique_ptr<Node> u = std::move(*it);
                detached_.erase(it);
                return u;
            }
        return nullptr;
    }

    // ---- reset the insertion mode appropriately (13.2.4.1)
    void resetInsertionMode() {
        for (size_t i = open_.size(); i-- > 0;) {
            bool last = i == 0;
            const Node* node = last && context_ ? context_ : open_[i];
            if (node->ns != HTML && !node->isShadowRoot()) {  // only HTML elements pick a mode
                if (last) break;
                continue;
            }
            const std::string& n = node->name;
            if ((n == "td" || n == "th") && !last) return void(mode_ = Mode::InCell);
            if (n == "tr") return void(mode_ = Mode::InRow);
            if (n == "tbody" || n == "thead" || n == "tfoot") return void(mode_ = Mode::InTableBody);
            if (n == "caption") return void(mode_ = Mode::InCaption);
            if (n == "colgroup") return void(mode_ = Mode::InColumnGroup);
            if (n == "table") return void(mode_ = Mode::InTable);
            if (isTemplate(node)) return void(mode_ = templateModes_.empty() ? Mode::InBody : templateModes_.back());
            if (n == "head" && !last) return void(mode_ = Mode::InHead);
            if (n == "body") return void(mode_ = Mode::InBody);
            if (n == "frameset") return void(mode_ = Mode::InFrameset);
            if (n == "html") return void(mode_ = head_ ? Mode::AfterHead : Mode::BeforeHead);
            if (last) return void(mode_ = Mode::InBody);
        }
        mode_ = Mode::InBody;
    }

    // ---- the tree construction dispatcher (13.2.6)
    static bool isMathmlTextIntegrationPoint(const Node* n) { return n->ns == MATHML && among(n->name, {"mi", "mo", "mn", "ms", "mtext"}); }
    static bool isHtmlIntegrationPoint(const Node* n) {
        if (n->ns == MATHML && n->name == "annotation-xml") {
            const std::string* enc = n->attr("encoding");
            return enc && (equalsIgnoreCase(*enc, "text/html") || equalsIgnoreCase(*enc, "application/xhtml+xml"));
        }
        return n->ns == SVG && among(n->name, {"foreignobject", "desc", "title"});
    }
    void dispatch(Token& t) {
        if (ignoreNextLF_) {
            ignoreNextLF_ = false;
            if (t.kind == Token::Characters && !t.data.empty() && t.data[0] == '\n') {
                t.data.erase(0, 1);
                if (t.data.empty()) return;
            }
        }
        for (int guard = 0; guard < 64; ++guard) {
            bool again;
            const Node* ac = open_.empty() ? nullptr : adjustedCurrent();
            bool html = !ac || ac->ns == HTML || ac->isShadowRoot() || t.kind == Token::Eof ||
                        (isMathmlTextIntegrationPoint(ac) && ((t.kind == Token::StartTag && t.name != "mglyph" && t.name != "malignmark") || t.kind == Token::Characters)) ||
                        (ac->ns == MATHML && ac->name == "annotation-xml" && t.kind == Token::StartTag && t.name == "svg") ||
                        (isHtmlIntegrationPoint(ac) && (t.kind == Token::StartTag || t.kind == Token::Characters));
            again = html ? step(t) : foreignContent(t);
            if (!again) return;
        }
    }
    bool step(Token& t) {
        switch (mode_) {
            case Mode::Initial: return initial(t);
            case Mode::BeforeHtml: return beforeHtml(t);
            case Mode::BeforeHead: return beforeHead(t);
            case Mode::InHead: return inHead(t);
            case Mode::InHeadNoscript: return inHeadNoscript(t);
            case Mode::AfterHead: return afterHead(t);
            case Mode::InBody: return inBody(t);
            case Mode::Text: return text(t);
            case Mode::InTable: return inTable(t);
            case Mode::InTableText: return inTableText(t);
            case Mode::InCaption: return inCaption(t);
            case Mode::InColumnGroup: return inColumnGroup(t);
            case Mode::InTableBody: return inTableBody(t);
            case Mode::InRow: return inRow(t);
            case Mode::InCell: return inCell(t);
            case Mode::InTemplate: return inTemplate(t);
            case Mode::AfterBody: return afterBody(t);
            case Mode::InFrameset: return inFrameset(t);
            case Mode::AfterFrameset: return afterFrameset(t);
            case Mode::AfterAfterBody: return afterAfterBody(t);
            case Mode::AfterAfterFrameset: return afterAfterFrameset(t);
        }
        return false;
    }
    // Character tokens come as runs; where whitespace is treated apart, the run is split
    static size_t leadingWs(std::string_view s) {
        size_t i = 0;
        while (i < s.size() && isWs(s[i])) ++i;
        return i;
    }
    // Takes the whitespace at the start of a character token for `use`; true when characters are left
    template <class F>
    bool splitWs(Token& t, F&& use) {
        size_t n = leadingWs(t.data);
        if (n) use(std::string_view(t.data).substr(0, n));
        t.data.erase(0, n);
        return !t.data.empty();
    }
    static bool isStart(const Token& t, std::initializer_list<std::string_view> names) { return t.kind == Token::StartTag && among(t.name, names); }
    static bool isEnd(const Token& t, std::initializer_list<std::string_view> names) { return t.kind == Token::EndTag && among(t.name, names); }

    // 13.2.6.4.1
    bool initial(Token& t) {
        if (t.kind == Token::Characters && !splitWs(t, [](std::string_view) {})) return false;
        if (t.kind == Token::Comment) {
            insertComment(t, doc_.root.get());
            return false;
        }
        if (t.kind == Token::Doctype) {  // (a DocumentType node goes at the end of the document's children)
            auto n = std::make_unique<Node>();
            n->type = Node::T::Doctype;
            n->name = t.name;
            n->text = doctype_text(t.publicId, t.systemId);
            appendChild(doc_.root.get(), std::move(n));
            doctypeHasIds = t.hasPublic || t.hasSystem;
            quirks_ = quirksFor(t);
            mode_ = Mode::BeforeHtml;
            return false;
        }
        quirks_ = true;  // no DOCTYPE
        mode_ = Mode::BeforeHtml;
        return true;
    }
    static bool quirksFor(const Token& t) {
        if (t.forceQuirks || t.name != "html") return true;
        const std::string& pub = t.publicId;
        const std::string& sys = t.systemId;
        if (t.hasPublic && (equalsIgnoreCase(pub, "-//W3O//DTD W3 HTML Strict 3.0//EN//") || equalsIgnoreCase(pub, "-/W3C/DTD HTML 4.0 Transitional/EN") ||
                            equalsIgnoreCase(pub, "HTML")))
            return true;
        if (t.hasSystem && equalsIgnoreCase(sys, "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd")) return true;
        static const char* const prefixes[] = {
            "+//Silmaril//dtd html Pro v0r11 19970101//", "-//AS//DTD HTML 3.0 asWedit + extensions//", "-//AdvaSoft Ltd//DTD HTML 3.0 asWedit + extensions//",
            "-//IETF//DTD HTML 2.0 Level 1//", "-//IETF//DTD HTML 2.0 Level 2//", "-//IETF//DTD HTML 2.0 Strict Level 1//",
            "-//IETF//DTD HTML 2.0 Strict Level 2//", "-//IETF//DTD HTML 2.0 Strict//", "-//IETF//DTD HTML 2.0//", "-//IETF//DTD HTML 2.1E//",
            "-//IETF//DTD HTML 3.0//", "-//IETF//DTD HTML 3.2 Final//", "-//IETF//DTD HTML 3.2//", "-//IETF//DTD HTML 3//",
            "-//IETF//DTD HTML Level 0//", "-//IETF//DTD HTML Level 1//", "-//IETF//DTD HTML Level 2//", "-//IETF//DTD HTML Level 3//",
            "-//IETF//DTD HTML Strict Level 0//", "-//IETF//DTD HTML Strict Level 1//", "-//IETF//DTD HTML Strict Level 2//",
            "-//IETF//DTD HTML Strict Level 3//", "-//IETF//DTD HTML Strict//", "-//IETF//DTD HTML//", "-//Metrius//DTD Metrius Presentational//",
            "-//Microsoft//DTD Internet Explorer 2.0 HTML Strict//", "-//Microsoft//DTD Internet Explorer 2.0 HTML//",
            "-//Microsoft//DTD Internet Explorer 2.0 Tables//", "-//Microsoft//DTD Internet Explorer 3.0 HTML Strict//",
            "-//Microsoft//DTD Internet Explorer 3.0 HTML//", "-//Microsoft//DTD Internet Explorer 3.0 Tables//", "-//Netscape Comm. Corp.//DTD HTML//",
            "-//Netscape Comm. Corp.//DTD Strict HTML//", "-//O'Reilly and Associates//DTD HTML 2.0//", "-//O'Reilly and Associates//DTD HTML Extended 1.0//",
            "-//O'Reilly and Associates//DTD HTML Extended Relaxed 1.0//", "-//SQ//DTD HTML 2.0 HoTMetaL + extensions//",
            "-//SoftQuad Software//DTD HoTMetaL PRO 6.0::19990601::extensions to HTML 4.0//",
            "-//SoftQuad//DTD HoTMetaL PRO 4.0::19971010::extensions to HTML 4.0//", "-//Spyglass//DTD HTML 2.0 Extended//",
            "-//Sun Microsystems Corp.//DTD HotJava HTML//", "-//Sun Microsystems Corp.//DTD HotJava Strict HTML//", "-//W3C//DTD HTML 3 1995-03-24//",
            "-//W3C//DTD HTML 3.2 Draft//", "-//W3C//DTD HTML 3.2 Final//", "-//W3C//DTD HTML 3.2//", "-//W3C//DTD HTML 3.2S Draft//",
            "-//W3C//DTD HTML 4.0 Frameset//", "-//W3C//DTD HTML 4.0 Transitional//", "-//W3C//DTD HTML Experimental 19960712//",
            "-//W3C//DTD HTML Experimental 970421//", "-//W3C//DTD W3 HTML//", "-//W3O//DTD W3 HTML 3.0//", "-//WebTechs//DTD Mozilla HTML 2.0//",
            "-//WebTechs//DTD Mozilla HTML//"};
        if (t.hasPublic)
            for (const char* p : prefixes)
                if (startsIgnoreCase(pub, p)) return true;
        if (t.hasPublic && !t.hasSystem && (startsIgnoreCase(pub, "-//W3C//DTD HTML 4.01 Frameset//") || startsIgnoreCase(pub, "-//W3C//DTD HTML 4.01 Transitional//")))
            return true;
        return false;  // limited quirks (XHTML 1.0 Transitional and the like) is laid out as no quirks here
    }
    // 13.2.6.4.2
    bool beforeHtml(Token& t) {
        if (t.kind == Token::Doctype) return false;
        if (t.kind == Token::Comment) {
            insertComment(t, doc_.root.get());
            return false;
        }
        if (t.kind == Token::Characters && !splitWs(t, [](std::string_view) {})) return false;
        if (isStart(t, {"html"})) {
            auto e = element("html", HTML);
            e->attrs = t.attrs;
            open_.push_back(appendChild(doc_.root.get(), std::move(e)));
            mode_ = Mode::BeforeHead;
            return false;
        }
        if (t.kind == Token::EndTag && !among(t.name, {"head", "body", "html", "br"})) return false;
        open_.push_back(appendChild(doc_.root.get(), element("html", HTML)));
        mode_ = Mode::BeforeHead;
        return true;
    }
    // 13.2.6.4.3
    bool beforeHead(Token& t) {
        if (t.kind == Token::Characters && !splitWs(t, [](std::string_view) {})) return false;
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"head"})) {
            head_ = insertElement(t);
            mode_ = Mode::InHead;
            return false;
        }
        if (t.kind == Token::EndTag && !among(t.name, {"head", "body", "html", "br"})) return false;
        head_ = insertElement("head");
        mode_ = Mode::InHead;
        return true;
    }
    void genericText(Token& t, Tokenizer::State state) {
        insertElement(t);
        tok_.state = state;
        original_ = mode_;
        mode_ = Mode::Text;
    }
    // 13.2.6.4.4
    bool inHead(Token& t) {
        if (t.kind == Token::Characters && !splitWs(t, [&](std::string_view s) { insertText(s); })) return false;
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"base", "basefont", "bgsound", "link", "meta"})) {
            insertElement(t);
            open_.pop_back();
            return false;
        }
        if (isStart(t, {"title"})) {
            genericText(t, Tokenizer::RCData);
            return false;
        }
        if ((isStart(t, {"noscript"}) && scripting_) || isStart(t, {"noframes", "style"})) {
            genericText(t, Tokenizer::RawText);
            return false;
        }
        if (isStart(t, {"noscript"})) {
            insertElement(t);
            mode_ = Mode::InHeadNoscript;
            return false;
        }
        if (isStart(t, {"script"})) {
            genericText(t, Tokenizer::ScriptData);
            doc_.scriptPlaces[current()] = {tok_.line(), tok_.column()};  // (the start tag has just been read: its text starts here)
            return false;
        }
        if (isEnd(t, {"head"})) {
            open_.pop_back();
            mode_ = Mode::AfterHead;
            return false;
        }
        if (isStart(t, {"template"})) {
            startTemplate(t);
            return false;
        }
        if (isEnd(t, {"template"})) {
            if (!templateOnStack()) return false;
            generateAllImpliedEndTags();
            popUntilTemplate();
            clearFormattingToMarker();
            if (!templateModes_.empty()) templateModes_.pop_back();
            resetInsertionMode();
            return false;
        }
        if (isStart(t, {"head"}) || (t.kind == Token::EndTag && !among(t.name, {"body", "html", "br"}))) return false;
        open_.pop_back();
        mode_ = Mode::AfterHead;
        return true;
    }
    // A template start tag; with shadowrootmode it makes a declarative shadow root of the element it is in
    // (HTML 13.2.6.4.4), whose tree the template's content goes into
    void startTemplate(Token& t) {
        const std::string* modeAttr = t.attr("shadowrootmode");
        Node* host = current();
        if (modeAttr && (*modeAttr == "open" || *modeAttr == "closed") && host->type == Node::T::Element && !isHtml(host, "html") &&
            !host->shadow && !host->isShadowRoot() && open_.size() < kMaxDepth) {
            host->shadow = element("#shadow-root", HTML);
            host->shadow->parent = host;
            host->shadow->attrs.push_back({"mode", *modeAttr});
            ++g_shadowRoots;
            open_.push_back(host->shadow.get());
        } else
            insertElement(t);
        pushMarker();
        framesetOk_ = false;
        mode_ = Mode::InTemplate;
        templateModes_.push_back(Mode::InTemplate);
    }
    // 13.2.6.4.5 (scripting disabled only)
    bool inHeadNoscript(Token& t) {
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isEnd(t, {"noscript"})) {
            open_.pop_back();
            mode_ = Mode::InHead;
            return false;
        }
        if (t.kind == Token::Characters) {
            if (!splitWs(t, [&](std::string_view s) { insertText(s); })) return false;
        } else if (t.kind == Token::Comment || isStart(t, {"basefont", "bgsound", "link", "meta", "noframes", "style"}))
            return inHead(t);
        else if (isStart(t, {"head", "noscript"}) || (t.kind == Token::EndTag && t.name != "br"))
            return false;
        open_.pop_back();
        mode_ = Mode::InHead;
        return true;
    }
    // 13.2.6.4.6
    bool afterHead(Token& t) {
        if (t.kind == Token::Characters && !splitWs(t, [&](std::string_view s) { insertText(s); })) return false;
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"body"})) {
            if (existingBody_) return enterExistingBody(&t);
            insertElement(t);
            framesetOk_ = false;
            mode_ = Mode::InBody;
            return false;
        }
        if (isStart(t, {"frameset"})) {
            insertElement(t);
            mode_ = Mode::InFrameset;
            return false;
        }
        if (isStart(t, {"base", "basefont", "bgsound", "link", "meta", "noframes", "script", "style", "template", "title"})) {
            open_.push_back(head_);
            inHead(t);
            removeFromStack(head_);
            return false;
        }
        if (isEnd(t, {"template"})) return inHead(t);
        if (isStart(t, {"head"}) || (t.kind == Token::EndTag && !among(t.name, {"body", "html", "br"}))) return false;
        if (existingBody_) {
            enterExistingBody(nullptr);
            return true;
        }
        insertElement("body");
        mode_ = Mode::InBody;
        return true;
    }
    // (continueAfter, from a script of the head: the document's body, parsed already, is where the body would be
    // made; what comes goes at its start, and a body tag's attributes are added to it)
    bool enterExistingBody(const Token* bodyTag) {
        Node* body = existingBody_;
        existingBody_ = nullptr;
        if (!anchors_.count(body)) anchors_[body] = body->kids.empty() ? nullptr : body->kids.front().get();
        open_.push_back(body);
        if (bodyTag)
            for (auto& a : bodyTag->attrs)
                if (!body->attr(a.first)) addAttribute(body, a);
        framesetOk_ = false;
        mode_ = Mode::InBody;
        return false;
    }

    // 13.2.6.4.7
    bool inBody(Token& t) {
        switch (t.kind) {
            case Token::Characters: {
                std::string s;
                s.reserve(t.data.size());
                for (char c : t.data)
                    if (c != 0) s += c;
                if (s.empty()) return false;
                reconstructFormatting();
                insertText(s);
                if (leadingWs(s) != s.size()) framesetOk_ = false;
                return false;
            }
            case Token::Comment: insertComment(t); return false;
            case Token::Doctype: return false;
            case Token::Eof:
                if (!templateModes_.empty()) return inTemplate(t);
                return false;
            case Token::StartTag: return inBodyStart(t);
            case Token::EndTag: return inBodyEnd(t);
        }
        return false;
    }
    bool inBodyStart(Token& t) {
        const std::string& n = t.name;
        if (n == "html") {
            if (templateOnStack()) return false;
            for (auto& a : t.attrs)
                if (!open_[0]->attr(a.first)) addAttribute(open_[0], a);
            return false;
        }
        if (among(n, {"base", "basefont", "bgsound", "link", "meta", "noframes", "script", "style", "template", "title"})) return inHead(t);
        if (n == "body") {
            if (open_.size() == 1 || !isHtml(open_[1], "body") || templateOnStack()) return false;
            framesetOk_ = false;
            for (auto& a : t.attrs)
                if (!open_[1]->attr(a.first)) addAttribute(open_[1], a);
            return false;
        }
        if (n == "frameset") {
            if (open_.size() == 1 || !isHtml(open_[1], "body") || !framesetOk_) return false;
            detached_.push_back(detach(open_[1]));
            open_.resize(1);
            insertElement(t);
            mode_ = Mode::InFrameset;
            return false;
        }
        if (among(n, {"address", "article", "aside", "blockquote", "center", "details", "dialog", "dir", "div", "dl", "fieldset", "figcaption",
                      "figure", "footer", "header", "hgroup", "main", "menu", "nav", "ol", "p", "search", "section", "summary", "ul"})) {
            closePInButtonScope();
            insertElement(t);
            return false;
        }
        if (among(n, {"h1", "h2", "h3", "h4", "h5", "h6"})) {
            closePInButtonScope();
            if (isHtmlAmong(current(), {"h1", "h2", "h3", "h4", "h5", "h6"})) open_.pop_back();
            insertElement(t);
            return false;
        }
        if (n == "pre" || n == "listing") {
            closePInButtonScope();
            insertElement(t);
            ignoreNextLF_ = true;
            framesetOk_ = false;
            return false;
        }
        if (n == "form") {
            if (form_ && !templateOnStack()) return false;
            closePInButtonScope();
            Node* f = insertElement(t);
            if (!templateOnStack()) form_ = f;
            return false;
        }
        if (n == "li" || n == "dd" || n == "dt") {
            framesetOk_ = false;
            for (size_t i = open_.size(); i-- > 0;) {
                Node* node = open_[i];
                bool match = n == "li" ? isHtml(node, "li") : isHtmlAmong(node, {"dd", "dt"});
                if (match) {
                    generateImpliedEndTags(node->name);
                    popUntil(node->name);
                    break;
                }
                if (isSpecial(node) && !isHtmlAmong(node, {"address", "div", "p"})) break;
            }
            closePInButtonScope();
            insertElement(t);
            return false;
        }
        if (n == "plaintext") {
            closePInButtonScope();
            insertElement(t);
            tok_.state = Tokenizer::PlainText;
            return false;
        }
        if (n == "button") {
            if (inScope("button")) {
                generateImpliedEndTags();
                popUntil("button");
            }
            reconstructFormatting();
            insertElement(t);
            framesetOk_ = false;
            return false;
        }
        if (n == "a") {
            for (size_t i = active_.size(); i-- > 0;) {
                if (!active_[i].el) break;
                if (active_[i].name == "a") {
                    Node* a = active_[i].el;
                    if (!adoptionAgency("a")) anyOtherEndTag("a");
                    long fi = formattingIndex(a);
                    if (fi >= 0) active_.erase(active_.begin() + fi);
                    removeFromStack(a);
                    break;
                }
            }
            reconstructFormatting();
            pushFormatting(insertElement(t), t);
            return false;
        }
        if (among(n, {"b", "big", "code", "em", "font", "i", "s", "small", "strike", "strong", "tt", "u"})) {
            reconstructFormatting();
            pushFormatting(insertElement(t), t);
            return false;
        }
        if (n == "nobr") {
            reconstructFormatting();
            if (inScope("nobr")) {
                if (!adoptionAgency("nobr")) anyOtherEndTag("nobr");
                reconstructFormatting();
            }
            pushFormatting(insertElement(t), t);
            return false;
        }
        if (among(n, {"applet", "marquee", "object"})) {
            reconstructFormatting();
            insertElement(t);
            pushMarker();
            framesetOk_ = false;
            return false;
        }
        if (n == "table") {
            if (!quirks_) closePInButtonScope();
            insertElement(t);
            framesetOk_ = false;
            mode_ = Mode::InTable;
            return false;
        }
        if (among(n, {"area", "br", "embed", "img", "keygen", "wbr"})) {
            reconstructFormatting();
            insertElement(t);
            open_.pop_back();
            framesetOk_ = false;
            return false;
        }
        if (n == "input") {
            if (context_ && isHtml(context_, "select")) return false;
            if (inScope("select")) popUntil("select");
            reconstructFormatting();
            insertElement(t);
            open_.pop_back();
            const std::string* type = t.attr("type");
            if (!type || !equalsIgnoreCase(*type, "hidden")) framesetOk_ = false;
            return false;
        }
        if (among(n, {"param", "source", "track"})) {
            insertElement(t);
            open_.pop_back();
            return false;
        }
        if (n == "hr") {
            closePInButtonScope();
            if (inScope("select")) generateImpliedEndTags();
            insertElement(t);
            open_.pop_back();
            framesetOk_ = false;
            return false;
        }
        if (n == "image") {
            t.name = "img";
            return true;
        }
        if (n == "textarea") {
            insertElement(t);
            ignoreNextLF_ = true;
            tok_.state = Tokenizer::RCData;
            original_ = mode_;
            framesetOk_ = false;
            mode_ = Mode::Text;
            return false;
        }
        if (n == "xmp") {
            closePInButtonScope();
            reconstructFormatting();
            framesetOk_ = false;
            genericText(t, Tokenizer::RawText);
            return false;
        }
        if (n == "iframe") {
            framesetOk_ = false;
            genericText(t, Tokenizer::RawText);
            return false;
        }
        if (n == "noembed" || (n == "noscript" && scripting_)) {
            genericText(t, Tokenizer::RawText);
            return false;
        }
        if (n == "select") {
            if (context_ && isHtml(context_, "select")) return false;
            if (inScope("select")) {  // a select in a select ends the first
                popUntil("select");
                return false;
            }
            reconstructFormatting();
            insertElement(t);
            framesetOk_ = false;
            return false;
        }
        if (n == "option" || n == "optgroup") {
            if (inScope("select")) generateImpliedEndTags(n == "option" ? "optgroup" : "");
            else if (isHtml(current(), "option"))
                open_.pop_back();
            reconstructFormatting();
            insertElement(t);
            return false;
        }
        if (n == "rb" || n == "rtc") {
            if (inScope("ruby")) generateImpliedEndTags();
            insertElement(t);
            return false;
        }
        if (n == "rp" || n == "rt") {
            if (inScope("ruby")) generateImpliedEndTags("rtc");
            insertElement(t);
            return false;
        }
        if (n == "math" || n == "svg") {
            reconstructFormatting();
            insertElement(t, n == "math" ? MATHML : SVG);
            if (t.selfClosing) open_.pop_back();
            return false;
        }
        if (among(n, {"caption", "col", "colgroup", "frame", "head", "tbody", "td", "tfoot", "th", "thead", "tr"})) return false;
        reconstructFormatting();
        insertElement(t);
        return false;
    }
    bool inBodyEnd(Token& t) {
        const std::string& n = t.name;
        if (n == "template") return inHead(t);
        if (n == "body" || n == "html") {
            if (!inScope("body")) return false;
            mode_ = Mode::AfterBody;
            return n == "html";
        }
        if (among(n, {"address", "article", "aside", "blockquote", "button", "center", "details", "dialog", "dir", "div", "dl", "fieldset",
                      "figcaption", "figure", "footer", "header", "hgroup", "listing", "main", "menu", "nav", "ol", "pre", "search", "section",
                      "select", "summary", "ul"})) {
            if (!inScope(n)) return false;
            generateImpliedEndTags();
            popUntil(n);
            return false;
        }
        if (n == "form") {
            if (!templateOnStack()) {
                Node* node = form_;
                form_ = nullptr;
                if (!node || !inScopeNode(node)) return false;
                generateImpliedEndTags();
                removeFromStack(node);
            } else {
                if (!inScope("form")) return false;
                generateImpliedEndTags();
                popUntil("form");
            }
            return false;
        }
        if (n == "p") {
            if (!inScope("p", 2)) insertElement("p");
            closeP();
            return false;
        }
        if (n == "li") {
            if (!inScope("li", 1)) return false;
            generateImpliedEndTags("li");
            popUntil("li");
            return false;
        }
        if (n == "dd" || n == "dt") {
            if (!inScope(n)) return false;
            generateImpliedEndTags(n);
            popUntil(n);
            return false;
        }
        if (among(n, {"h1", "h2", "h3", "h4", "h5", "h6"})) {
            if (!inScopeAny({"h1", "h2", "h3", "h4", "h5", "h6"})) return false;
            generateImpliedEndTags();
            popUntilAny({"h1", "h2", "h3", "h4", "h5", "h6"});
            return false;
        }
        if (among(n, {"a", "b", "big", "code", "em", "font", "i", "nobr", "s", "small", "strike", "strong", "tt", "u"})) {
            if (!adoptionAgency(n)) anyOtherEndTag(n);
            return false;
        }
        if (among(n, {"applet", "marquee", "object"})) {
            if (!inScope(n)) return false;
            generateImpliedEndTags();
            popUntil(n);
            clearFormattingToMarker();
            return false;
        }
        if (n == "br") {
            Token b;
            b.kind = Token::StartTag;
            b.name = "br";
            return inBodyStart(b);
        }
        anyOtherEndTag(n);
        return false;
    }
    void anyOtherEndTag(const std::string& n) {
        for (size_t i = open_.size(); i-- > 0;) {
            Node* node = open_[i];
            if (isHtml(node, n)) {
                generateImpliedEndTags(n);
                popUntilNode(node);
                return;
            }
            if (isSpecial(node)) return;
        }
    }
    // 13.2.6.4.8
    bool text(Token& t) {
        if (t.kind == Token::Characters) {
            insertText(t.data);
            return false;
        }
        Node* ended = open_.back();
        open_.pop_back();
        mode_ = original_;
        if (sink_ && t.kind == Token::EndTag && isHtml(ended, "script")) scriptDone_ = ended;  // (at EOF it never runs)
        return t.kind == Token::Eof;
    }
    // 13.2.6.4.9
    bool inTable(Token& t) {
        if (t.kind == Token::Characters && isHtmlAmong(current(), {"table", "tbody", "template", "tfoot", "thead", "tr"})) {
            pendingTableText_.clear();
            original_ = mode_;
            mode_ = Mode::InTableText;
            return true;
        }
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (t.kind == Token::StartTag) {
            const std::string& n = t.name;
            if (n == "caption") {
                clearStackBackTo({"table"});
                pushMarker();
                insertElement(t);
                mode_ = Mode::InCaption;
                return false;
            }
            if (n == "colgroup") {
                clearStackBackTo({"table"});
                insertElement(t);
                mode_ = Mode::InColumnGroup;
                return false;
            }
            if (n == "col") {
                clearStackBackTo({"table"});
                insertElement("colgroup");
                mode_ = Mode::InColumnGroup;
                return true;
            }
            if (among(n, {"tbody", "tfoot", "thead"})) {
                clearStackBackTo({"table"});
                insertElement(t);
                mode_ = Mode::InTableBody;
                return false;
            }
            if (among(n, {"td", "th", "tr"})) {
                clearStackBackTo({"table"});
                insertElement("tbody");  // the implied tbody
                mode_ = Mode::InTableBody;
                return true;
            }
            if (n == "table") {
                if (!inScope("table", 3)) return false;
                popUntil("table");
                resetInsertionMode();
                return true;
            }
            if (among(n, {"style", "script", "template"})) return inHead(t);
            if (n == "input") {
                const std::string* type = t.attr("type");
                if (type && equalsIgnoreCase(*type, "hidden")) {
                    insertElement(t);
                    open_.pop_back();
                    return false;
                }
            }
            if (n == "form") {
                if (templateOnStack() || form_) return false;
                form_ = insertElement(t);
                open_.pop_back();
                return false;
            }
        }
        if (t.kind == Token::EndTag) {
            const std::string& n = t.name;
            if (n == "table") {
                if (!inScope("table", 3)) return false;
                popUntil("table");
                resetInsertionMode();
                return false;
            }
            if (among(n, {"body", "caption", "col", "colgroup", "html", "tbody", "td", "tfoot", "th", "thead", "tr"})) return false;
            if (n == "template") return inHead(t);
        }
        if (t.kind == Token::Eof) return inBody(t);
        fosterParenting_ = true;
        bool again = inBody(t);
        fosterParenting_ = false;
        return again;
    }
    // 13.2.6.4.10
    bool inTableText(Token& t) {
        if (t.kind == Token::Characters) {
            for (char c : t.data)
                if (c != 0) pendingTableText_ += c;
            return false;
        }
        if (leadingWs(pendingTableText_) != pendingTableText_.size()) {
            Token chars;
            chars.kind = Token::Characters;
            chars.data = std::move(pendingTableText_);
            fosterParenting_ = true;
            inBody(chars);
            fosterParenting_ = false;
        } else
            insertText(pendingTableText_);
        pendingTableText_.clear();
        mode_ = original_;
        return true;
    }
    // 13.2.6.4.11
    bool inCaption(Token& t) {
        bool ends = isEnd(t, {"caption"});
        if (ends || isStart(t, {"caption", "col", "colgroup", "tbody", "td", "tfoot", "th", "thead", "tr"}) || isEnd(t, {"table"})) {
            if (!inScope("caption", 3)) return false;
            generateImpliedEndTags();
            popUntil("caption");
            clearFormattingToMarker();
            mode_ = Mode::InTable;
            return !ends;
        }
        if (isEnd(t, {"body", "col", "colgroup", "html", "tbody", "td", "tfoot", "th", "thead", "tr"})) return false;
        return inBody(t);
    }
    // 13.2.6.4.12
    bool inColumnGroup(Token& t) {
        if (t.kind == Token::Characters && !splitWs(t, [&](std::string_view s) { insertText(s); })) return false;
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"col"})) {
            insertElement(t);
            open_.pop_back();
            return false;
        }
        if (isEnd(t, {"colgroup"})) {
            if (!isHtml(current(), "colgroup")) return false;
            open_.pop_back();
            mode_ = Mode::InTable;
            return false;
        }
        if (isEnd(t, {"col"})) return false;
        if (isStart(t, {"template"}) || isEnd(t, {"template"})) return inHead(t);
        if (t.kind == Token::Eof) return inBody(t);
        if (!isHtml(current(), "colgroup")) return false;
        open_.pop_back();
        mode_ = Mode::InTable;
        return true;
    }
    // 13.2.6.4.13
    bool inTableBody(Token& t) {
        if (isStart(t, {"tr"})) {
            clearStackBackTo({"tbody", "tfoot", "thead"});
            insertElement(t);
            mode_ = Mode::InRow;
            return false;
        }
        if (isStart(t, {"th", "td"})) {
            clearStackBackTo({"tbody", "tfoot", "thead"});
            insertElement("tr");
            mode_ = Mode::InRow;
            return true;
        }
        if (isEnd(t, {"tbody", "tfoot", "thead"})) {
            if (!inScope(t.name, 3)) return false;
            clearStackBackTo({"tbody", "tfoot", "thead"});
            open_.pop_back();
            mode_ = Mode::InTable;
            return false;
        }
        if (isStart(t, {"caption", "col", "colgroup", "tbody", "tfoot", "thead"}) || isEnd(t, {"table"})) {
            if (!inScope("tbody", 3) && !inScope("thead", 3) && !inScope("tfoot", 3)) return false;
            clearStackBackTo({"tbody", "tfoot", "thead"});
            open_.pop_back();
            mode_ = Mode::InTable;
            return true;
        }
        if (isEnd(t, {"body", "caption", "col", "colgroup", "html", "td", "th", "tr"})) return false;
        return inTable(t);
    }
    // 13.2.6.4.14
    bool inRow(Token& t) {
        if (isStart(t, {"th", "td"})) {
            clearStackBackTo({"tr"});
            insertElement(t);
            mode_ = Mode::InCell;
            pushMarker();
            return false;
        }
        if (isEnd(t, {"tr"})) {
            if (!inScope("tr", 3)) return false;
            clearStackBackTo({"tr"});
            open_.pop_back();
            mode_ = Mode::InTableBody;
            return false;
        }
        if (isStart(t, {"caption", "col", "colgroup", "tbody", "tfoot", "thead", "tr"}) || isEnd(t, {"table"})) {
            if (!inScope("tr", 3)) return false;
            clearStackBackTo({"tr"});
            open_.pop_back();
            mode_ = Mode::InTableBody;
            return true;
        }
        if (isEnd(t, {"tbody", "tfoot", "thead"})) {
            if (!inScope(t.name, 3) || !inScope("tr", 3)) return false;
            clearStackBackTo({"tr"});
            open_.pop_back();
            mode_ = Mode::InTableBody;
            return true;
        }
        if (isEnd(t, {"body", "caption", "col", "colgroup", "html", "td", "th"})) return false;
        return inTable(t);
    }
    // 13.2.6.4.15
    void closeCell() {
        generateImpliedEndTags();
        popUntilAny({"td", "th"});
        clearFormattingToMarker();
        mode_ = Mode::InRow;
    }
    bool inCell(Token& t) {
        if (isEnd(t, {"td", "th"})) {
            if (!inScope(t.name, 3)) return false;
            generateImpliedEndTags();
            popUntil(t.name);
            clearFormattingToMarker();
            mode_ = Mode::InRow;
            return false;
        }
        if (isStart(t, {"caption", "col", "colgroup", "tbody", "td", "tfoot", "th", "thead", "tr"})) {
            if (!inScope("td", 3) && !inScope("th", 3)) return false;
            closeCell();
            return true;
        }
        if (isEnd(t, {"body", "caption", "col", "colgroup", "html"})) return false;
        if (isEnd(t, {"table", "tbody", "tfoot", "thead", "tr"})) {
            if (!inScope(t.name, 3)) return false;
            closeCell();
            return true;
        }
        return inBody(t);
    }
    // 13.2.6.4.18
    bool inTemplate(Token& t) {
        if (t.kind == Token::Characters || t.kind == Token::Comment || t.kind == Token::Doctype) return inBody(t);
        if (isStart(t, {"base", "basefont", "bgsound", "link", "meta", "noframes", "script", "style", "template", "title"}) || isEnd(t, {"template"}))
            return inHead(t);
        auto switchTo = [&](Mode m) {
            if (!templateModes_.empty()) templateModes_.pop_back();
            templateModes_.push_back(m);
            mode_ = m;
            return true;
        };
        if (isStart(t, {"caption", "colgroup", "tbody", "tfoot", "thead"})) return switchTo(Mode::InTable);
        if (isStart(t, {"col"})) return switchTo(Mode::InColumnGroup);
        if (isStart(t, {"tr"})) return switchTo(Mode::InTableBody);
        if (isStart(t, {"td", "th"})) return switchTo(Mode::InRow);
        if (t.kind == Token::StartTag) return switchTo(Mode::InBody);
        if (t.kind == Token::EndTag) return false;
        // end of file
        if (!templateOnStack()) return false;
        popUntilTemplate();
        clearFormattingToMarker();
        if (!templateModes_.empty()) templateModes_.pop_back();
        resetInsertionMode();
        return true;
    }
    // 13.2.6.4.19
    bool afterBody(Token& t) {
        if (t.kind == Token::Characters) {
            if (!splitWs(t, [&](std::string_view s) {
                    Token w;
                    w.kind = Token::Characters;
                    w.data = std::string(s);
                    inBody(w);
                }))
                return false;
        }
        if (t.kind == Token::Comment) {
            insertComment(t, open_[0]);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isEnd(t, {"html"})) {
            if (!context_) mode_ = Mode::AfterAfterBody;
            return false;
        }
        if (t.kind == Token::Eof) return false;
        mode_ = Mode::InBody;
        return true;
    }
    // 13.2.6.4.20 and 13.2.6.4.21
    bool inFrameset(Token& t) {
        if (t.kind == Token::Characters) {
            std::string ws;
            for (char c : t.data)
                if (isWs(c)) ws += c;
            insertText(ws);
            return false;
        }
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"frameset"})) {
            insertElement(t);
            return false;
        }
        if (isEnd(t, {"frameset"})) {
            if (open_.size() == 1) return false;
            open_.pop_back();
            if (!context_ && !isHtml(current(), "frameset")) mode_ = Mode::AfterFrameset;
            return false;
        }
        if (isStart(t, {"frame"})) {
            insertElement(t);
            open_.pop_back();
            return false;
        }
        if (isStart(t, {"noframes"})) return inHead(t);
        return false;
    }
    bool afterFrameset(Token& t) {
        if (t.kind == Token::Characters) {
            std::string ws;
            for (char c : t.data)
                if (isWs(c)) ws += c;
            insertText(ws);
            return false;
        }
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        if (isStart(t, {"html"})) return inBody(t);
        if (isEnd(t, {"html"})) {
            mode_ = Mode::AfterAfterFrameset;
            return false;
        }
        if (isStart(t, {"noframes"})) return inHead(t);
        return false;
    }
    // 13.2.6.4.22 and 13.2.6.4.23
    bool afterAfterBody(Token& t) {
        if (t.kind == Token::Comment) {
            insertComment(t, doc_.root.get());
            return false;
        }
        if (t.kind == Token::Characters) {
            if (!splitWs(t, [&](std::string_view s) {
                    Token w;
                    w.kind = Token::Characters;
                    w.data = std::string(s);
                    inBody(w);
                }))
                return false;
        }
        if (t.kind == Token::Doctype || isStart(t, {"html"})) return inBody(t);
        if (t.kind == Token::Eof) return false;
        mode_ = Mode::InBody;
        return true;
    }
    bool afterAfterFrameset(Token& t) {
        if (t.kind == Token::Comment) {
            insertComment(t, doc_.root.get());
            return false;
        }
        if (t.kind == Token::Characters) {
            std::string ws;
            for (char c : t.data)
                if (isWs(c)) ws += c;
            if (!ws.empty()) {
                Token w;
                w.kind = Token::Characters;
                w.data = ws;
                inBody(w);
            }
            return false;
        }
        if (t.kind == Token::Doctype || isStart(t, {"html"})) return inBody(t);
        if (isStart(t, {"noframes"})) return inHead(t);
        return false;
    }

    // ---- foreign content (13.2.6.5)
    bool foreignContent(Token& t) {
        if (t.kind == Token::Characters) {
            std::string s;
            for (char c : t.data) {
                if (c == 0) s += kReplacement;
                else s += c;
            }
            insertText(s);
            for (char c : t.data)
                if (!isWs(c) && c != 0) framesetOk_ = false;
            return false;
        }
        if (t.kind == Token::Comment) {
            insertComment(t);
            return false;
        }
        if (t.kind == Token::Doctype) return false;
        bool breakout = isStart(t, {"b", "big", "blockquote", "body", "br", "center", "code", "dd", "div", "dl", "dt", "em", "embed", "h1", "h2", "h3",
                                     "h4", "h5", "h6", "head", "hr", "i", "img", "li", "listing", "menu", "meta", "nobr", "ol", "p", "pre", "ruby", "s",
                                     "small", "span", "strong", "strike", "sub", "sup", "table", "tt", "u", "ul", "var"}) ||
                        (isStart(t, {"font"}) && (t.attr("color") || t.attr("face") || t.attr("size"))) || isEnd(t, {"br", "p"});
        if (breakout) {
            while (!(isMathmlTextIntegrationPoint(current()) || isHtmlIntegrationPoint(current()) || current()->ns == HTML || current()->isShadowRoot()))
                open_.pop_back();
            return step(t);
        }
        if (t.kind == Token::StartTag) {
            uint8_t ns = adjustedCurrent()->ns;
            insertElement(t, ns);
            if (t.selfClosing) open_.pop_back();
            return false;
        }
        if (t.kind == Token::EndTag) {
            if (t.name == "script" && current()->ns == SVG && current()->name == "script") {
                open_.pop_back();
                return false;
            }
            for (size_t i = open_.size(); i-- > 0;) {
                Node* node = open_[i];
                if (i == 0) return false;
                if (node->name == t.name && node->ns != HTML) {
                    popUntilNode(node);
                    return false;
                }
                if (i > 0 && (open_[i - 1]->ns == HTML || open_[i - 1]->isShadowRoot())) return step(t);
            }
        }
        return false;
    }
};

}  // namespace

std::unique_ptr<Document> parse_html(std::string_view src, const std::string& url, bool scripting) {
    auto d = std::make_unique<Document>();
    d->url = url;
    d->root = std::make_unique<Node>();
    d->root->type = Node::T::Document;
    TreeBuilder b(src, *d, scripting);
    b.run();
    d->quirks = b.quirks();
    finalize_document(*d);
    return d;
}

struct ScriptParser::State {
    TreeBuilder builder;
    State(Document& doc, ParseSink& sink) : builder(doc, sink) {}
};
ScriptParser::ScriptParser(Document& doc, ParseSink& sink) : s_(std::make_unique<State>(doc, sink)) {}
ScriptParser::ScriptParser(Document& doc, ParseSink& sink, Node* script) : s_(std::make_unique<State>(doc, sink)) {
    s_->builder.continueAfter(script);
}
ScriptParser::~ScriptParser() = default;
void ScriptParser::write(std::string_view s) { s_->builder.tokenizer().feed(s); }
void ScriptParser::close() { s_->builder.tokenizer().close(); }
ScriptParser::Stop ScriptParser::run(Node** script) {
    switch (s_->builder.runSome(script)) {
        case TreeBuilder::Stop::Pause: return Stop::Pause;
        case TreeBuilder::Stop::Eof: return Stop::Eof;
        default: return Stop::Script;
    }
}
size_t ScriptParser::position() const { return s_->builder.tokenizer().position(); }
size_t ScriptParser::insertionPoint() const { return s_->builder.tokenizer().insertionPoint(); }
void ScriptParser::setInsertionPoint(size_t at) { s_->builder.tokenizer().setInsertionPoint(at); }
bool ScriptParser::quirks() const { return s_->builder.quirks(); }

std::vector<std::unique_ptr<Node>> parse_fragment(std::string_view src, const Node* context, bool quirks) {
    Document d;
    d.root = std::make_unique<Node>();
    d.root->type = Node::T::Document;
    TreeBuilder b(src, d, true);
    b.setFragmentContext(context, quirks);
    b.run();
    std::vector<std::unique_ptr<Node>> out;
    if (!d.root->kids.empty()) {
        Node* html = d.root->kids.front().get();
        for (auto& k : html->kids) {
            k->parent = nullptr;
            out.push_back(std::move(k));
        }
        html->kids.clear();
    }
    for (auto& n : out) prepare_subtree(n.get());
    return out;
}

// The adjusted SVG tag names and SVG or MathML attribute names (13.2.6.5, "adjust SVG tag name", "adjust SVG
// attributes", "adjust MathML attributes"): the DOM spells these names so, the engine keeps them in lower case
std::string_view foreign_element_name(uint8_t ns, std::string_view lower) {
    static const char* const svg[] = {
        "altGlyph", "altGlyphDef", "altGlyphItem", "animateColor", "animateMotion", "animateTransform", "clipPath", "feBlend",
        "feColorMatrix", "feComponentTransfer", "feComposite", "feConvolveMatrix", "feDiffuseLighting", "feDisplacementMap",
        "feDistantLight", "feDropShadow", "feFlood", "feFuncA", "feFuncB", "feFuncG", "feFuncR", "feGaussianBlur", "feImage", "feMerge",
        "feMergeNode", "feMorphology", "feOffset", "fePointLight", "feSpecularLighting", "feSpotLight", "feTile", "feTurbulence",
        "foreignObject", "glyphRef", "linearGradient", "radialGradient", "textPath"};
    if (ns == 1)
        for (const char* s : svg)
            if (equalsIgnoreCase(s, lower)) return s;
    return lower;
}
std::string_view foreign_attribute_name(uint8_t ns, std::string_view lower) {
    static const char* const svg[] = {
        "attributeName", "attributeType", "baseFrequency", "baseProfile", "calcMode", "clipPathUnits", "diffuseConstant", "edgeMode",
        "filterUnits", "glyphRef", "gradientTransform", "gradientUnits", "kernelMatrix", "kernelUnitLength", "keyPoints", "keySplines",
        "keyTimes", "lengthAdjust", "limitingConeAngle", "markerHeight", "markerUnits", "markerWidth", "maskContentUnits", "maskUnits",
        "numOctaves", "pathLength", "patternContentUnits", "patternTransform", "patternUnits", "pointsAtX", "pointsAtY", "pointsAtZ",
        "preserveAlpha", "preserveAspectRatio", "primitiveUnits", "refX", "refY", "repeatCount", "repeatDur", "requiredExtensions",
        "requiredFeatures", "specularConstant", "specularExponent", "spreadMethod", "startOffset", "stdDeviation", "stitchTiles",
        "surfaceScale", "systemLanguage", "tableValues", "targetX", "targetY", "textLength", "viewBox", "viewTarget",
        "xChannelSelector", "yChannelSelector", "zoomAndPan"};
    if (ns == 1)
        for (const char* s : svg)
            if (equalsIgnoreCase(s, lower)) return s;
    if (ns == 2 && lower == "definitionurl") return "definitionURL";
    return lower;
}

void decode_entities(std::string_view s, std::string& out) {
    // the text of an attribute value as the tokenizer reads it, without the tag around it
    Document d;
    d.root = std::make_unique<Node>();
    d.root->type = Node::T::Document;
    std::string src = "<p title=\"";
    for (char c : s) src += c == '"' ? std::string("&quot;") : std::string(1, c);
    src += "\">";
    TreeBuilder b(src, d, true);
    b.run();
    std::vector<Node*> st{d.root.get()};
    while (!st.empty()) {
        Node* n = st.back();
        st.pop_back();
        if (n->is("p")) {
            if (const std::string* v = n->attr("title")) out += *v;
            return;
        }
        for (auto& k : n->kids) st.push_back(k.get());
    }
}

// ------------------------------------------------------------------ html5lib test batches (tests/run_html5lib.py)
namespace {
bool readFile(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}
bool writeFile(const std::wstring& path, const std::string& s) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    return true;
}
// Records of three fields, each written as its length in bytes, ':' and the bytes (the tests use every character)
std::vector<std::vector<std::string>> records(const std::string& s) {
    std::vector<std::vector<std::string>> out;
    size_t i = 0;
    while (i < s.size()) {
        std::vector<std::string> fields;
        for (int f = 0; f < 3 && i < s.size(); ++f) {
            size_t colon = s.find(':', i);
            if (colon == std::string::npos) return out;
            size_t len = strtoull(s.c_str() + i, nullptr, 10);
            fields.emplace_back(s.substr(colon + 1, len));
            i = colon + 1 + len;
        }
        out.push_back(std::move(fields));
    }
    return out;
}
void addRecord(std::string& out, const std::string& s) { out += std::to_string(s.size()) + ":" + s; }
void jsonString(std::string& out, std::string_view s) {
    out += '"';
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof buf, "\\u%04x", c);
            out += buf;
        } else
            out += (char)c;
    }
    out += '"';
}
// The html5lib tree format: "| " and two spaces per level, elements as <name> (<svg name>, <math name>), attributes
// sorted below them, "text", <!-- comments -->, a template's contents under "content"
void dumpTree(const Node* n, int depth, std::string& out) {
    std::string pad = "| " + std::string(depth * 2, ' ');
    if (n->type == Node::T::Text) {
        out += pad + "\"" + n->text + "\"\n";
        return;
    }
    if (n->type == Node::T::Comment) {
        out += pad + "<!-- " + n->text + " -->\n";
        return;
    }
    if (n->type == Node::T::Element && !n->isShadowRoot()) {
        static const char* const prefix[] = {"", "svg ", "math "};
        out += pad + "<" + prefix[std::min<uint8_t>(n->ns, 2)] + std::string(foreign_element_name(n->ns, n->name)) + ">\n";
        std::vector<std::pair<std::string, std::string>> attrs;
        for (auto& a : n->attrs) {
            std::string name(foreign_attribute_name(n->ns, a.first));
            if (n->ns != HTML) {  // adjusted foreign attributes show their namespace prefix (13.2.6.5)
                static const char* const named[] = {"xlink:actuate", "xlink:arcrole", "xlink:href", "xlink:role", "xlink:show",
                                                    "xlink:title", "xlink:type", "xml:lang", "xml:space", "xmlns:xlink"};
                for (const char* x : named)
                    if (name == x) name[name.find(':')] = ' ';
            }
            attrs.push_back({name, a.second});
        }
        std::sort(attrs.begin(), attrs.end());
        for (auto& a : attrs) out += "| " + std::string((depth + 1) * 2, ' ') + a.first + "=\"" + a.second + "\"\n";
        if (n->content) {
            out += "| " + std::string((depth + 1) * 2, ' ') + "content\n";
            for (auto& k : n->content->kids) dumpTree(k.get(), depth + 2, out);
            return;
        }
    }
    for (auto& k : n->kids) dumpTree(k.get(), depth + 1, out);
}
}  // namespace

// Each record: markup, the fragment context ("" for a document; "svg path" for a foreign one), "on" or "off" for
// scripting. Writes each tree in the html5lib format.
int run_html5lib_tree_batch(const std::wstring& inPath, const std::wstring& outPath) {
    std::string in, out;
    if (!readFile(inPath, in)) return 2;
    for (auto& r : records(in)) {
        if (r.size() < 3) continue;
        bool scripting = r[2] == "on";
        Document d;
        d.root = std::make_unique<Node>();
        d.root->type = Node::T::Document;
        std::string tree;
        if (r[1].empty()) {
            TreeBuilder b(r[0], d, scripting);
            b.run();
            for (auto& k : d.root->kids) {
                if (k->type == Node::T::Doctype) {  // (the IDs are written when the token had either)
                    auto [publicId, systemId] = doctype_ids(k.get());
                    tree += "| <!DOCTYPE " + k->name + (b.doctypeHasIds ? " \"" + publicId + "\" \"" + systemId + "\"" : "") + ">\n";
                } else {
                    dumpTree(k.get(), 0, tree);
                }
            }
        } else {
            Node context;
            context.type = Node::T::Element;
            std::string name = r[1];
            if (name.rfind("svg ", 0) == 0) context.ns = SVG, name = name.substr(4);
            else if (name.rfind("math ", 0) == 0)
                context.ns = MATHML, name = name.substr(5);
            for (char& c : name) c = lowerAscii(c);
            context.name = name;
            TreeBuilder b(r[0], d, scripting);
            b.setFragmentContext(&context, false);
            b.run();
            if (!d.root->kids.empty())
                for (auto& k : d.root->kids.front()->kids) dumpTree(k.get(), 0, tree);
        }
        addRecord(out, tree);
    }
    return writeFile(outPath, out) ? 0 : 2;
}

// Each record: the initial state's name as html5lib writes it, the last start tag, the input. Writes each token list
// as JSON.
int run_html5lib_token_batch(const std::wstring& inPath, const std::wstring& outPath) {
    std::string in, out;
    if (!readFile(inPath, in)) return 2;
    for (auto& r : records(in)) {
        if (r.size() < 3) continue;
        Tokenizer tok(r[2]);
        const std::string& s = r[0];
        tok.state = s == "PLAINTEXT state" ? Tokenizer::PlainText
                    : s == "RCDATA state"  ? Tokenizer::RCData
                    : s == "RAWTEXT state" ? Tokenizer::RawText
                    : s == "Script data state" ? Tokenizer::ScriptData
                    : s == "CDATA section state" ? Tokenizer::CData
                                                 : Tokenizer::Data;
        tok.lastStartTag = r[1];
        std::string list = "[";
        for (;;) {
            Token t = tok.next();
            if (t.kind == Token::Eof) break;
            if (list.size() > 1) list += ",";
            switch (t.kind) {
                case Token::Characters:
                    list += "[\"Character\",";
                    jsonString(list, t.data);
                    list += "]";
                    break;
                case Token::Comment:
                    list += "[\"Comment\",";
                    jsonString(list, t.data);
                    list += "]";
                    break;
                case Token::EndTag:
                    list += "[\"EndTag\",";
                    jsonString(list, t.name);
                    list += "]";
                    break;
                case Token::StartTag: {
                    list += "[\"StartTag\",";
                    jsonString(list, t.name);
                    list += ",{";
                    for (size_t i = 0; i < t.attrs.size(); ++i) {
                        if (i) list += ",";
                        jsonString(list, t.attrs[i].first);
                        list += ":";
                        jsonString(list, t.attrs[i].second);
                    }
                    list += "}";
                    if (t.selfClosing) list += ",true";
                    list += "]";
                    break;
                }
                case Token::Doctype:
                    list += "[\"DOCTYPE\",";
                    if (t.name.empty()) list += "null";
                    else jsonString(list, t.name);
                    list += ",";
                    if (t.hasPublic) jsonString(list, t.publicId);
                    else list += "null";
                    list += ",";
                    if (t.hasSystem) jsonString(list, t.systemId);
                    else list += "null";
                    list += t.forceQuirks ? ",false]" : ",true]";
                    break;
                default: break;
            }
        }
        addRecord(out, list + "]");
    }
    return writeFile(outPath, out) ? 0 : 2;
}

}  // namespace tb
