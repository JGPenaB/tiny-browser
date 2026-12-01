#include "html.h"

#include <random>

#include <algorithm>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <cmath>
#include <numeric>
#include <regex>
#include <unordered_set>

#include "css.h"
#include "url.h"

namespace tb {

static constexpr auto npos = std::string_view::npos;

const std::string* Node::attr(std::string_view n) const {
    for (auto& a : attrs)
        if (a.first == n) return &a.second;
    return nullptr;
}

int canvas_dimension(const Node* canvas, bool height) {
    int dflt = height ? 150 : 300;
    const std::string* v = canvas->attr(height ? "height" : "width");
    if (!v) return dflt;
    // the rules for parsing non-negative integers (HTML 2.3.4.1): spaces, an optional sign, then digits
    size_t i = 0;
    auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r'; };
    while (i < v->size() && space((*v)[i])) ++i;
    bool minus = i < v->size() && (*v)[i] == '-';
    if (i < v->size() && ((*v)[i] == '+' || minus)) ++i;
    if (i >= v->size() || !isdigit((unsigned char)(*v)[i])) return dflt;
    long long n = 0;
    while (i < v->size() && isdigit((unsigned char)(*v)[i]) && n < 100000000) n = n * 10 + ((*v)[i++] - '0');
    if (minus && n != 0) return dflt;
    return (int)std::min<long long>(n, 2147483647);
}

std::string text_content(const Node* n) {
    if (n->type == Node::T::Text) return n->text;
    std::string r;
    for (auto& k : n->kids)
        if (k->type == Node::T::Text || k->type == Node::T::Element) r += text_content(k.get());
    return r;
}

int g_shadowRoots = 0;

Node* shadow_root_of(const Node* n) {
    for (Node* p = n->parent; p; p = p->parent)
        if (p->isShadowRoot()) return p;
    return nullptr;
}
// Slots are found by name (DOM 4.2.2.3 "find a slot"): the first <slot> of the shadow tree, in tree order, whose
// name is the child's slot attribute. Text and elements without the attribute go to the slot without a name.
static Node* find_slot(Node* in, const std::string& name) {
    for (auto& k : in->kids) {
        if (k->type != Node::T::Element) continue;
        if (k->name == "slot") {
            const std::string* own = k->attr("name");
            if ((own ? *own : std::string()) == name) return k.get();
        }
        if (Node* found = find_slot(k.get(), name)) return found;
    }
    return nullptr;
}
static const std::string& slot_name_of(const Node* child) {
    static const std::string none;
    const std::string* a = child->type == Node::T::Element ? child->attr("slot") : nullptr;
    return a ? *a : none;
}
Node* assigned_slot(const Node* n) {
    if (!n->parent || !n->parent->shadow || n->type == Node::T::Comment || n->isShadowRoot()) return nullptr;
    return find_slot(n->parent->shadow.get(), slot_name_of(n));
}
Node* flat_parent(const Node* n) {
    Node* slot = assigned_slot(n);
    return slot ? slot : n->parent;
}
void assigned_nodes(const Node* slot, std::vector<Node*>& out) {
    Node* root = shadow_root_of(slot);
    if (!root || !root->parent) return;
    const std::string* own = slot->attr("name");
    std::string name = own ? *own : std::string();
    if (find_slot(root, name) != slot) return;  // an earlier slot of the same name takes them
    for (auto& k : root->parent->kids)
        if (k->type != Node::T::Comment && slot_name_of(k.get()) == name) out.push_back(k.get());
}
static void flatten_into(const Node* from, std::vector<Node*>& out, int depth);
// "Find flattened slottables" (DOM 4.2.2.3): what a slot shows. A slot that is itself assigned to a slot of another
// shadow tree (a component passing on what it was given) stands for what it shows in turn.
static void flattened_slottables(const Node* slot, std::vector<Node*>& out, int depth) {  // see dom.h
    std::vector<Node*> assigned;
    assigned_nodes(slot, assigned);
    if (assigned.empty()) {  // nothing assigned: the slot's own content
        flatten_into(slot, out, depth + 1);
        return;
    }
    for (Node* a : assigned) {
        if (a->type == Node::T::Element && a->name == "slot" && depth < 16 && shadow_root_of(a)) flattened_slottables(a, out, depth + 1);
        else out.push_back(a);
    }
}
static void flatten_into(const Node* from, std::vector<Node*>& out, int depth) {
    for (auto& k : from->kids) {
        if (k->type == Node::T::Element && k->name == "slot" && depth < 16 && shadow_root_of(k.get())) flattened_slottables(k.get(), out, depth);
        else out.push_back(k.get());
    }
}
void flattened_slottables(const Node* slot, std::vector<Node*>& out) { flattened_slottables(slot, out, 0); }

FlatKids::FlatKids(const Node* n) {
    bool generated = n->before || n->after || n->marker || n->firstLetter;
    if (g_shadowRoots == 0 && !generated) {
        plain_ = &n->kids;
        return;
    }
    const Node* from = n->shadow ? n->shadow.get() : n;
    bool hasSlot = false;
    for (auto& k : from->kids)
        if (k->type == Node::T::Element && k->name == "slot") hasSlot = true;
    if (!generated && (!hasSlot || !(n->shadow || shadow_root_of(from->kids[0].get())))) {
        plain_ = &from->kids;
        return;
    }
    if (n->marker) mixed_.push_back(n->marker.get());
    if (n->before) mixed_.push_back(n->before.get());
    if (hasSlot && (n->shadow || shadow_root_of(from->kids[0].get()))) flatten_into(from, mixed_, 0);
    else
        for (auto& k : from->kids) {
            if (k.get() == n->firstLetterOf && n->firstLetter) {  // the text split at its first letter
                mixed_.push_back(n->firstLetter.get());
                if (n->firstLetterRest) mixed_.push_back(n->firstLetterRest.get());
                continue;
            }
            mixed_.push_back(k.get());
        }
    if (n->after) mixed_.push_back(n->after.get());
    if (mixed_.empty()) plain_ = nullptr;
}


Node* details_of_summary(const Node* n) {
    Node* p = n ? n->parent : nullptr;
    if (!p || n->type != Node::T::Element || n->ns != 0 || n->name != "summary" || p->type != Node::T::Element || p->ns != 0 ||
        p->name != "details")
        return nullptr;
    for (auto& k : p->kids)
        if (k->type == Node::T::Element && k->ns == 0 && k->name == "summary") return k.get() == n ? p : nullptr;
    return nullptr;
}
Node* form_owner(Node* n) {
    if (const std::string* id = n->attr("form"); id && !n->is("form")) {
        Node* root = n;
        while (root->parent) root = root->parent;
        std::vector<Node*> st{root};
        while (!st.empty()) {
            Node* e = st.back();
            st.pop_back();
            if (e->type == Node::T::Element && e->id == *id) return e->is("form") ? e : nullptr;
            for (auto it = e->kids.rbegin(); it != e->kids.rend(); ++it) st.push_back(it->get());
        }
        return nullptr;
    }
    for (Node* p = n->parent; p; p = p->parent)
        if (p->is("form")) return p;
    return nullptr;
}
bool form_associated_custom(const Node* e) { return e->custom && e->custom->formAssociated; }
bool submit_button(const Node* e) {
    if (e->is("input")) return input_type(e) == "submit" || input_type(e) == "image";
    if (!e->is("button")) return false;
    const std::string* type = e->attr("type");
    std::string t = type ? lower(*type) : "submit";
    return t != "reset" && t != "button";  // (a missing or unknown type is the Submit Button state)
}
std::vector<FormEntry> form_entries(Node* form, const Node* submitter) {
    std::vector<FormEntry> out;
    Node* root = form;
    while (root->parent) root = root->parent;
    std::vector<Node*> st{root};
    while (!st.empty()) {
        Node* e = st.back();
        st.pop_back();
        for (auto it = e->kids.rbegin(); it != e->kids.rend(); ++it) st.push_back(it->get());
        if (e->type != Node::T::Element ||
            !(e->is("input") || e->is("button") || e->is("select") || e->is("textarea") || e->is("object") || form_associated_custom(e)))
            continue;
        if (form_owner(e) != form) continue;
        bool inDatalist = false;
        for (const Node* a = e->parent; a && !inDatalist; a = a->parent) inDatalist = a->is("datalist");
        std::string type = e->is("input") ? input_type(e) : "";
        bool button = e->is("button") || type == "submit" || type == "image" || type == "reset" || type == "button";
        if (inDatalist || actually_disabled(e) || (button && e != submitter) || ((type == "checkbox" || type == "radio") && !control_checked(e)) ||
            e->is("object"))
            continue;
        if (form_associated_custom(e)) {  // (its submission value, which its script set)
            FormEntry entry;
            entry.face = e;
            out.push_back(entry);
            continue;
        }
        const std::string* nameAttr = e->attr("name");
        std::string name = nameAttr ? *nameAttr : "";
        if (type == "image") {  // the coordinates of the click, which is not known here: 0, 0
            std::string prefix = name.empty() ? "" : name + ".";
            out.push_back({prefix + "x", "0"});
            out.push_back({prefix + "y", "0"});
            continue;
        }
        if (name.empty()) continue;
        if (e->is("select")) {
            for (Node* o : select_options(e))
                if (option_selected(o) && !o->attr("disabled") && !(o->parent && o->parent->is("optgroup") && o->parent->attr("disabled")))
                    out.push_back({name, option_value(o)});
        } else if (type == "checkbox" || type == "radio") {
            out.push_back({name, e->attr("value") ? *e->attr("value") : "on"});
        } else if (type == "file") {
            FormEntry f{name, "", true};
            f.control = e;
            out.push_back(f);
        } else if (type == "hidden" && lower(name) == "_charset_") {
            out.push_back({name, "UTF-8"});
        } else if (e->is("button")) {
            out.push_back({name, e->attr("value") ? *e->attr("value") : ""});
        } else if (type == "submit") {  // (with no value attribute, its label)
            out.push_back({name, e->attr("value") ? *e->attr("value") : "Submit"});
        } else {
            out.push_back({name, narrow(control_value(e))});
        }
        // dirname (4.10.18.2): the direction of the text, which is left to right unless dir says otherwise
        if (const std::string* dirname = e->attr("dirname"); dirname && !dirname->empty() && (e->is("textarea") || type == "text" || type == "search")) {
            std::string dir = "ltr";
            for (const Node* a = e; a; a = a->parent)
                if (a->type == Node::T::Element && a->attr("dir")) {
                    dir = lower(*a->attr("dir")) == "rtl" ? "rtl" : "ltr";
                    break;
                }
            out.push_back({*dirname, dir});
        }
    }
    return out;
}
// ---- form controls
std::vector<Node*> select_options(const Node* select) {
    std::vector<Node*> r;
    for (auto& k : select->kids) {
        if (k->is("option")) r.push_back(k.get());
        else if (k->is("optgroup"))
            for (auto& o : k->kids)
                if (o->is("option")) r.push_back(o.get());
    }
    return r;
}
std::string option_text(const Node* option) {
    std::string raw;
    std::vector<const Node*> st{option};
    while (!st.empty()) {
        const Node* n = st.back();
        st.pop_back();
        if (n->type == Node::T::Text) raw += n->text;
        if (n->type != Node::T::Element || (n != option && n->name == "script")) continue;
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
    }
    std::string out;
    bool space = false;
    for (char ch : raw) {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r') {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += ch;
    }
    return out;
}
std::string option_value(const Node* option) {
    const std::string* v = option->attr("value");
    return v ? *v : option_text(option);
}
std::string input_type(const Node* input) {
    static const std::unordered_set<std::string> types{
        "hidden", "text", "search", "tel", "url", "email", "password", "date", "month", "week", "time", "datetime-local", "number",
        "range", "color", "checkbox", "radio", "file", "submit", "image", "reset", "button"};
    const std::string* t = input->attr("type");
    std::string type = t ? lower(*t) : "text";
    return types.count(type) ? type : "text";
}
char input_value_mode(const Node* input) {
    std::string type = input_type(input);
    if (type == "hidden" || type == "submit" || type == "image" || type == "reset" || type == "button") return 'd';
    if (type == "checkbox" || type == "radio") return 'o';
    return type == "file" ? 'f' : 'v';
}
namespace {
bool valid_float(const std::string& s) {  // a valid floating-point number (HTML 2.3.4.3)
    size_t i = 0;
    if (i < s.size() && s[i] == '-') ++i;
    size_t digits = i;
    while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
    bool whole = i > digits;
    if (i < s.size() && s[i] == '.') {
        size_t f = ++i;
        while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        if (i == f) return false;
    } else if (!whole)
        return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        size_t e = i;
        while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        if (i == e) return false;
    }
    return i == s.size() && std::isfinite(strtod(s.c_str(), nullptr));
}
// The value sanitization algorithm of an input's type (HTML 4.10.5.1)
std::string sanitize(const Node* input, std::string v) {
    std::string type = input_type(input);
    auto stripNewlines = [&] { v.erase(std::remove_if(v.begin(), v.end(), [](char c) { return c == '\r' || c == '\n'; }), v.end()); };
    auto trimWs = [&] {
        size_t a = v.find_first_not_of(" \t\n\f\r"), b = v.find_last_not_of(" \t\n\f\r");
        v = a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
    };
    if (type == "text" || type == "search" || type == "tel" || type == "password") stripNewlines();
    else if (type == "url") stripNewlines(), trimWs();
    else if (type == "email") {
        stripNewlines();
        if (!input->attr("multiple")) trimWs();
    } else if (type == "number") {
        if (!valid_float(v)) v.clear();
    } else if (type == "range") {
        auto num = [&](const char* a, double d) {
            const std::string* s = input->attr(a);
            return s && valid_float(*s) ? strtod(s->c_str(), nullptr) : d;
        };
        double lo = num("min", 0), hi = std::max(num("max", 100), lo);
        if (!valid_float(v)) {
            char buf[32];
            snprintf(buf, sizeof buf, "%.15g", std::midpoint(lo, hi));
            v = buf;
        } else {
            double x = std::clamp(strtod(v.c_str(), nullptr), lo, hi);
            char buf[32];
            snprintf(buf, sizeof buf, "%.15g", x);
            if (strtod(v.c_str(), nullptr) != x) v = buf;
        }
    } else if (type == "date" || type == "month" || type == "week" || type == "time" || type == "datetime-local") {
        // a valid string of the type, else empty (4.10.5.1.7-.12); a local date and time normalized: T between, and its
        // time as short as it can be
        if (std::isnan(input_number(input, v))) return "";
        if (type == "datetime-local") {
            size_t at = v.find_first_of("T ");
            std::string time = v.substr(at + 1);
            if (time.find('.') != std::string::npos)  // (a fraction without its trailing zeros)
                while (time.back() == '0') time.pop_back();
            if (time.back() == '.') time.pop_back();
            if (time.size() == 8 && time.compare(5, 3, ":00") == 0) time.resize(5);  // (no seconds when they are none)
            v = v.substr(0, at) + "T" + time;
        }
    } else if (type == "color") {  // (any CSS colour, as #rrggbb without its alpha: the limited-srgb colour space)
        Color c;
        if (!parse_color(trim(v), c) || c.a < 0) return "#000000";
        char hex[8];
        auto ch = [](float x) { return (int)std::lround(std::clamp(x, 0.f, 1.f) * 255); };
        snprintf(hex, sizeof hex, "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
        v = hex;
    }
    return v;
}
ControlState& state(Node* n) {
    if (!n->control) n->control = std::make_unique<ControlState>();
    return *n->control;
}
// The select that shows one option and allows one picks one when none is: its first option that is not disabled
bool single_select(const Node* select) {
    if (select->attr("multiple")) return false;
    const std::string* size = select->attr("size");
    return !size || atoi(size->c_str()) <= 1;
}
const Node* select_of(const Node* option) {
    const Node* p = option->parent;
    if (p && p->is("optgroup")) p = p->parent;
    return p && p->is("select") ? p : nullptr;
}
bool raw_selected(const Node* o) { return o->control && o->control->dirtySelected ? o->control->selected : o->attr("selected") != nullptr; }
bool option_disabled(const Node* o) {
    return o->attr("disabled") || (o->parent && o->parent->is("optgroup") && o->parent->attr("disabled"));
}
// The option that is selected in a single select (the last with its selectedness set, else the first that can be)
const Node* single_choice(const Node* select) {
    const Node* last = nullptr;
    auto opts = select_options(select);
    for (Node* o : opts)
        if (raw_selected(o)) last = o;
    if (last) return last;
    if (!single_select(select)) return nullptr;
    for (Node* o : opts)
        if (!option_disabled(o)) return o;
    return nullptr;
}
}  // namespace
std::wstring control_value(const Node* n) {
    if (n->is("select")) {
        int i = selected_index(n);
        auto opts = select_options(n);
        return i >= 0 ? widen(option_value(opts[(size_t)i])) : std::wstring();
    }
    if (n->is("option")) return widen(option_value(n));
    if (n->control && n->control->dirtyValue) return n->control->value;
    if (n->is("textarea")) return widen(text_content(n));
    const std::string* v = n->attr("value");
    return widen(n->is("input") ? sanitize(n, v ? *v : std::string()) : v ? *v : std::string());
}
void set_control_value(Node* n, const std::wstring& value) {
    if (n->is("select")) {
        std::string want = narrow(value);
        auto opts = select_options(n);
        bool found = false;
        for (Node* o : opts) {
            bool on = !found && option_value(o) == want;
            found = found || on;
            state(o).selected = on;
            o->control->dirtySelected = true;
        }
        return;
    }
    ControlState& s = state(n);
    s.value = n->is("input") ? widen(sanitize(n, narrow(value))) : value;
    s.dirtyValue = true;
}
std::wstring& edited_value(Node* n) {
    if (!n->control || !n->control->dirtyValue) {
        std::wstring now = control_value(n);
        state(n).value = now;
        n->control->dirtyValue = true;
    }
    return n->control->value;
}
bool control_checked(const Node* input) {
    return input->control && input->control->dirtyChecked ? input->control->checked : input->attr("checked") != nullptr;
}
void set_control_checked(Node* input, bool on) {
    ControlState& s = state(input);
    s.checked = on;
    s.dirtyChecked = true;
}
bool option_selected(const Node* option) {
    const Node* select = select_of(option);
    if (select && !select->attr("multiple")) return single_choice(select) == option;
    return raw_selected(option);
}
void set_option_selected(Node* option, bool on) {
    const Node* select = select_of(option);
    if (on && select && !select->attr("multiple"))
        for (Node* o : select_options(select)) {
            state(o).selected = false;
            o->control->dirtySelected = true;
        }
    state(option).selected = on;
    option->control->dirtySelected = true;
}
int selected_index(const Node* select) {
    auto opts = select_options(select);
    for (size_t i = 0; i < opts.size(); ++i)
        if (option_selected(opts[i])) return (int)i;
    return -1;
}
void set_selected_index(Node* select, int index) {
    auto opts = select_options(select);
    for (size_t i = 0; i < opts.size(); ++i) {
        state(opts[i]).selected = (int)i == index;
        opts[i]->control->dirtySelected = true;
    }
}
void uncheck_radio_group(Node* radio) {
    const std::string* name = radio->attr("name");
    if (!name || name->empty()) return;
    Node* root = radio;
    while (root->parent) root = root->parent;
    Node* form = form_owner(radio);
    std::vector<Node*> st{root};
    while (!st.empty()) {
        Node* e = st.back();
        st.pop_back();
        if (e != radio && e->is("input") && input_type(e) == "radio" && e->attr("name") && *e->attr("name") == *name && form_owner(e) == form)
            set_control_checked(e, false);
        for (auto& k : e->kids) st.push_back(k.get());
    }
}
void set_user_validity(Node* n, bool on) { n->userValidity = on; }
void form_user_validity(Node* form) {
    const Node* root = form;
    while (root->parent) root = root->parent;
    std::vector<Node*> st{const_cast<Node*>(root)};
    while (!st.empty()) {
        Node* n = st.back();
        st.pop_back();
        if (n->type == Node::T::Element && n->ns == 0 && (n->name == "input" || n->name == "select" || n->name == "textarea") &&
            form_owner(n) == form)
            set_user_validity(n, true);
        for (auto& k : n->kids) st.push_back(k.get());
    }
}
int tab_index(const Node* n) {
    if (!n || n->type != Node::T::Element) return INT_MIN;
    if (const std::string* v = n->attr("tabindex")) {  // the rules for parsing integers (2.3.4.1)
        std::string s(trim(*v));
        char* end = nullptr;
        long x = s.empty() ? 0 : strtol(s.c_str(), &end, 10);
        if (!s.empty() && end && *end == 0) return (int)std::clamp(x, -32768L, 32767L);
    }
    if (n->ns != 0) return n->ns == 1 && n->name == "a" && (n->attr("href") || n->attr("xlink:href")) ? 0 : INT_MIN;
    const std::string& nm = n->name;
    if ((nm == "a" || nm == "area") && n->attr("href")) return 0;
    if ((nm == "input" && input_type(n) != "hidden") || nm == "select" || nm == "textarea" || nm == "button")
        return actually_disabled(n) ? INT_MIN : 0;
    if (nm == "iframe" || nm == "embed" || nm == "object") return 0;
    if ((nm == "video" || nm == "audio") && n->attr("controls")) return 0;
    if (nm == "summary" && n->parent && details_of_summary(n)) return 0;
    if (const std::string* ce = n->attr("contenteditable"); ce && lower(*ce) != "false") return 0;
    return INT_MIN;
}
bool focusable(const Node* n) {
    if (tab_index(n) == INT_MIN || !n->style || n->style->display == Display::None || n->style->invisible) return false;
    if ((n->is("input") && input_type(n) == "hidden") ||
        ((n->is("input") || n->is("button") || n->is("select") || n->is("textarea")) && actually_disabled(n))) return false;
    for (const Node* p = n->parent; p; p = p->parent)  // (not inside a display: none subtree)
        if (p->type == Node::T::Element && p->style && p->style->display == Display::None) return false;
    return true;
}
void reset_control(Node* n) {
    n->userValidity = false;
    uint32_t resets = n->control ? n->control->fileResets + 1 : 1;
    n->control.reset();
    if (n->is("input") && input_type(n) == "file") {  // (its files are emptied: script, which holds them, is to see that)
        n->control = std::make_unique<ControlState>();
        n->control->fileResets = resets;
    }
    if (n->is("select"))
        for (Node* o : select_options(n)) o->control.reset();
}
// ---- constraint validation
bool actually_disabled(const Node* e) {
    if (e->attr("disabled")) return true;
    for (const Node* n = e->parent; n; n = n->parent) {  // inside a disabled fieldset, outside its first legend
        if (n->type != Node::T::Element || n->name != "fieldset" || !n->attr("disabled")) continue;
        const Node* legend = nullptr;
        for (auto& k : n->kids)
            if (k->type == Node::T::Element && k->name == "legend") {
                legend = k.get();
                break;
            }
        bool inLegend = false;
        for (const Node* m = e; m && m != n; m = m->parent) inLegend = inLegend || m == legend;
        if (!inLegend) return true;
    }
    return false;
}
namespace {
bool readonly_applies(const std::string& type) {
    static const std::unordered_set<std::string> no{"hidden", "range", "color", "checkbox", "radio", "file", "submit", "image", "reset", "button"};
    return !no.count(type);
}
bool read_only(const Node* e) { return e->attr("readonly") && (e->is("textarea") || (e->is("input") && readonly_applies(input_type(e)))); }
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {  // days since 1970-01-01 of a proleptic Gregorian date
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
unsigned days_in_month(int64_t y, unsigned m) { return m == 2 ? (leap(y) ? 29 : 28) : (m == 4 || m == 6 || m == 9 || m == 11) ? 30 : 31; }
bool digits(const std::string& s, size_t at, size_t n, int64_t& out) {
    if (at + n > s.size()) return false;
    out = 0;
    for (size_t i = at; i < at + n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        out = out * 10 + (s[i] - '0');
    }
    return true;
}
const double kDay = 86400000.0;
double parse_date(const std::string& s) {  // yyyy-mm-dd (four or more year digits)
    size_t dash = s.find('-');
    int64_t y, m, d;
    if (dash < 4 || dash == std::string::npos || !digits(s, 0, dash, y) || s.size() != dash + 6 || s[dash + 3] != '-' || !digits(s, dash + 1, 2, m) ||
        !digits(s, dash + 4, 2, d) || y < 1 || m < 1 || m > 12 || d < 1 || d > days_in_month(y, (unsigned)m))
        return NAN;
    return days_from_civil(y, (unsigned)m, (unsigned)d) * kDay;
}
double parse_time(const std::string& s) {  // hh:mm[:ss[.sss]]
    int64_t h, mi, sec = 0, ms = 0;
    if (s.size() < 5 || s[2] != ':' || !digits(s, 0, 2, h) || !digits(s, 3, 2, mi) || h > 23 || mi > 59) return NAN;
    if (s.size() > 5) {
        if (s[5] != ':' || !digits(s, 6, 2, sec) || sec > 59) return NAN;
        if (s.size() > 8) {
            size_t n = s.size() - 9;
            if (s[8] != '.' || n < 1 || n > 3 || !digits(s, 9, n, ms)) return NAN;
            while (n++ < 3) ms *= 10;
        }
    }
    return (double)(((h * 60 + mi) * 60 + sec) * 1000 + ms);
}
}  // namespace
double input_number(const Node* input, const std::string& v) {
    std::string type = input_type(input);
    if (type == "number" || type == "range") return valid_float(v) ? strtod(v.c_str(), nullptr) : NAN;
    if (type == "date") return parse_date(v);
    if (type == "time") return parse_time(v);
    if (type == "datetime-local") {
        size_t t = v.find_first_of("T ");
        return t == std::string::npos ? NAN : parse_date(v.substr(0, t)) + parse_time(v.substr(t + 1));
    }
    if (type == "month") {
        size_t dash = v.find('-');
        int64_t y, m;
        if (dash < 4 || dash == std::string::npos || v.size() != dash + 3 || !digits(v, 0, dash, y) || !digits(v, dash + 1, 2, m) || y < 1 || m < 1 || m > 12)
            return NAN;
        return (double)((y - 1970) * 12 + m - 1);
    }
    if (type == "week") {
        size_t dash = v.find("-W");
        int64_t y, w;
        if (dash < 4 || dash == std::string::npos || v.size() != dash + 4 || !digits(v, 0, dash, y) || !digits(v, dash + 2, 2, w) || y < 1) return NAN;
        int64_t jan1 = days_from_civil(y, 1, 1), dow = ((jan1 % 7) + 10) % 7;  // 0 Monday
        int64_t weeks = (dow == 3 || (leap(y) && dow == 2)) ? 53 : 52;  // a year that starts on a Thursday has 53
        if (w < 1 || w > weeks) return NAN;
        int64_t jan4 = jan1 + 3, monday = jan4 - (((jan4 % 7) + 10) % 7);
        return (monday + (w - 1) * 7) * kDay;
    }
    return NAN;
}
namespace {
// the allowed value step (4.10.5.3.8) in the type's units, 0 for "any" or a type without steps; its step base
double allowed_step(const Node* e, const std::string& type) {
    double dflt = type == "date" ? kDay : type == "week" ? 7 * kDay : type == "time" || type == "datetime-local" ? 60000 : 1;
    double scale = type == "date" ? kDay : type == "week" ? 7 * kDay : type == "time" || type == "datetime-local" ? 1000 : 1;
    const std::string* s = e->attr("step");
    if (s && lower(*s) == "any") return 0;
    if (!s || !valid_float(*s) || strtod(s->c_str(), nullptr) <= 0) return dflt;
    double n = strtod(s->c_str(), nullptr);
    if (type == "date" || type == "week" || type == "month") n = std::max(1.0, std::round(n));
    return n * scale;
}
double step_base(const Node* e, const std::string& type) {
    const std::string* min = e->attr("min");
    const std::string* value = e->attr("value");
    double b = min ? input_number(e, *min) : NAN;
    if (std::isnan(b) && value) b = input_number(e, *value);
    return std::isnan(b) ? (type == "week" ? -259200000.0 : 0) : b;
}
bool numeric_type(const std::string& t) {
    return t == "number" || t == "range" || t == "date" || t == "month" || t == "week" || t == "time" || t == "datetime-local";
}
}  // namespace
bool validation_candidate(const Node* e) {
    if (e->ns != 0 || e->type != Node::T::Element) return false;
    if (form_associated_custom(e)) {  // (barred when disabled, read-only, or in a datalist: 4.10.20.1)
        if (e->attr("readonly") || actually_disabled(e)) return false;
    } else if (e->is("input")) {
        std::string t = input_type(e);
        if (t == "hidden" || t == "reset" || t == "button") return false;
    } else if (e->is("button")) {
        const std::string* t = e->attr("type");
        std::string type = t ? lower(*t) : "submit";
        if (type == "reset" || type == "button") return false;
    } else if (!e->is("select") && !e->is("textarea"))
        return false;
    if (read_only(e) || actually_disabled(e)) return false;
    for (const Node* p = e->parent; p; p = p->parent)
        if (p->is("datalist")) return false;
    return true;
}
bool has_range_limits(const Node* e) {
    if (!e->is("input")) return false;
    std::string t = input_type(e);
    return numeric_type(t) && (t == "range" || e->attr("min") || e->attr("max"));
}
uint16_t control_validity(const Node* e) {
    if (form_associated_custom(e)) return e->custom->validity;
    uint16_t v = 0;
    if (e->control && !e->control->customError.empty()) v |= V_CustomError;
    if (!e->is("input") && !e->is("select") && !e->is("textarea")) return v;
    std::string type = e->is("input") ? input_type(e) : "";
    std::string value = narrow(control_value(e));
    bool mutable_ = !actually_disabled(e) && !read_only(e);
    if (e->attr("required") && mutable_) {
        if (e->is("select")) {
            auto opts = select_options(e);
            const Node* placeholder = nullptr;
            if (!e->attr("multiple") && (!e->attr("size") || atoi(e->attr("size")->c_str()) <= 1) && !opts.empty() && option_value(opts[0]).empty() &&
                opts[0]->parent == e)
                placeholder = opts[0];
            int selected = 0;
            bool onlyPlaceholder = true;
            for (Node* o : opts)
                if (option_selected(o)) {
                    ++selected;
                    if (o != placeholder) onlyPlaceholder = false;
                }
            if (!selected || onlyPlaceholder) v |= V_ValueMissing;
        } else if (type == "checkbox") {
            if (!control_checked(e)) v |= V_ValueMissing;
        } else if (type == "radio") {  // no radio button of its group is checked
            const std::string* name = e->attr("name");
            bool any = control_checked(e);
            if (name && !name->empty()) {
                const Node* root = e;
                while (root->parent) root = root->parent;
                Node* form = form_owner(const_cast<Node*>(e));
                std::vector<const Node*> st{root};
                while (!st.empty() && !any) {
                    const Node* n = st.back();
                    st.pop_back();
                    if (n->is("input") && input_type(n) == "radio" && n->attr("name") && *n->attr("name") == *name &&
                        form_owner(const_cast<Node*>(n)) == form && control_checked(n))
                        any = true;
                    for (auto& k : n->kids) st.push_back(k.get());
                }
            }
            if (!any) v |= V_ValueMissing;
        } else if (type == "file") {
            if (!e->control || e->control->fileNames.empty()) v |= V_ValueMissing;
        } else if (e->is("textarea") || readonly_applies(type)) {
            if (value.empty()) v |= V_ValueMissing;
        }
    }
    if (!e->is("input") || value.empty()) return v;
    std::vector<std::string> values{value};
    if (type == "email" && e->attr("multiple")) {
        values.clear();
        size_t i = 0;
        while (i <= value.size()) {
            size_t c = std::min(value.find(',', i), value.size());
            std::string one = value.substr(i, c - i);
            size_t a = one.find_first_not_of(" \t\n\f\r"), b = one.find_last_not_of(" \t\n\f\r");
            values.push_back(a == std::string::npos ? "" : one.substr(a, b - a + 1));
            i = c + 1;
        }
    }
    if (type == "email") {  // a valid email address (4.10.5.1.5)
        static const std::regex email(
            R"(^[a-zA-Z0-9.!#$%&'*+/=?^_`{|}~-]+@[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(?:\.[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$)");
        for (auto& one : values)
            if (!std::regex_match(one, email)) v |= V_TypeMismatch;
    } else if (type == "url") {  // a valid absolute URL: a scheme, and for the special ones a URL that parses
        size_t colon = value.find(':');
        bool ok = colon != std::string::npos && colon > 0 && isalpha((unsigned char)value[0]);
        for (size_t i = 1; ok && i < colon; ++i) ok = isalnum((unsigned char)value[i]) || value[i] == '+' || value[i] == '-' || value[i] == '.';
        std::string scheme = ok ? lower(value.substr(0, colon)) : "";
        if (ok && (scheme == "http" || scheme == "https" || scheme == "ftp" || scheme == "ws" || scheme == "wss" || scheme == "file"))
            ok = Url::parse(value).valid;
        if (!ok) v |= V_TypeMismatch;
    }
    if (const std::string* pattern = e->attr("pattern"); pattern && (type == "text" || type == "search" || type == "url" || type == "tel" ||
                                                                       type == "email" || type == "password")) {
        try {  // the pattern as an ECMAScript regular expression of the whole value; one that does not compile is ignored
            std::regex re("^(?:" + *pattern + ")$", std::regex::ECMAScript);
            for (auto& one : values)
                if (!std::regex_match(one, re)) v |= V_PatternMismatch;
        } catch (const std::regex_error&) {
        }
    }
    if (numeric_type(type)) {
        double n = input_number(e, value);
        if (!std::isnan(n)) {
            const std::string* mn = e->attr("min");
            const std::string* mx = e->attr("max");
            double lo = mn ? input_number(e, *mn) : NAN, hi = mx ? input_number(e, *mx) : NAN;
            if (type == "range") {
                if (std::isnan(lo)) lo = 0;
                if (std::isnan(hi)) hi = 100;
            }
            if (!std::isnan(lo) && n < lo) v |= V_RangeUnderflow;
            if (!std::isnan(hi) && n > hi) v |= V_RangeOverflow;
            double step = allowed_step(e, type);
            if (step > 0) {
                double off = (n - step_base(e, type)) / step;
                if (std::fabs(off - std::round(off)) > 1e-9) v |= V_StepMismatch;
            }
        }
    }
    return v;
}
bool control_indeterminate(const Node* e) {
    if (e->is("input")) {
        std::string type = input_type(e);
        if (type == "checkbox") return e->control && e->control->indeterminate;
        if (type != "radio") return false;
        // a radio button whose group has none checked
        const std::string* name = e->attr("name");
        if (control_checked(e)) return false;
        if (!name || name->empty()) return true;
        const Node* root = e;
        while (root->parent) root = root->parent;
        Node* form = form_owner(const_cast<Node*>(e));
        std::vector<const Node*> st{root};
        while (!st.empty()) {
            const Node* n = st.back();
            st.pop_back();
            if (n->is("input") && input_type(n) == "radio" && n->attr("name") && *n->attr("name") == *name && form_owner(const_cast<Node*>(n)) == form &&
                control_checked(n))
                return false;
            for (auto& k : n->kids) st.push_back(k.get());
        }
        return true;
    }
    return e->is("progress") && !e->attr("value");
}
namespace {
int strong_direction(const std::string& utf8) {  // the first strong character's: 1 right to left, 0 left to right, -1 none
    std::wstring w = widen(utf8);
    for (wchar_t c : w) {
        if ((c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF)) return 1;
        if (iswalpha(c)) return 0;
    }
    return -1;
}
int auto_direction(const Node* e) {  // dir=auto: the first strong character of its text, skipping what has a direction of its own
    if (e->is("input") || e->is("textarea")) return strong_direction(narrow(control_value(e)));
    for (auto& k : e->kids) {
        if (k->type == Node::T::Text) {
            int d = strong_direction(k->text);
            if (d >= 0) return d;
        } else if (k->type == Node::T::Element && !k->is("bdi") && !k->is("script") && !k->is("style") && !k->is("textarea") && !k->attr("dir")) {
            int d = auto_direction(k.get());
            if (d >= 0) return d;
        }
    }
    return -1;
}
}  // namespace
bool rtl_directionality(const Node* e) {
    for (const Node* n = e; n && n->type == Node::T::Element; n = n->parent) {
        const std::string* d = n->attr("dir");
        if (!d && n->is("bdi")) return auto_direction(n) == 1;  // (a bdi's dir is auto when it has none: 4.5.24)
        if (!d) continue;
        std::string v = lower(*d);
        if (v == "rtl") return true;
        if (v == "ltr") return false;
        if (v == "auto") return auto_direction(n) == 1;
    }
    return false;
}
bool closed_details(const Node* n) { return n->type == Node::T::Element && n->ns == 0 && n->name == "details" && !n->attr("open"); }
const std::string* frame_source(const Node* n) {
    if (n->type != Node::T::Element || n->ns != 0) return nullptr;
    return n->name == "iframe" || n->name == "embed" ? n->attr("src") : n->name == "object" ? n->attr("data") : nullptr;
}
const std::string* svg_href(const Node* n) {
    const std::string* href = n->attr("href");
    return href ? href : n->attr("xlink:href");
}
std::string fe_image_source(const Node* n) {
    const std::string* href = n->type == Node::T::Element && n->ns == 1 && n->name == "feimage" ? svg_href(n) : nullptr;
    std::string source(href ? trim(*href) : std::string_view());
    return source.empty() || source[0] == '#' ? std::string() : source;
}
bool frame_host(const Node* n) {
    if (n->type != Node::T::Element || n->ns != 0) return false;
    if (n->name == "iframe") return true;
    const std::string* src = frame_source(n);
    return (n->name == "object" || n->name == "embed") && src && !trim(*src).empty();
}

// Parse a sandboxing directive (HTML 7.1.5): its tokens, split on ASCII whitespace and compared ASCII
// case-insensitively, lift flags; unknown tokens are ignored
uint32_t parse_sandbox(const std::string& value) {
    uint32_t flags = SB_Navigation | SB_Popups | SB_TopNavigation | SB_TopNavigationActivated | SB_Origin | SB_Forms | SB_Scripts |
                     SB_AutomaticFeatures | SB_Modals;
    bool top = false, topActivated = false;
    auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; };
    size_t i = 0;
    while (i < value.size()) {
        while (i < value.size() && space(value[i])) ++i;
        size_t start = i;
        while (i < value.size() && !space(value[i])) ++i;
        std::string token = lower(value.substr(start, i - start));
        if (token == "allow-same-origin") flags &= ~SB_Origin;
        else if (token == "allow-scripts") flags &= ~(SB_Scripts | SB_AutomaticFeatures);
        else if (token == "allow-forms") flags &= ~SB_Forms;
        else if (token == "allow-modals") flags &= ~SB_Modals;
        else if (token == "allow-popups") flags &= ~SB_Popups;
        else if (token == "allow-top-navigation") top = true;
        else if (token == "allow-top-navigation-by-user-activation") topActivated = true;
    }
    if (top) flags &= ~(SB_TopNavigation | SB_TopNavigationActivated);
    else if (topActivated) flags &= ~SB_TopNavigationActivated;
    return flags;
}

// Ids, classes and child positions for every node under root, template contents and shadow trees included
void prepare_subtree(Node* root) {
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        if (n->content) stack.push_back(n->content.get());
        if (n->shadow) stack.push_back(n->shadow.get());
        if (n->type == Node::T::Element) {
            if (auto v = n->attr("id")) n->id = *v;
            n->classes.clear();
            if (auto c = n->attr("class")) {
                std::string_view s = *c;
                size_t i = 0;
                while (i < s.size()) {
                    while (i < s.size() && isws(s[i])) ++i;
                    size_t j = i;
                    while (j < s.size() && !isws(s[j])) ++j;
                    if (j > i) n->classes.emplace_back(s.substr(i, j - i));
                    i = j;
                }
            }
        }
        uint32_t ec = 0, idx = 0;
        for (auto& k : n->kids)
            if (k->type == Node::T::Element) ++ec;
        for (auto& k : n->kids) {
            if (k->type == Node::T::Element) {
                k->elemIndex = idx++;
                k->elemCount = ec;
            }
            stack.push_back(k.get());
        }
    }
}

// The document's html, head and body elements, title, base URL and size, once the parser is done. The contents of
// templates are prepared too, though they are no part of the document.
void finalize_document(Document& d) {
    prepare_subtree(d.root.get());
    d.html = d.head = d.body = nullptr;
    for (auto& k : d.root->kids)
        if (k->type == Node::T::Element) {
            d.html = k.get();
            break;
        }
    if (d.html)
        for (auto& k : d.html->kids) {
            if (!d.head && k->is("head")) d.head = k.get();
            if (!d.body && (k->is("body") || k->is("frameset"))) d.body = k.get();
        }
    size_t count = 0;
    std::vector<Node*> stack{d.root.get()};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        ++count;
        if (n->type == Node::T::Element) {
            if (d.title.empty() && n->name == "title" && n->ns == 0) {
                std::string t = text_content(n), out;
                bool sp = false;
                for (char ch : t) {
                    if (isws(ch)) {
                        sp = !out.empty();
                    } else {
                        if (sp) out += ' ';
                        sp = false;
                        out += ch;
                    }
                }
                d.title = out;
            }
            if (n->name == "base" && d.baseUrl.empty())
                if (auto h = n->attr("href")) d.baseUrl = resolve_url(d.url, *h);
        }
        if (n->shadow) stack.push_back(n->shadow.get());
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) stack.push_back(it->get());
    }
    d.nodeCount = count;
    if (d.baseUrl.empty()) d.baseUrl = d.url;
}

// ---- form submission bodies (HTML 4.10.21.8)
std::string crlf_normalize(std::string_view v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '\r' || v[i] == '\n') {
            out += "\r\n";
            if (v[i] == '\r' && i + 1 < v.size() && v[i + 1] == '\n') ++i;
        } else {
            out += v[i];
        }
    }
    return out;
}
std::string multipart_form_data(const std::vector<FormEntry>& entries, const std::string& boundary) {
    auto escape = [](const std::string& s) {  // (a name or a file name: LF, CR and " as %0A, %0D and %22)
        std::string out;
        for (char c : s) out += c == '\n' ? std::string("%0A") : c == '\r' ? std::string("%0D") : c == '"' ? std::string("%22") : std::string(1, c);
        return out;
    };
    std::string out;
    for (const FormEntry& e : entries) {
        out += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + escape(crlf_normalize(e.name)) + "\"";
        if (e.file) out += "; filename=\"" + escape(e.fileName) + "\"\r\nContent-Type: " + (e.fileType.empty() ? "application/octet-stream" : e.fileType);
        out += "\r\n\r\n" + (e.file ? e.value : crlf_normalize(e.value)) + "\r\n";
    }
    return out + "--" + boundary + "--\r\n";
}
std::string text_plain_form(const std::vector<FormEntry>& entries) {
    std::string out;
    for (const FormEntry& e : entries) out += crlf_normalize(e.name) + "=" + crlf_normalize(e.file ? e.fileName : e.value) + "\r\n";
    return out;
}
std::string form_boundary() {
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    std::random_device rd;
    std::string b = "----TinyBrowserFormBoundary";
    for (int i = 0; i < 16; ++i) b += chars[rd() % 62];
    return b;
}

}  // namespace tb
