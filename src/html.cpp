#include "html.h"

#include <cstring>
#include <initializer_list>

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
    bool generated = n->before || n->after || n->marker;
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
        for (auto& k : from->kids) mixed_.push_back(k.get());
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
bool closed_details(const Node* n) { return n->type == Node::T::Element && n->ns == 0 && n->name == "details" && !n->attr("open"); }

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

}  // namespace tb
