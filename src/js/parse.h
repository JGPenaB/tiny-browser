// AST, scopes and the parser interface for the JavaScript engine.
#pragma once
#include "js.h"

namespace tb::js {

// Punctuators and operator keywords.
enum P : uint8_t {
    P_LBrace, P_RBrace, P_LParen, P_RParen, P_LBrack, P_RBrack, P_Dot, P_Ellipsis, P_Semi, P_Comma,
    P_Lt, P_Gt, P_Le, P_Ge, P_EqEq, P_Ne, P_SEq, P_SNe,
    P_Plus, P_Minus, P_Star, P_Slash, P_Percent, P_StarStar, P_Inc, P_Dec,
    P_Shl, P_Shr, P_UShr, P_Amp, P_Pipe, P_Caret, P_Bang, P_Tilde, P_AndAnd, P_OrOr, P_QQ,
    P_Question, P_QDot, P_Colon,
    P_Assign, P_PlusEq, P_MinusEq, P_StarEq, P_SlashEq, P_PercentEq, P_StarStarEq, P_ShlEq, P_ShrEq, P_UShrEq,
    P_AmpEq, P_PipeEq, P_CaretEq, P_AndAndEq, P_OrOrEq, P_QQEq, P_Arrow,
    P_Typeof, P_Void, P_Delete, P_In, P_InstanceOf, P_None
};

enum class N : uint8_t {
    Num, BigInt, Str, Template, TaggedTemplate, Regex, Ident, This, Super, NewTarget, Null, True, False,
    Array, Object, Property, Function, Class,
    Unary, Update, Binary, Logical, Assign, Cond, Call, New, Member, Index, OptChain, Spread, Seq, Yield, Await, Hole,
    ArrayPat, ObjectPat, AssignPat, Rest,
    VarDecl, Declarator, ExprStmt, Block, Empty, If, For, ForIn, ForOf, While, DoWhile, Return, Break, Continue, Throw,
    Try, Switch, Case, Labeled, Debugger, Program, ImportCall, With
};

enum : uint16_t {
    NF_COMPUTED = 1, NF_STATIC = 2, NF_SHORTHAND = 4, NF_OPTIONAL = 8, NF_PREFIX = 16, NF_DELEGATE = 32, NF_PRIVATE = 64,
    NF_PAREN = 128, NF_EXPRBODY = 256, NF_AWAIT = 512, NF_EVAL = 1024, NF_TRAILING = 2048, NF_DYN = 4096, NF_INPARAM = 8192,
    NF_USING = 16384  // a VarDecl written `using` (with NF_AWAIT: `await using`)
};
enum : uint8_t { PK_INIT, PK_GET, PK_SET, PK_METHOD, PK_SPREAD, PK_FIELD, PK_STATIC_BLOCK };
enum : uint8_t { VK_VAR, VK_LET, VK_CONST, VK_PARAM, VK_FUNC, VK_CLASS, VK_CATCH, VK_FUNCNAME, VK_PSEUDO, VK_PRIVATE, VK_IMPORT };

struct Scope;
struct FunctionInfo;

struct Variable {
    JSString* name = nullptr;
    uint8_t kind = VK_VAR;
    bool captured = false, needsTdz = false, isGlobal = false;
    int reg = -1, slot = -1;
    Scope* scope = nullptr;
    uint32_t declEnd = 0;
    bool annexB = false;              // a `var` that exists only because a block-level function shares its name
    bool special = false;             // VK_FUNC declared by a generator or async function: a block may not declare it twice
    Variable* initFrom = nullptr;     // a body-level `var` that starts with the value of the parameter of the same name
    int argIndex = -1;                // a parameter tied to arguments[argIndex] (a mapped arguments object, 10.4.4)
    Variable* importNs = nullptr;     // VK_IMPORT: the variable holding the source module's namespace
    JSString* importName = nullptr;  // VK_IMPORT: the export it stands for (null: the namespace itself)
};

struct Node {
    N type;
    uint8_t op = 0;
    uint16_t flags = 0;
    uint32_t line = 0, pos = 0;
    // The text of an expression that error messages may quote (see quoteExpression), when end > start
    uint32_t start = 0, end = 0;
    Node *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr;
    std::vector<Node*> list;
    JSString* str = nullptr;
    JSString* str2 = nullptr;
    double num = 0;
    Variable* var = nullptr;
    Variable* var2 = nullptr;  // class declaration: the binding in the enclosing scope (var is the one inside the class)
    Scope* scope = nullptr;
    FunctionInfo* fn = nullptr;
    std::vector<JSString*> strs;  // template quasis: cooked, raw, cooked, raw...
};

struct Scope {
    enum K : uint8_t { Global, Function, Block, Catch, Class, For, With } kind = Block;
    Variable* withVar = nullptr;  // With: the hidden variable holding the object
    Scope* parent = nullptr;
    FunctionInfo* fn = nullptr;
    std::vector<Variable*> vars;
    std::unordered_map<JSString*, Variable*> map;
    std::vector<std::pair<Node*, bool>> refs;  // unresolved identifier references (node, crossed a function boundary)
    bool hasEval = false;
    bool catchBody = false;            // the block of a catch clause: its names must not repeat the parameter's
    bool varScope = false;             // the body of a function whose parameters hold expressions: its `var`s live here (10.2.11 step 28)
    uint8_t usingKind = 0;             // holds `using` declarations (1) or `await using` ones too (2): its resources are disposed when it is left
    bool isSwitch = false;             // the case block of a switch: no `using` directly inside
    std::vector<JSString*> varNames;   // `var`s declared in nested blocks that are hoisted through this scope  // a direct eval call sits inside: every variable must stay reachable by name
    std::vector<Node*> funcDecls;              // function declarations hoisted to the top of this scope
    // filled in by the compiler
    bool hasCtx = false;
    int ctxSlots = 0;
    size_t mapped = 0;  // how many of vars are in map: variables are added at the end, and only those get mapped
    Variable* find(JSString* name) {
        if (vars.size() <= 8) {
            for (Variable* v : vars)
                if (v->name == name) return v;
            return nullptr;
        }
        // the first of a name wins, as in the search above. Rebuilding the whole map whenever a variable had been
        // added made declaring n variables cost n squared, which took seconds for the large scripts of some sites.
        for (; mapped < vars.size(); ++mapped) map.emplace(vars[mapped]->name, vars[mapped]);
        auto it = map.find(name);
        return it == map.end() ? nullptr : it->second;
    }
    void forget() {  // after a variable was taken out of vars
        map.clear();
        mapped = 0;
    }
};

struct FunctionInfo {
    Scope* scope = nullptr;
    std::vector<Node*> params;
    std::vector<Node*> body;
    JSString* name = nullptr;
    JSString* debugName = nullptr;  // FuncProto::debugName
    bool isArrow = false, isAsync = false, isGenerator = false, isMethod = false, isGetter = false, isSetter = false,
         isClassCtor = false, isDerived = false, strict = false, isDecl = false, exprBody = false, usesSuper = false,
         isFieldInit = false, isEvalBody = false, isStaticBlock = false, simpleParams = true, dupParams = false,
         hasUseStrict = false, strictNames = false, namesValue = false;
    Variable *thisVar = nullptr, *argsVar = nullptr, *selfVar = nullptr, *newTargetVar = nullptr;
    Variable* ctorVar = nullptr;  // the running function itself, for a super() call made from an arrow function or eval
    Variable* evalVars = nullptr;  // sloppy function with a direct eval: holds the object of variables eval creates
    Scope* bodyScope = nullptr;    // the separate scope of the body, when the parameters hold expressions
    Variable* mappedVar = nullptr; // hidden: the mapped arguments object, so that assignments to parameters can reach it
    uint32_t srcStart = 0, srcEnd = 0, line = 0;
    int length = 0;
    FunctionInfo* parent = nullptr;
};

struct Ast {
    std::deque<Node> nodes;
    std::deque<Variable> vars;
    std::deque<Scope> scopes;
    std::deque<FunctionInfo> fns;
    FunctionInfo* top = nullptr;
    std::shared_ptr<const std::u16string> src;
    std::unordered_map<const Node*, JSString*> classDebugNames;  // of classes with no name: FuncProto::debugName
    uint32_t firstLine = 1;    // the line of its file the text starts on (a script inside a page)
    uint32_t firstColumn = 1;  // and the column of that line
    bool quoting = false;      // a piece of code read again to quote it in an error message: its private names need no class
    std::vector<uint32_t> lineStarts;  // where each line of the text starts (made when first asked for)
    // The column of a place in the text, from 1, in UTF-16 units, its lines ending where the lexer counts them
    uint32_t column(uint32_t pos);
    // ES module being compiled (moduleFn is null for scripts). ECMA-262 16.2.1.7: the fields below are the
    // module record's [[RequestedModules]], import entries and local/indirect/star export entries.
    struct Export {
        JSString* name;        // exported name
        JSString* local;       // module-scope variable, or null for a re-export
        Variable* var;         // resolved local
        int request;           // index into requests for a re-export, else -1
        JSString* importName;  // name in the source module (null: its whole namespace)
        uint32_t line;
    };
    struct Import {
        int request;
        JSString* name;
    };
    // Names that may be found at run time in a `with` object or among eval-made variables: for each such
    // identifier, the hidden variables holding those objects, innermost first.
    std::unordered_map<Node*, std::vector<Variable*>> dyn;
    std::vector<JSString*> evalDynVars;  // direct eval in a function: the new `var`s it declares there
    Variable* evalDynTarget = nullptr;   // and the caller's variable that holds them
    FunctionInfo* evalFn = nullptr;      // direct eval: the function the eval code is compiled as
    std::vector<Scope*> evalScopes;      // and the caller's scopes it runs inside, outermost first
    std::vector<Variable*> evalGlobals;  // global variables the eval code declares
    FunctionInfo* moduleFn = nullptr;
    bool hasTLA = false;                 // the module body awaits at its top level
    std::vector<JSString*> requests;     // module specifiers in source order, without repeats
    std::vector<JSString*> requestTypes; // the `type` import attribute that goes with each (null: none)
    std::vector<Variable*> requestVars;  // the variable that holds each requested module's namespace
    std::vector<Export> exports;
    std::vector<Import> imports;  // named imports, checked when the module is linked
    std::vector<int> starRequests;
};

struct SyntaxErr {
    std::string msg;
    uint32_t line;
    uint32_t pos = UINT32_MAX;  // the place in the text (none: not known)
};

// Parses a whole script, or with `asModule` an ES module.
void parseScript(Vm& vm, Ast& ast, bool asModule, const std::u16string* params);
void parseEval(Vm& vm, Ast& ast, const EvalSite& site);
void parseDynamicFunction(Vm& vm, Ast& ast, int kind);  // the whole text is one function (CreateDynamicFunction)
void parseParamsOnly(Vm& vm, Ast& ast, int kind);       // the text is a parameter list followed by `)`

}  // namespace tb::js
