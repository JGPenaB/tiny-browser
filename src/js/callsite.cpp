// TypeErrors that name the code a value came from, worded as V8 words them (src/execution/messages.cc and
// runtime-internal.cc): the expression is read again from the source and printed the way V8's CallPrinter prints it
// (src/ast/prettyprinter.cc), as in "o.f is not a function"; where no expression is known the value is described
// instead (BuildDefaultCallSite), as in "number 5 is not iterable (...)". ECMA-262 leaves the wording of error
// messages to implementations; these follow Chrome's.
#include <algorithm>
#include <cmath>

#include "bytecode.h"
#include "parse.h"

namespace tb::js {

namespace {

const std::u16string_view kIntermediate = u"(intermediate value)";

// The literal an expression amounts to once V8's parser has folded it (Parser::BuildUnaryExpression and
// ShortcutLiteralBinaryExpression): "1 + 1" is the literal 2 and "'a' + 'b'" the literal "ab".
struct Literal {
    enum Kind : uint8_t { None, Number, String, Boolean, Null } kind = None;
    double num = 0;  // Boolean: 1 true, 0 false
    std::u16string str;
    bool folded = false;  // a string made by folding: as a key it prints quoted in brackets, not after a dot

    static Literal of(Kind kind, double num, std::u16string str = {}, bool folded = false) { return {kind, num, std::move(str), folded}; }
};

bool truthy(const Literal& l) {
    switch (l.kind) {
        case Literal::Number: return l.num != 0 && l.num == l.num;
        case Literal::String: return !l.str.empty();
        case Literal::Boolean: return l.num != 0;
        default: return false;
    }
}

Literal literalOf(Vm& vm, const Node* n) {
    switch (n->type) {
        case N::Num: return Literal::of(Literal::Number, n->num);
        case N::Str: return Literal::of(Literal::String, 0, n->str->s);
        case N::Template:  // without substitutions V8 reads it as a string literal
            if (n->list.empty() && !n->strs.empty() && n->strs[0]) return Literal::of(Literal::String, 0, n->strs[0]->s);
            return {};
        case N::True: return Literal::of(Literal::Boolean, 1);
        case N::False: return Literal::of(Literal::Boolean, 0);
        case N::Null: return Literal::of(Literal::Null, 0);
        case N::Unary: {
            Literal x = literalOf(vm, n->a);
            if (x.kind == Literal::None) return {};
            if (n->op == P_Bang) return Literal::of(Literal::Boolean, !truthy(x));
            if (x.kind != Literal::Number) return {};
            if (n->op == P_Minus) return Literal::of(Literal::Number, -x.num);
            if (n->op == P_Plus) return x;
            if (n->op == P_Tilde) return Literal::of(Literal::Number, ~vm.toInt32(Value::num(x.num)));
            return {};
        }
        case N::Binary: {
            Literal x = literalOf(vm, n->a);
            if (x.kind == Literal::None) return {};
            Literal y = literalOf(vm, n->b);
            if (n->op == P_Plus && x.kind == Literal::String && y.kind == Literal::String) return Literal::of(Literal::String, 0, x.str + y.str, true);
            if (x.kind != Literal::Number || y.kind != Literal::Number) return {};
            int op;
            switch (n->op) {  // the operators V8 folds
                case P_Plus: return Literal::of(Literal::Number, x.num + y.num);
                case P_Minus: op = OP_Sub; break;
                case P_Star: op = OP_Mul; break;
                case P_Slash: op = OP_Div; break;
                case P_Percent: op = OP_Mod; break;
                case P_StarStar: op = OP_Exp; break;
                case P_Pipe: op = OP_BitOr; break;
                case P_Amp: op = OP_BitAnd; break;
                case P_Caret: op = OP_BitXor; break;
                case P_Shl: op = OP_Shl; break;
                case P_Shr: op = OP_Shr; break;
                case P_UShr: op = OP_UShr; break;
                default: return {};
            }
            return Literal::of(Literal::Number, vm.arith(op, Value::num(x.num), Value::num(y.num)).number());
        }
        default: return {};
    }
}

const char16_t* operatorText(uint8_t op) {
    switch (op) {
        case P_Plus: return u"+";
        case P_Minus: return u"-";
        case P_Star: return u"*";
        case P_Slash: return u"/";
        case P_Percent: return u"%";
        case P_StarStar: return u"**";
        case P_Shl: return u"<<";
        case P_Shr: return u">>";
        case P_UShr: return u">>>";
        case P_Amp: return u"&";
        case P_Pipe: return u"|";
        case P_Caret: return u"^";
        case P_AndAnd: return u"&&";
        case P_OrOr: return u"||";
        case P_QQ: return u"??";
        case P_EqEq: return u"==";
        case P_Ne: return u"!=";
        case P_SEq: return u"===";
        case P_SNe: return u"!==";
        case P_Lt: return u"<";
        case P_Gt: return u">";
        case P_Le: return u"<=";
        case P_Ge: return u">=";
        case P_In: return u"in";
        case P_InstanceOf: return u"instanceof";
        case P_Bang: return u"!";
        case P_Tilde: return u"~";
        case P_Typeof: return u"typeof";
        case P_Void: return u"void";
        case P_Delete: return u"delete";
        case P_Inc: return u"++";
        case P_Dec: return u"--";
        default: return u"";
    }
}

bool isComparison(uint8_t op) {
    return op == P_EqEq || op == P_Ne || op == P_SEq || op == P_SNe || op == P_Lt || op == P_Gt || op == P_Le || op == P_Ge ||
           op == P_In || op == P_InstanceOf;
}

// V8's CallPrinter once it has found the failing code: names, properties, literals and operators as written, and
// "(intermediate value)" for what it does not spell out (calls' arguments, function bodies, conditionals...).
struct Printer {
    Vm& vm;
    bool iterator = false;  // the value was to be iterated (is_iterator_error_): calls print without "(...)"
    std::u16string out;
    int prints = 0;

    void print(std::u16string_view s) {
        out += s;
        ++prints;
    }
    // CallPrinter::Find: shown, the node is printed, and "(intermediate value)" stands in if that printed nothing
    void find(const Node* n, bool show) {
        if (show) {
            int before = prints;
            visit(n);
            if (prints != before) return;
        }
        print(kIntermediate);
    }
    void literal(const Literal& l, bool quote) {
        switch (l.kind) {
            case Literal::Number: print(vm.numberToString(l.num)->s); break;
            case Literal::String:
                if (quote) print(u"\"");
                print(l.str);
                if (quote) print(u"\"");
                break;
            case Literal::Boolean: print(l.num ? u"true" : u"false"); break;
            case Literal::Null: print(u"null"); break;
            default: break;
        }
    }
    void callee(const Node* call) {
        if (call->a->type == N::Super) print(u"super");
        else find(call->a, true);
    }
    void visit(const Node* n) {
        Literal l = literalOf(vm, n);
        if (l.kind != Literal::None) return literal(l, true);
        bool optional = (n->flags & NF_OPTIONAL) != 0;
        switch (n->type) {
            case N::Ident: print(n->str->s); break;
            case N::This: print(u"this"); break;
            case N::NewTarget: print(u".new.target"); break;  // the name of the variable V8 keeps it in
            case N::Regex: {
                print(u"/");
                print(n->str->s);
                print(u"/");
                std::u16string_view flags = n->str2 ? std::u16string_view(n->str2->s) : std::u16string_view();
                for (char16_t c : std::u16string_view(u"dgilmsuvy"))  // V8 lists the flags in this order
                    if (flags.find(c) != flags.npos) print(std::u16string_view(&c, 1));
                break;
            }
            case N::Template:
                for (const Node* e : n->list) find(e, true);
                break;
            case N::Array:
            case N::ArrayPat:
                print(u"[");
                for (size_t i = 0; i < n->list.size(); ++i) {
                    if (i) print(u",");
                    if (n->list[i]->type != N::Hole) find(n->list[i], true);
                }
                print(u"]");
                break;
            case N::Object:
            case N::ObjectPat:
                print(u"{");
                for (size_t i = 0; i < n->list.size(); ++i) print(kIntermediate);
                print(u"}");
                break;
            case N::Function: {
                // one for each statement V8 has in the body: a generator's starts with a yield, and parameters that
                // are more than names get one that sets them up
                const FunctionInfo* f = n->fn;
                size_t statements = f->body.size() + f->isGenerator + !f->simpleParams;
                for (size_t i = 0; i < statements; ++i) print(kIntermediate);
                break;
            }
            case N::Class:  // one for the heritage and each method and private field (V8's public and private members)
                if (n->a) print(kIntermediate);
                for (const Node* m : n->list)
                    if (m->op != 255 && m->op != PK_STATIC_BLOCK && (m->op != PK_FIELD || (m->flags & NF_PRIVATE))) print(kIntermediate);
                break;
            case N::Member:
                find(n->a, true);
                print(optional ? u"?." : u".");
                print(n->str->s);
                break;
            case N::Index: {
                Literal key = literalOf(vm, n->b);
                find(n->a, true);
                if (key.kind == Literal::String && !key.folded && !(n->flags & NF_PRIVATE)) {
                    print(optional ? u"?." : u".");
                    print(key.str);
                } else {
                    if (optional) print(u"?.");
                    print(u"[");
                    find(n->b, true);
                    print(u"]");
                }
                break;
            }
            case N::Call:
            case N::TaggedTemplate:
                callee(n);
                if (!iterator) print(u"(...)");
                break;
            case N::Cond:  // one for each of its three parts
                print(kIntermediate);
                print(kIntermediate);
                print(kIntermediate);
                break;
            case N::New:  // a `new` that did not fail prints neither what it constructed nor its arguments
            case N::OptChain:
            case N::Yield:
            case N::Await:
                print(kIntermediate);
                break;
            case N::Unary:
                print(u"(");
                print(operatorText(n->op));
                if (n->op == P_Typeof || n->op == P_Void || n->op == P_Delete) print(u" ");
                find(n->a, true);
                print(u")");
                break;
            case N::Update:
                print(u"(");
                if (n->flags & NF_PREFIX) print(operatorText(n->op));
                find(n->a, true);
                if (!(n->flags & NF_PREFIX)) print(operatorText(n->op));
                print(u")");
                break;
            case N::Binary:
            case N::Logical: {
                // V8 makes a run of one operator, `a + b + c` and `(a + b) + c`, a single n-ary operation; comparisons
                // and ** stay binary
                std::vector<const Node*> operands{n->b};
                const Node* x = n;
                while (!isComparison(n->op) && n->op != P_StarStar && x->a->type == n->type && x->a->op == n->op &&
                       literalOf(vm, x->a).kind == Literal::None) {
                    x = x->a;
                    operands.push_back(x->b);
                }
                operands.push_back(x->a);
                std::reverse(operands.begin(), operands.end());
                print(u"(");
                for (size_t i = 0; i < operands.size(); ++i) {
                    if (i) {
                        print(u" ");
                        print(operatorText(n->op));
                        print(u" ");
                    }
                    find(operands[i], true);
                }
                print(u")");
                break;
            }
            case N::Seq:
                print(u"(");
                for (size_t i = 0; i < n->list.size(); ++i) {
                    if (i) print(u" , ");
                    find(n->list[i], true);
                }
                print(u")");
                break;
            case N::Assign:
            case N::AssignPat: find(n->a, true); break;
            case N::Spread:
            case N::Rest:
                print(u"(...");
                find(n->a, true);
                print(u")");
                break;
            case N::ImportCall:
                print(u"ImportCall(");
                find(n->a, true);
                if (n->b) {
                    print(u", ");
                    find(n->b, true);
                }
                print(u")");
                break;
            default: break;  // super, BigInt literals: nothing
        }
    }
};

enum class Quoting : uint8_t { Callee, Value, Iterable, AsyncIterable };

// What `[text]` was read as: the expression in the brackets, or null when the text was not one expression
const Node* rootOf(const Ast& ast, bool inMethod) {
    if (!ast.top || ast.top->body.size() != 1 || ast.top->body[0]->type != N::ExprStmt) return nullptr;
    const Node* e = ast.top->body[0]->a;
    if (inMethod) {
        if (e->type != N::Object || e->list.size() != 1 || !e->list[0]->b || e->list[0]->b->type != N::Function) return nullptr;
        const FunctionInfo* f = e->list[0]->b->fn;
        if (f->body.size() != 1 || f->body[0]->type != N::ExprStmt) return nullptr;
        e = f->body[0]->a;
    }
    if (e->type != N::Array || e->list.size() != 1 || e->list[0]->type == N::Hole || e->list[0]->type == N::Spread) return nullptr;
    return e->list[0];
}

// How V8 names the expression the instruction `site` of p works on: empty when the compiler recorded none, its text
// cannot be read again, or V8 would not name it. For iteration, `shape` says what was named: 1 a call or `new` whose
// result was to be iterated, 2 the callee of an optional call (V8 finds the call rather than the iteration), else
// the iterated expression.
std::u16string quoteExpression(Vm& vm, const FuncProto* p, const Ins* site, Quoting how, int& shape) {
    shape = 0;
    if (!p || !site || !p->source) return {};
    uint32_t at = (uint32_t)(site - p->code.data());
    auto q = std::lower_bound(p->quotes.begin(), p->quotes.end(), at, [](const FuncProto::Quote& x, uint32_t a) { return x.at < a; });
    if (q == p->quotes.end() || q->at != at || q->end > p->source->size()) return {};
    std::u16string text = p->source->substr(q->start, q->end - q->start);
    // Alone, and inside an async generator method, where super, await and yield mean what they meant; a generator's
    // or async function's code is tried there first, as there `yield` or `await` alone means something else
    bool methodFirst = p->isGenerator || p->isAsync;
    for (int i = 0; i < 2; ++i) {
        bool inMethod = (i == 0) == methodFirst;
        Ast ast;
        ast.quoting = true;
        ast.src = std::make_shared<const std::u16string>(inMethod ? u"({ async *m() { [" + text + u"] } })" : u"[" + text + u"]");
        try {
            parseScript(vm, ast, false, nullptr);
        } catch (const SyntaxErr&) {
            continue;
        }
        const Node* root = rootOf(ast, inMethod);
        if (!root) continue;
        Printer pr{vm};
        if (how == Quoting::Iterable || how == Quoting::AsyncIterable) {
            bool async = how == Quoting::AsyncIterable;
            bool call = root->type == N::Call || root->type == N::TaggedTemplate || root->type == N::New;
            if (site->op != OP_ArraySpread && root->type == N::OptChain && !(root->flags & NF_PAREN)) {
                if (root->a->type != N::Call) return {};  // for-of finds nothing in `o?.a`
                shape = 2;
                pr.callee(root->a);
            } else if (call && !async) {  // the callee, with no "(...)" for the calls in it
                shape = 1;
                pr.iterator = true;
                if (root->type == N::New) pr.find(root->a, true);
                else pr.callee(root);
            } else {
                shape = call ? 1 : 0;
                pr.iterator = !async;
                pr.find(root, true);
            }
        } else if (how == Quoting::Callee && root->type == N::OptChain && !(root->flags & NF_PAREN)) {
            pr.find(root->a, true);  // the callee of `o?.a.f()` is the part of the chain before the call, not a chain
        } else
            pr.find(root, true);
        return pr.out;
    }
    return {};
}

}  // namespace

// BuildDefaultCallSite: the type, and the value itself when it is a primitive one can write
std::u16string Vm::callSite(Value v) {
    std::u16string s = typeOf(v)->s;
    if (v.isString()) {
        const std::u16string& str = v.asString()->s;
        s += u" \"";
        s += str.size() <= 100 ? str : str.substr(0, 100) + u"<...>";
        s += u'"';
    } else if (v.isNull()) {
        s += u" null";
    } else if (v.isBool()) {
        s += v.isTrue() ? u" true" : u" false";
    } else if (v.isNumber()) {
        s += u' ';
        s += numberToString(v.number())->s;
    }
    return s;
}

void Vm::throwNotCallable(Value v, const Ins* site, bool construct) {
    int shape;
    std::u16string text = quoteExpression(*this, frames.empty() ? nullptr : frames.back().code, site, Quoting::Callee, shape);
    if (text.empty()) text = callSite(v);
    throwError(Err::TypeError, text + (construct ? u" is not a constructor" : u" is not a function"));
}

void Vm::throwNotIterable(Value v, const Ins* site, bool async, Value method) {
    const FuncProto* p = frames.empty() ? nullptr : frames.back().code;
    int shape;
    if (site && site->op == OP_ArraySpread && site->c == 1) {  // a spread argument: V8's ThrowSpreadArgError
        if (!v.isNullish()) throwError(Err::TypeError, "Spread syntax requires ...iterable[Symbol.iterator] to be a function");
        std::u16string text = quoteExpression(*this, p, site, Quoting::Value, shape);
        if (text.empty()) text = callSite(v);
        throwError(Err::TypeError, text + u" is not iterable (cannot read property " + (v.isNull() ? u"null)" : u"undefined)"));
    }
    std::u16string text = quoteExpression(*this, p, site, async ? Quoting::AsyncIterable : Quoting::Iterable, shape);
    std::u16string what = async ? u"async iterable" : u"iterable";
    if (async && (text.empty() || shape == 2)) {  // V8 says this of the method it was to call
        if (text.empty()) text = callSite(method);
        throwError(Err::TypeError, text + u" is not a function");
    }
    if (text.empty() || shape == 2) {
        if (text.empty()) text = callSite(v);
        throwError(Err::TypeError, text + u" is not iterable (cannot read property Symbol(Symbol.iterator))");
    }
    if (shape == 1) throwError(Err::TypeError, text + u" is not a function or its return value is not " + what);
    throwError(Err::TypeError, text + u" is not " + what);
}

void Vm::throwNotCoercible(Value v, const Ins* site) {
    const FuncProto* p = frames.back().code;
    const char16_t* as = v.isNull() ? u"null" : u"undefined";
    std::u16string key = site->b ? p->consts[site->b - 1u].asString()->s : u"";
    if (site->c == 1) throwError(Err::TypeError, u"Cannot read properties of " + std::u16string(as) + u" (reading '" + key + u"')");
    int shape;
    std::u16string text = quoteExpression(*this, p, site, Quoting::Value, shape);
    if (text.empty()) text = callSite(v);
    if (site->b) throwError(Err::TypeError, u"Cannot destructure property '" + key + u"' of '" + text + u"' as it is " + as + u".");
    throwError(Err::TypeError, u"Cannot destructure '" + text + u"' as it is " + as + u".");
}

}  // namespace tb::js
