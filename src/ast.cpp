#include "haze.h"

#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace haze {

namespace {

#if defined(_WIN32)
#define HAZE_ISATTY _isatty
#define HAZE_FILENO _fileno
#else
#define HAZE_ISATTY isatty
#define HAZE_FILENO fileno
#endif

const char* kReset = "\x1b[0m";
const char* kDim = "\x1b[2m";
const char* kRed = "\x1b[31m";
const char* kGreen = "\x1b[32m";
const char* kYellow = "\x1b[33m";
const char* kBlue = "\x1b[34m";
const char* kMagenta = "\x1b[35m";
const char* kCyan = "\x1b[36m";
const char* kBold = "\x1b[1m";

std::string trim_float(double v) {
    std::string s = std::to_string(v);
    while (s.size() > 1 && s.back() == '0')
        s.pop_back();
    if (!s.empty() && s.back() == '.')
        s.pop_back();
    return s;
}

std::string escape_string(const std::string& value) {
    std::string out;
    for (char c : value) {
        switch (c) {
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

std::string pattern_text(const Pattern& pat) {
    if (pat.wildcard)
        return "_";
    std::string out = pat.ctor;
    if (!pat.binders.empty()) {
        out += "(";
        for (size_t i = 0; i < pat.binders.size(); i++) {
            if (i)
                out += ", ";
            out += pat.binders[i];
        }
        out += ")";
    }
    return out;
}

std::string type_kind_name(Type::Kind kind) {
    switch (kind) {
    case Type::Kind::Void:
        return "void";
    case Type::Kind::I8:
        return "i8";
    case Type::Kind::I16:
        return "i16";
    case Type::Kind::I32:
        return "i32";
    case Type::Kind::I64:
        return "i64";
    case Type::Kind::U8:
        return "u8";
    case Type::Kind::U16:
        return "u16";
    case Type::Kind::U32:
        return "u32";
    case Type::Kind::U64:
        return "u64";
    case Type::Kind::F64:
        return "f64";
    case Type::Kind::Bool:
        return "bool";
    case Type::Kind::Str:
        return "str";
    case Type::Kind::Rune:
        return "rune";
    case Type::Kind::CStr:
        return "cstr";
    case Type::Kind::Ptr:
        return "ptr";
    case Type::Kind::Bytes:
        return "bytes";
    case Type::Kind::List:
        return "List";
    case Type::Kind::Map:
        return "Map";
    case Type::Kind::Record:
        return "record";
    case Type::Kind::ExternRecord:
        return "extern record";
    case Type::Kind::Sum:
        return "sum";
    case Type::Kind::Enum:
        return "enum";
    case Type::Kind::Option:
        return "Option";
    case Type::Kind::Result:
        return "Result";
    case Type::Kind::GenericRef:
        return "generic";
    case Type::Kind::Function:
        return "function";
    case Type::Kind::Param:
        return "parameter";
    case Type::Kind::Unknown:
        return "unknown";
    }
    return "type";
}

std::string expr_kind_name(Expr::Kind kind) {
    switch (kind) {
    case Expr::Kind::Int:
        return "Int";
    case Expr::Kind::Float:
        return "Float";
    case Expr::Kind::Bool:
        return "Bool";
    case Expr::Kind::String:
        return "String";
    case Expr::Kind::Var:
        return "Var";
    case Expr::Kind::Unary:
        return "Unary";
    case Expr::Kind::Binary:
        return "Binary";
    case Expr::Kind::Call:
        return "Call";
    case Expr::Kind::If:
        return "If";
    case Expr::Kind::Match:
        return "Match";
    case Expr::Kind::Block:
        return "Block";
    case Expr::Kind::List:
        return "List";
    case Expr::Kind::RecordLit:
        return "RecordLit";
    case Expr::Kind::Field:
        return "Field";
    case Expr::Kind::Index:
        return "Index";
    case Expr::Kind::Assign:
        return "Assign";
    case Expr::Kind::Lambda:
        return "Lambda";
    case Expr::Kind::Cast:
        return "Cast";
    case Expr::Kind::Embed:
        return "Embed";
    case Expr::Kind::Is:
        return "Is";
    case Expr::Kind::Try:
        return "Try";
    case Expr::Kind::Interp:
        return "Interp";
    }
    return "Expr";
}

std::string stmt_kind_name(Stmt::Kind kind) {
    switch (kind) {
    case Stmt::Kind::Let:
        return "Let";
    case Stmt::Kind::Var:
        return "Var";
    case Stmt::Kind::Assign:
        return "Assign";
    case Stmt::Kind::Return:
        return "Return";
    case Stmt::Kind::Assert:
        return "Assert";
    case Stmt::Kind::ForRange:
        return "ForRange";
    case Stmt::Kind::ForIn:
        return "ForIn";
    case Stmt::Kind::ForCond:
        return "ForCond";
    case Stmt::Kind::Break:
        return "Break";
    case Stmt::Kind::Continue:
        return "Continue";
    case Stmt::Kind::Expr:
        return "Expr";
    case Stmt::Kind::Block:
        return "Block";
    case Stmt::Kind::Defer:
        return "Defer";
    }
    return "Stmt";
}

std::string contract_kind_name(Contract::Kind kind) {
    return kind == Contract::Kind::Pre ? "pre" : "post";
}

struct Node {
    std::string label;
    std::string detail;
    const char* color = nullptr;
    std::vector<Node> children;
};

Node expr_node(const Expr& e);
Node stmt_node(const Stmt& s);

Node block_node(const Block& b) {
    Node node{"Block", b.stmts.empty() ? "empty" : "", kBlue};
    for (auto& stmt : b.stmts)
        node.children.push_back(stmt_node(*stmt));
    return node;
}

Node expr_node(const Expr& e) {
    Node node{expr_kind_name(e.kind), "", kYellow};
    switch (e.kind) {
    case Expr::Kind::Int:
        node.detail = e.unsigned_literal ? std::to_string(e.uval) : std::to_string(e.ival);
        break;
    case Expr::Kind::Float:
        node.detail = trim_float(e.fval);
        break;
    case Expr::Kind::Bool:
        node.detail = e.bval ? "true" : "false";
        break;
    case Expr::Kind::String:
        node.detail = "\"" + escape_string(e.text) + "\"";
        break;
    case Expr::Kind::Var:
        node.detail = e.variant_literal ? "." + e.text : e.text;
        break;
    case Expr::Kind::Field:
    case Expr::Kind::RecordLit:
        node.detail = e.text;
        break;
    case Expr::Kind::Unary:
    case Expr::Kind::Binary:
    case Expr::Kind::Assign:
        node.detail = e.op;
        break;
    case Expr::Kind::Cast:
        node.detail = e.op + (e.ty ? " to " + type_name(e.ty) : "");
        break;
    case Expr::Kind::Embed:
        node.detail = e.text;
        break;
    case Expr::Kind::Is:
        node.detail = pattern_text(e.pattern);
        break;
    default:
        break;
    }

    if (e.kind == Expr::Kind::Interp) {
        int index = 0;
        for (auto& part : e.interp) {
            if (!part.text.empty())
                node.children.push_back(
                    Node{"Text", "\"" + escape_string(part.text) + "\"", kGreen, {}});
            if (part.expr) {
                Node child = expr_node(*part.expr);
                child.label = "part[" + std::to_string(index) + "] " + child.label;
                if (!part.spec.empty())
                    child.detail += " :" + part.spec;
                node.children.push_back(std::move(child));
            }
            index++;
        }
        return node;
    }

    if (e.lhs) {
        Node child = expr_node(*e.lhs);
        child.label = (e.kind == Expr::Kind::Call ? "callee " : "lhs ") + child.label;
        node.children.push_back(std::move(child));
    }
    if (e.rhs) {
        Node child = expr_node(*e.rhs);
        child.label = "rhs " + child.label;
        node.children.push_back(std::move(child));
    }
    if (e.cond) {
        Node child = expr_node(*e.cond);
        child.label = "cond " + child.label;
        node.children.push_back(std::move(child));
    }
    if (e.then_e) {
        Node child = expr_node(*e.then_e);
        child.label = "then " + child.label;
        node.children.push_back(std::move(child));
    }
    if (e.else_e) {
        Node child = expr_node(*e.else_e);
        child.label = "else " + child.label;
        node.children.push_back(std::move(child));
    }
    if (e.arrow) {
        Node child = expr_node(*e.arrow);
        child.label = "arrow " + child.label;
        node.children.push_back(std::move(child));
    }
    for (auto& arg : e.args) {
        Node child = expr_node(*arg);
        child.label = "arg " + child.label;
        node.children.push_back(std::move(child));
    }
    for (auto& name : e.names)
        node.children.push_back(Node{"field", name, kGreen, {}});
    for (auto& arm : e.arms) {
        Node armNode{"Arm", pattern_text(arm.pat), kMagenta};
        if (arm.body) {
            Node body = expr_node(*arm.body);
            body.label = "body " + body.label;
            armNode.children.push_back(std::move(body));
        }
        node.children.push_back(std::move(armNode));
    }
    for (auto& param : e.params)
        node.children.push_back(Node{
            "param", param.name + (param.type ? ": " + type_name(param.type) : ""), kCyan, {}});
    if (e.block) {
        Node child = block_node(*e.block);
        child.label = "body " + child.label;
        node.children.push_back(std::move(child));
    }
    return node;
}

Node stmt_node(const Stmt& s) {
    Node node{"Stmt " + stmt_kind_name(s.kind), "", kBlue};
    if (!s.name.empty())
        node.detail = s.name;
    if (!s.op.empty())
        node.detail = s.op;
    if (s.decl_type)
        node.children.push_back(Node{"type", type_name(s.decl_type), kGreen, {}});
    if (s.expr) {
        Node child = expr_node(*s.expr);
        child.label = "expr " + child.label;
        node.children.push_back(std::move(child));
    }
    if (s.rhs) {
        Node child = expr_node(*s.rhs);
        child.label = "rhs " + child.label;
        node.children.push_back(std::move(child));
    }
    if (s.cond) {
        Node child = expr_node(*s.cond);
        child.label = "cond " + child.label;
        node.children.push_back(std::move(child));
    }
    if (s.lo) {
        Node child = expr_node(*s.lo);
        child.label = "lo " + child.label;
        node.children.push_back(std::move(child));
    }
    if (s.hi) {
        Node child = expr_node(*s.hi);
        child.label = "hi " + child.label;
        node.children.push_back(std::move(child));
    }
    for (size_t i = 0; i < s.invariants.size(); i++) {
        Node child = expr_node(*s.invariants[i]);
        bool runtime = i < s.invariants_runtime.size() && s.invariants_runtime[i];
        child.label = std::string(runtime ? "runtime invariant " : "invariant ") + child.label;
        node.children.push_back(std::move(child));
    }
    if (s.block) {
        Node child = block_node(*s.block);
        child.label = "body " + child.label;
        node.children.push_back(std::move(child));
    }
    return node;
}

Node type_node(const Type& t) {
    Node node{"Type " + (t.name.empty() ? std::string("<anonymous>") : t.name), "", kCyan};
    node.children.push_back(Node{"kind", type_kind_name(t.kind), kGreen, {}});
    if (t.refinement)
        node.children.push_back(Node{"refinement", "true", kGreen, {}});
    if (t.base)
        node.children.push_back(Node{"base", type_name(t.base), kGreen, {}});
    if (!t.type_params.empty()) {
        Node params{"type parameters", "", kMagenta};
        for (auto& p : t.type_params)
            params.children.push_back(Node{"param", p, kCyan, {}});
        node.children.push_back(std::move(params));
    }
    if (!t.fields.empty()) {
        Node fields{"fields", "", kMagenta};
        for (auto& f : t.fields)
            fields.children.push_back(
                Node{"field " + f.name, f.type ? type_name(f.type) : "<missing>", kGreen, {}});
        node.children.push_back(std::move(fields));
    }
    if (!t.variants.empty()) {
        Node variants{"variants", "", kMagenta};
        for (auto& v : t.variants) {
            Node variant{"Variant " + v.name, "", kCyan};
            for (auto& f : v.fields)
                variant.children.push_back(
                    Node{"field " + f.name, f.type ? type_name(f.type) : "<missing>", kGreen, {}});
            variants.children.push_back(std::move(variant));
        }
        node.children.push_back(std::move(variants));
    }
    if (!t.invariants.empty()) {
        Node invariants{"invariants", "", kMagenta};
        for (auto& inv : t.invariants)
            invariants.children.push_back(expr_node(*inv));
        node.children.push_back(std::move(invariants));
    }
    return node;
}

Node contract_node(const Contract& c) {
    std::string label =
        std::string(c.runtime ? "runtime " : "") +
        (c.name.empty() ? contract_kind_name(c.kind) : c.name);
    Node node{"Contract " + label, "", kMagenta};
    for (auto& arg : c.args) {
        Node child = expr_node(*arg);
        child.label = "arg " + child.label;
        node.children.push_back(std::move(child));
    }
    if (c.expr) {
        Node child = expr_node(*c.expr);
        child.label = "expr " + child.label;
        node.children.push_back(std::move(child));
    }
    return node;
}

Node function_node(const Function& fn) {
    Node node{"Function " + fn.name, "", kCyan};
    std::vector<std::string> flags;
    if (fn.pure)
        flags.push_back("pure");
    if (fn.pub)
        flags.push_back("pub");
    if (fn.is_extern)
        flags.push_back("extern");
    if (fn.is_lambda)
        flags.push_back("lambda");
    if (fn.is_test)
        flags.push_back("test");
    if (!flags.empty()) {
        std::string detail;
        for (auto& f : flags) {
            if (!detail.empty())
                detail += " ";
            detail += f;
        }
        node.detail = detail;
    }
    if (!fn.type_params.empty()) {
        Node params{"type parameters", "", kMagenta};
        for (auto& p : fn.type_params)
            params.children.push_back(Node{"param", p, kCyan, {}});
        node.children.push_back(std::move(params));
    }
    if (!fn.params.empty()) {
        Node params{"parameters", "", kMagenta};
        for (auto& p : fn.params)
            params.children.push_back(
                Node{"param " + p.name, p.type ? type_name(p.type) : "<missing>", kGreen, {}});
        node.children.push_back(std::move(params));
    }
    if (fn.ret)
        node.children.push_back(Node{"return", type_name(fn.ret), kGreen, {}});
    if (!fn.contracts.empty()) {
        Node contracts{"contracts", "", kMagenta};
        for (auto& c : fn.contracts)
            contracts.children.push_back(contract_node(c));
        node.children.push_back(std::move(contracts));
    }
    if (!fn.captures.empty()) {
        Node captures{"captures", "", kMagenta};
        for (auto& p : fn.captures)
            captures.children.push_back(
                Node{"capture " + p.name, p.type ? type_name(p.type) : "<missing>", kGreen, {}});
        node.children.push_back(std::move(captures));
    }
    if (fn.arrow) {
        Node child = expr_node(*fn.arrow);
        child.label = "arrow " + child.label;
        node.children.push_back(std::move(child));
    }
    if (fn.body) {
        Node child = block_node(*fn.body);
        child.label = "body " + child.label;
        node.children.push_back(std::move(child));
    }
    return node;
}

Node use_node(const Use& use) {
    std::string detail = use.module;
    if (!use.names.empty()) {
        detail += "::{";
        for (size_t i = 0; i < use.names.size(); i++) {
            if (i)
                detail += ", ";
            detail += use.names[i];
        }
        detail += "}";
    }
    return Node{"Use", detail, kMagenta, {}};
}

class AstPrinter {
public:
    explicit AstPrinter(bool color) : color_(color) {}

    std::string print(const Program& program) {
        Node root{"Program", program.module.empty() ? "" : "module: " + program.module, kBold};
        if (!program.uses.empty()) {
            Node uses{"uses", "", kMagenta};
            for (auto& use : program.uses)
                uses.children.push_back(use_node(use));
            root.children.push_back(std::move(uses));
        }
        if (!program.types.empty()) {
            Node types{"types", "", kMagenta};
            for (auto& type : program.types)
                types.children.push_back(type_node(*type));
            root.children.push_back(std::move(types));
        }
        if (!program.contracts.empty()) {
            Node contracts{"contracts", "", kMagenta};
            for (auto& contract : program.contracts) {
                Node node{"ContractDecl " + contract->name, "", kCyan};
                if (!contract->params.empty()) {
                    Node params{"parameters", "", kMagenta};
                    for (auto& p : contract->params)
                        params.children.push_back(Node{"param " + p.name,
                                                       p.type ? type_name(p.type) : "<missing>",
                                                       kGreen,
                                                       {}});
                    node.children.push_back(std::move(params));
                }
                for (auto& base : contract->bases)
                    node.children.push_back(contract_node(base));
                for (auto& clause : contract->clauses)
                    node.children.push_back(contract_node(clause));
                contracts.children.push_back(std::move(node));
            }
            root.children.push_back(std::move(contracts));
        }
        if (!program.globals.empty()) {
            Node globals{"globals", "", kMagenta};
            for (auto& global : program.globals) {
                Node node{"Global " + global.name, "", kCyan};
                if (global.type)
                    node.children.push_back(Node{"type", type_name(global.type), kGreen, {}});
                if (global.expr) {
                    Node child = expr_node(*global.expr);
                    child.label = "value " + child.label;
                    node.children.push_back(std::move(child));
                }
                globals.children.push_back(std::move(node));
            }
            root.children.push_back(std::move(globals));
        }
        if (!program.tests.empty()) {
            Node tests{"tests", "", kMagenta};
            for (auto& test : program.tests) {
                Node node{"Test " + test->name, "", kCyan};
                if (test->body) {
                    Node child = block_node(*test->body);
                    child.label = "body " + child.label;
                    node.children.push_back(std::move(child));
                }
                tests.children.push_back(std::move(node));
            }
            root.children.push_back(std::move(tests));
        }
        if (!program.functions.empty()) {
            Node functions{"functions", "", kMagenta};
            for (auto& fn : program.functions)
                functions.children.push_back(function_node(*fn));
            root.children.push_back(std::move(functions));
        }
        render(root, "", true, true);
        return out_;
    }

private:
    bool color_;
    std::string out_;

    std::string paint(const std::string& text, const char* code) const {
        if (!color_ || !code)
            return text;
        return std::string(code) + text + kReset;
    }

    void render(const Node& node, const std::string& prefix, bool last, bool root) {
        std::string connector = root ? "" : (last ? "└─ " : "├─ ");
        out_ += prefix + connector + paint(node.label, node.color);
        if (!node.detail.empty())
            out_ += paint(" [" + node.detail + "]", kDim);
        out_ += '\n';
        std::string child_prefix = root ? prefix : prefix + (last ? "   " : "│  ");
        for (size_t i = 0; i < node.children.size(); i++)
            render(node.children[i], child_prefix, i + 1 == node.children.size(), false);
    }
};

} // namespace

bool color_enabled(FILE* stream) {
    if (const char* no = std::getenv("NO_COLOR")) {
        if (*no)
            return false;
    }
    if (const char* force = std::getenv("CLICOLOR_FORCE")) {
        if (*force && std::string(force) != "0")
            return true;
    }
    if (const char* cli = std::getenv("CLICOLOR")) {
        if (*cli && std::string(cli) == "0")
            return false;
    }
    if (!stream)
        return false;
    return HAZE_ISATTY(HAZE_FILENO(stream)) != 0;
}

std::string format_ast(const Program& program) {
    return AstPrinter(color_enabled(stdout)).print(program);
}

std::string expr_to_string(const Expr& e) {
    switch (e.kind) {
    case Expr::Kind::Int:
        return e.unsigned_literal ? std::to_string(e.uval) : std::to_string(e.ival);
    case Expr::Kind::Float:
        return trim_float(e.fval);
    case Expr::Kind::Bool:
        return e.bval ? "true" : "false";
    case Expr::Kind::String:
        return "\"" + escape_string(e.text) + "\"";
    case Expr::Kind::Var:
        return e.text;
    case Expr::Kind::Unary:
        return e.op + (e.lhs ? expr_to_string(*e.lhs) : "");
    case Expr::Kind::Binary:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + " " + e.op + " " +
               (e.rhs ? expr_to_string(*e.rhs) : "?");
    case Expr::Kind::Call: {
        std::string out = e.lhs ? expr_to_string(*e.lhs) : "?";
        out += "(";
        for (size_t i = 0; i < e.args.size(); i++) {
            if (i)
                out += ", ";
            out += expr_to_string(*e.args[i]);
        }
        out += ")";
        return out;
    }
    case Expr::Kind::If:
        return "if " + (e.cond ? expr_to_string(*e.cond) : "?") + " { ... }";
    case Expr::Kind::Match:
        return "match " + (e.lhs ? expr_to_string(*e.lhs) : "?") + " { ... }";
    case Expr::Kind::Block:
        return "{ ... }";
    case Expr::Kind::List: {
        std::string out = "[";
        if (e.map_literal && e.args.empty())
            out += ":";
        for (size_t i = 0; i < e.args.size(); i++) {
            if (i) {
                if (e.map_literal && i % 2 == 0)
                    out += ", ";
                else if (!e.map_literal)
                    out += ", ";
                else
                    out += ": ";
            }
            out += expr_to_string(*e.args[i]);
        }
        out += "]";
        return out;
    }
    case Expr::Kind::RecordLit: {
        std::string out = e.text;
        if (e.lit_type)
            out = type_name(e.lit_type);
        out += " {";
        for (size_t i = 0; i < e.args.size(); i++) {
            if (i)
                out += ",";
            out += " ";
            if (i < e.names.size())
                out += e.names[i] + " = ";
            out += expr_to_string(*e.args[i]);
        }
        if (!e.args.empty())
            out += " ";
        out += "}";
        return out;
    }
    case Expr::Kind::Field:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + "." + e.text;
    case Expr::Kind::Index:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + "[" +
               (e.rhs ? expr_to_string(*e.rhs) : "?") + "]";
    case Expr::Kind::Assign:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + " " + e.op + " " +
               (e.rhs ? expr_to_string(*e.rhs) : "?");
    case Expr::Kind::Lambda:
        return "fn(...)";
    case Expr::Kind::Cast:
        return e.op + (e.ty ? "[" + type_name(e.ty) + "]" : "") + "(" +
               (e.lhs ? expr_to_string(*e.lhs) : "?") + ")";
    case Expr::Kind::Embed:
        return "embed(" + escape_string(e.text) + ")";
    case Expr::Kind::Is:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + " is " + pattern_text(e.pattern);
    case Expr::Kind::Try:
        return (e.lhs ? expr_to_string(*e.lhs) : "?") + "?";
    case Expr::Kind::Interp: {
        std::string out = "$\"";
        for (auto& part : e.interp) {
            if (!part.text.empty())
                out += escape_string(part.text);
            else if (part.expr) {
                out += "{" + expr_to_string(*part.expr);
                if (!part.spec.empty())
                    out += ":" + part.spec;
                out += "}";
            }
        }
        out += "\"";
        return out;
    }
    }
    return "?";
}

} // namespace haze
