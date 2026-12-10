#include "haze.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace haze {

namespace {

using Subst = std::unordered_map<std::string, const Expr*>;

ExprPtr clone_expr(const Expr& src, const Subst& subst);

ExprPtr clone_var(const std::string& name, const Expr& src, const Subst& subst) {
    auto it = subst.find(name);
    if (it != subst.end()) {
        Subst none;
        return clone_expr(*it->second, none);
    }
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Var;
    e->pos = src.pos;
    e->end = src.end;
    e->ty = src.ty;
    e->text = name;
    e->variant_literal = src.variant_literal;
    e->ctor_type = src.ctor_type;
    e->ctor_variant = src.ctor_variant;
    e->ctor_index = src.ctor_index;
    return e;
}

BlockPtr clone_block(const Block& src, const Subst& subst);

StmtPtr clone_stmt(const Stmt& src, const Subst& subst) {
    auto s = std::make_unique<Stmt>();
    s->kind = src.kind;
    s->pos = src.pos;
    s->end = src.end;
    s->name = src.name;
    s->op = src.op;
    s->decl_type = src.decl_type;
    s->compile_time = src.compile_time;
    if (src.expr)
        s->expr = clone_expr(*src.expr, subst);
    if (src.rhs)
        s->rhs = clone_expr(*src.rhs, subst);
    if (src.cond)
        s->cond = clone_expr(*src.cond, subst);
    if (src.lo)
        s->lo = clone_expr(*src.lo, subst);
    if (src.hi)
        s->hi = clone_expr(*src.hi, subst);
    for (auto& inv : src.invariants)
        s->invariants.push_back(clone_expr(*inv, subst));
    s->invariants_runtime = src.invariants_runtime;
    if (src.block)
        s->block = clone_block(*src.block, subst);
    return s;
}

BlockPtr clone_block(const Block& src, const Subst& subst) {
    auto b = std::make_unique<Block>();
    b->pos = src.pos;
    b->end = src.end;
    for (auto& s : src.stmts)
        b->stmts.push_back(clone_stmt(*s, subst));
    return b;
}

ExprPtr clone_expr(const Expr& src, const Subst& subst) {
    if (src.kind == Expr::Kind::Var)
        return clone_var(src.text, src, subst);

    auto e = std::make_unique<Expr>();
    e->kind = src.kind;
    e->pos = src.pos;
    e->end = src.end;
    e->ty = src.ty;
    e->ival = src.ival;
    e->uval = src.uval;
    e->fval = src.fval;
    e->unsigned_literal = src.unsigned_literal;
    e->bval = src.bval;
    e->verified_branch = src.verified_branch;
    e->static_if = src.static_if;
    e->text = src.text;
    e->embedded = src.embedded;
    e->embed_loaded = src.embed_loaded;
    e->op = src.op;
    e->names = src.names;
    if (src.lhs)
        e->lhs = clone_expr(*src.lhs, subst);
    if (src.rhs)
        e->rhs = clone_expr(*src.rhs, subst);
    if (src.cond)
        e->cond = clone_expr(*src.cond, subst);
    if (src.then_e)
        e->then_e = clone_expr(*src.then_e, subst);
    if (src.else_e)
        e->else_e = clone_expr(*src.else_e, subst);
    if (src.arrow)
        e->arrow = clone_expr(*src.arrow, subst);
    e->lambda_ret = src.lambda_ret;
    for (auto& p : src.params)
        e->params.push_back(p);
    for (auto& a : src.args)
        e->args.push_back(clone_expr(*a, subst));
    for (auto& arm : src.arms) {
        MatchArm copy;
        copy.pat = arm.pat;
        if (arm.body)
            copy.body = clone_expr(*arm.body, subst);
        e->arms.push_back(std::move(copy));
    }
    e->pattern = src.pattern;
    e->lit_type = src.lit_type;
    e->ctor_type = src.ctor_type;
    e->operand_type = src.operand_type;
    e->ctor_variant = src.ctor_variant;
    e->ctor_index = src.ctor_index;
    e->method_call = src.method_call;
    e->method_import = src.method_import;
    e->variant_literal = src.variant_literal;
    for (auto& part : src.interp) {
        InterpPart copy;
        copy.text = part.text;
        copy.spec = part.spec;
        copy.type = part.type;
        if (part.expr)
            copy.expr = clone_expr(*part.expr, subst);
        e->interp.push_back(std::move(copy));
    }
    if (src.block)
        e->block = clone_block(*src.block, subst);
    return e;
}

using TypeSubst = std::unordered_map<std::string, TypePtr>;

TypePtr substitute_type(const TypePtr& t, const TypeSubst& subst) {
    if (!t)
        return t;
    switch (t->kind) {
    case Type::Kind::Param: {
        auto it = subst.find(t->name);
        return it == subst.end() ? t : it->second;
    }
    case Type::Kind::List:
        return t_list(substitute_type(t->elem, subst));
    case Type::Kind::Map:
        return t_map(substitute_type(t->key, subst), substitute_type(t->value, subst));
    case Type::Kind::Option:
        return t_option(substitute_type(t->elem, subst));
    case Type::Kind::Result:
        return t_result(substitute_type(t->elem, subst), substitute_type(t->err, subst));
    case Type::Kind::GenericRef: {
        std::vector<TypePtr> args;
        for (auto& arg : t->params)
            args.push_back(substitute_type(arg, subst));
        if (t->base && !contains_type_param(t_generic_ref(t->name, args)))
            return instantiate_generic_type(t->base, args);
        auto ref = t_generic_ref(t->name, std::move(args));
        ref->base = t->base;
        return ref;
    }
    case Type::Kind::Record:
    case Type::Kind::Sum:
    case Type::Kind::Enum: {
        if (t->base && !t->params.empty()) {
            std::vector<TypePtr> args;
            for (auto& arg : t->params)
                args.push_back(substitute_type(arg, subst));
            return instantiate_generic_type(t->base, args);
        }
        return t;
    }
    case Type::Kind::Function: {
        std::vector<TypePtr> params;
        for (auto& p : t->params)
            params.push_back(substitute_type(p, subst));
        return t_function(std::move(params), substitute_type(t->ret, subst));
    }
    default:
        return t;
    }
}

void substitute_expr_types(Expr& e, const TypeSubst& subst);

void substitute_block_types(Block& b, const TypeSubst& subst) {
    for (auto& s : b.stmts) {
        s->decl_type = substitute_type(s->decl_type, subst);
        if (s->expr)
            substitute_expr_types(*s->expr, subst);
        if (s->rhs)
            substitute_expr_types(*s->rhs, subst);
        if (s->cond)
            substitute_expr_types(*s->cond, subst);
        if (s->lo)
            substitute_expr_types(*s->lo, subst);
        if (s->hi)
            substitute_expr_types(*s->hi, subst);
        for (auto& inv : s->invariants)
            substitute_expr_types(*inv, subst);
        if (s->block)
            substitute_block_types(*s->block, subst);
    }
}

void substitute_expr_types(Expr& e, const TypeSubst& subst) {
    e.ty = substitute_type(e.ty, subst);
    e.lambda_ret = substitute_type(e.lambda_ret, subst);
    for (auto& p : e.params)
        p.type = substitute_type(p.type, subst);
    if (e.lhs)
        substitute_expr_types(*e.lhs, subst);
    if (e.rhs)
        substitute_expr_types(*e.rhs, subst);
    if (e.cond)
        substitute_expr_types(*e.cond, subst);
    if (e.then_e)
        substitute_expr_types(*e.then_e, subst);
    if (e.else_e)
        substitute_expr_types(*e.else_e, subst);
    if (e.arrow)
        substitute_expr_types(*e.arrow, subst);
    for (auto& a : e.args)
        substitute_expr_types(*a, subst);
    for (auto& arm : e.arms) {
        for (auto& bt : arm.pat.binder_types)
            bt = substitute_type(bt, subst);
        if (arm.body)
            substitute_expr_types(*arm.body, subst);
    }
    for (auto& bt : e.pattern.binder_types)
        bt = substitute_type(bt, subst);
    if (e.kind == Expr::Kind::RecordLit && e.text == "Self") {
        auto it = subst.find("Self");
        if (it != subst.end() && it->second) {
            e.text = it->second->name.empty() ? type_name(it->second) : it->second->name;
            e.lit_type = it->second;
        }
    }
    e.lit_type = substitute_type(e.lit_type, subst);
    e.ctor_type = substitute_type(e.ctor_type, subst);
    e.operand_type = substitute_type(e.operand_type, subst);
    for (auto& part : e.interp) {
        part.type = substitute_type(part.type, subst);
        if (part.expr)
            substitute_expr_types(*part.expr, subst);
    }
    if (e.ctor_type && e.ctor_variant) {
        std::string ctor_name = e.ctor_variant->name;
        for (size_t i = 0; i < e.ctor_type->variants.size(); i++)
            if (e.ctor_type->variants[i].name == ctor_name) {
                e.ctor_variant = &e.ctor_type->variants[i];
                e.ctor_index = static_cast<int>(i);
                break;
            }
    }
    if (e.block)
        substitute_block_types(*e.block, subst);
}

std::unique_ptr<Function> instantiate_function_ast(const Function& src, const TypeSubst& subst,
                                                   const std::string& name) {
    auto fn = std::make_unique<Function>();
    fn->name = name;
    fn->module = src.module;
    fn->pure = src.pure;
    fn->pub = src.pub;
    fn->is_lambda = src.is_lambda;
    fn->pos = src.pos;
    fn->ret = substitute_type(src.ret, subst);
    for (auto& c : src.captures) {
        Param copy;
        copy.name = c.name;
        copy.pos = c.pos;
        copy.type = substitute_type(c.type, subst);
        fn->captures.push_back(std::move(copy));
    }
    for (auto& p : src.params) {
        Param copy;
        copy.name = p.name;
        copy.pos = p.pos;
        copy.type = substitute_type(p.type, subst);
        fn->params.push_back(std::move(copy));
    }
    for (auto& c : src.contracts) {
        Contract copy;
        copy.kind = c.kind;
        copy.runtime = c.runtime;
        copy.result_name = c.result_name;
        copy.name = c.name;
        copy.pos = c.pos;
        if (c.expr) {
            copy.expr = clone_expr(*c.expr, {});
            substitute_expr_types(*copy.expr, subst);
        }
        for (auto& a : c.args) {
            ExprPtr arg = clone_expr(*a, {});
            substitute_expr_types(*arg, subst);
            copy.args.push_back(std::move(arg));
        }
        fn->contracts.push_back(std::move(copy));
    }
    if (src.arrow) {
        fn->arrow = clone_expr(*src.arrow, {});
        substitute_expr_types(*fn->arrow, subst);
    }
    if (src.body) {
        fn->body = clone_block(*src.body, {});
        substitute_block_types(*fn->body, subst);
    }
    return fn;
}

struct VarInfo {
    TypePtr type;
    bool is_const = false;
    bool constant_init = false;
};

class Scope {
public:
    Scope() {
        push();
    }

    void push() {
        scopes_.emplace_back();
    }
    void pop() {
        scopes_.pop_back();
    }

    bool declare(const std::string& name, TypePtr type, bool is_const, Pos p,
                 bool constant_init = false) {
        auto& m = scopes_.back();
        if (m.count(name))
            throw Error(p, "duplicate declaration of '" + name + "'");
        m.emplace(name, VarInfo{std::move(type), is_const, constant_init});
        return true;
    }

    const VarInfo* lookup(const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto f = it->find(name);
            if (f != it->end())
                return &f->second;
        }
        return nullptr;
    }

private:
    std::vector<std::unordered_map<std::string, VarInfo>> scopes_;
};

bool hashable_key(const TypePtr& t) {
    return t && (is_int(t) || is_float(t) || is_rune(t) || t->kind == Type::Kind::Bool ||
                 t->kind == Type::Kind::Str || t->kind == Type::Kind::Enum);
}

bool text_embed_path(const std::string& path) {
    std::string ext;
    size_t dot = path.find_last_of('.');
    size_t slash = path.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        ext = path.substr(dot + 1);
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const std::unordered_set<std::string> text_exts = {
        "adoc", "asciidoc", "c",    "cc",  "cfg",  "cmake", "conf", "cpp", "css", "csv",  "h",
        "hpp",  "htm",      "html", "hz",  "ini",  "js",    "json", "log", "lua", "md",   "mk",
        "py",   "rs",       "sh",   "sql", "toml", "ts",    "tsv",  "txt", "xml", "yaml", "yml"};
    return ext.empty() || text_exts.count(ext);
}

bool valid_utf8(const std::string& text) {
    size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            i++;
            continue;
        }
        int extra = 0;
        unsigned int cp = 0;
        if ((c & 0xe0) == 0xc0) {
            extra = 1;
            cp = c & 0x1f;
        } else if ((c & 0xf0) == 0xe0) {
            extra = 2;
            cp = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + static_cast<size_t>(extra) >= text.size())
            return false;
        for (int k = 1; k <= extra; k++) {
            unsigned char next = static_cast<unsigned char>(text[i + static_cast<size_t>(k)]);
            if ((next & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (next & 0x3f);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
            (extra == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        i += static_cast<size_t>(extra) + 1;
    }
    return true;
}

class Checker {
public:
    explicit Checker(Program& p) : program_(p) {}

    void run() {
        if (program_.functions.empty())
            throw Error(Pos{}, "program contains no functions");

        types_["Utf8Error"] = t_utf8_error();
        types_["CStrError"] = t_cstr_error();

        for (auto& t : program_.types) {
            if (types_.count(t->name))
                throw Error(Pos{}, "duplicate type '" + t->name + "'");
            types_[t->name] = t;
            if (t->refinement) {
                if (!t->base)
                    throw Error(t->pos, "refinement type '" + t->name + "' has no base type");
                validate_type(t->base, t->pos);
                if (t->base->kind == Type::Kind::Void)
                    throw Error(t->pos, "refinement base type cannot be void");
                if (t->base->kind == Type::Kind::Record ||
                    t->base->kind == Type::Kind::ExternRecord || t->base->kind == Type::Kind::Sum ||
                    t->base->kind == Type::Kind::Enum || t->base->kind == Type::Kind::Option ||
                    t->base->kind == Type::Kind::Result || t->base->kind == Type::Kind::Function ||
                    t->base->kind == Type::Kind::GenericRef || t->base->kind == Type::Kind::Param)
                    throw Error(t->pos, "refinement base type must be a scalar or pointer type");
            }
            if (t->kind == Type::Kind::Record || t->kind == Type::Kind::ExternRecord) {
                for (auto& f : t->fields) {
                    validate_type(f.type, f.pos);
                    if (f.type->kind == Type::Kind::Void)
                        throw Error(f.pos, "field cannot have type void");
                    if (t->kind == Type::Kind::ExternRecord) {
                        bool scalar = is_int(f.type) || is_float(f.type) ||
                                      f.type->kind == Type::Kind::Bool ||
                                      f.type->kind == Type::Kind::Ptr ||
                                      f.type->kind == Type::Kind::CStr;
                        if (!scalar)
                            throw Error(f.pos, "extern field '" + f.name +
                                                   "' must have a scalar, ptr, or cstr type");
                    } else if (f.type->kind == Type::Kind::ExternRecord) {
                        throw Error(f.pos, "extern values are not allowed inside records");
                    }
                }
            } else if (t->kind == Type::Kind::Sum) {
                std::unordered_set<std::string> variant_names;
                for (auto& v : t->variants) {
                    if (!variant_names.insert(v.name).second)
                        throw Error(v.pos, "duplicate variant '" + v.name + "' in type '" +
                                               type_name(t) + "'");
                    for (auto& f : v.fields) {
                        validate_type(f.type, f.pos);
                        if (f.type->kind == Type::Kind::Void)
                            throw Error(f.pos, "field cannot have type void");
                        if (f.type->kind == Type::Kind::ExternRecord)
                            throw Error(f.pos, "extern values are not allowed inside sum types");
                    }
                    if (!t->type_params.empty()) {
                        generic_ctors_[v.name].push_back(GenericCtorInfo{t, &v});
                    } else {
                        ctors_[v.name].push_back(CtorInfo{t, &v});
                    }
                }
            }
        }

        for (auto& tr : program_.traits) {
            if (traits_.count(tr->name))
                throw Error(tr->pos, "duplicate trait '" + tr->name + "'");
            traits_[tr->name] = tr.get();
            std::unordered_set<std::string> names;
            for (auto& method : tr->methods) {
                if (!names.insert(method.name).second)
                    throw Error(method.pos, "duplicate trait method '" + method.name + "'");
                for (auto& p : method.params)
                    validate_type(p.type, p.pos);
                validate_type(method.ret, method.pos);
            }
        }
        validate_trait_bases();

        register_impls();

        for (auto& c : program_.contracts) {
            if (contracts_.count(c->name))
                throw Error(c->pos, "duplicate contract '" + c->name + "'");
            contracts_[c->name] = c.get();
            for (auto& p : c->params) {
                validate_type(p.type, p.pos);
                if (p.type->kind == Type::Kind::Void)
                    throw Error(p.pos, "contract parameter cannot have type void");
            }
        }

        for (auto& fn : program_.functions) {
            if (sigs_.count(fn->name))
                throw Error(fn->pos, "duplicate function '" + fn->name + "'");
            if (fn->is_extern) {
                if (fn->extern_symbol.empty())
                    throw Error(fn->pos, "extern function requires a symbol name");
                if (fn->body || fn->arrow)
                    throw Error(fn->pos, "extern function cannot have a body");
                if (!fn->contracts.empty())
                    throw Error(fn->pos, "extern function cannot have contracts");
                validate_type(fn->ret, fn->pos);
                for (auto& p : fn->params)
                    validate_type(p.type, p.pos);
            }
            FuncSig sig;
            sig.ret = fn->ret;
            sig.is_extern = fn->is_extern;
            sig.c_abi = fn->c_abi || fn->is_extern;
            sig.extern_symbol = fn->extern_symbol;
            for (auto& p : fn->params)
                sig.params.push_back(p.type);
            sigs_.emplace(fn->name, std::move(sig));
            functions_by_name_[fn->name] = fn.get();
        }

        for (auto& g : program_.globals) {
            if (g.type)
                validate_type(g.type, g.pos);
            globals_[g.name] = g.type ? g.type : t_unknown("");
        }

        if (!sigs_.count("main"))
            throw Error(Pos{}, "program does not define main");

        check_contract_declarations();

        scope_ = new Scope();
        current_fn_ = "<global>";
        current_ret_ = t_void();
        std::string saved_module = current_module_;
        for (auto& g : program_.globals) {
            current_module_ = g.module;
            TypePtr t;
            if (g.type && g.expr->kind == Expr::Kind::Embed && !g.expr->ty)
                g.expr->ty = g.type;
            if (g.type && g.expr->kind == Expr::Kind::List &&
                ((g.type->kind == Type::Kind::List && !g.expr->map_literal &&
                  g.expr->args.empty()) ||
                 (g.type->kind == Type::Kind::Map && g.expr->map_literal))) {
                g.expr->ty = g.type;
                t = g.type;
            } else {
                t = check_expr_with(*g.expr, g.type);
            }
            if (g.type) {
                if (!value_assignable(g.type, t, *g.expr))
                    throw Error(g.pos,
                                "cannot initialise " + type_name(g.type) + " with " + type_name(t));
            } else {
                g.type = t;
            }
            globals_[g.name] = g.type;
        }
        current_module_ = saved_module;
        delete scope_;
        scope_ = nullptr;

        check_type_invariants();

        for (size_t i = 0; i < program_.functions.size(); i++) {
            Function& fn = *program_.functions[i];
            if (fn.is_lambda || fn.is_extern)
                continue;
            if (!fn.type_params.empty() && fn.type_bounds.empty())
                continue;
            check_function(fn);
        }
    }

private:
    struct CtorInfo {
        TypePtr sum;
        const Variant* variant;
    };

    struct GenericCtorInfo {
        TypePtr tmpl;
        const Variant* variant;
    };

    struct ResolvedMethod {
        TraitMethod* method = nullptr;
        TraitDecl* owner = nullptr;
        TypeSubst subst;
    };

    struct ResolvedBound {
        TraitDecl* trait = nullptr;
        TypeSubst subst;
        Pos pos;
    };

    struct BoundSet {
        std::vector<ResolvedBound> traits;
        std::vector<ResolvedMethod> methods;
    };

    struct ImplTraitInfo {
        TraitDecl* trait = nullptr;
        std::vector<TypePtr> args;
    };

    Program& program_;
    SigMap sigs_;
    std::unordered_map<std::string, TypePtr> types_;
    std::unordered_map<std::string, std::vector<CtorInfo>> ctors_;
    std::unordered_map<std::string, std::vector<GenericCtorInfo>> generic_ctors_;
    std::unordered_map<std::string, ContractDecl*> contracts_;
    std::unordered_map<std::string, TraitDecl*> traits_;
    std::unordered_map<std::string, std::string> methods_;
    std::unordered_map<std::string, std::vector<ImplTraitInfo>> impl_traits_;
    std::unordered_map<std::string, BoundSet> current_bounds_;
    std::unordered_map<std::string, TypePtr> globals_;
    std::unordered_map<std::string, Function*> functions_by_name_;
    std::unordered_map<std::string, std::string> instances_;
    int instance_counter_ = 0;
    int lambda_counter_ = 0;
    Scope* scope_ = nullptr;
    TypePtr current_ret_;
    // Expected type supplied by the enclosing construct, used to infer the
    // sum type of a leading-dot variant expression such as `.JsonNull`.
    TypePtr expected_;
    int loop_depth_ = 0;
    int defer_depth_ = 0;
    std::string current_fn_;
    std::string current_module_;

    void warn(Pos p, const std::string& message) {
        for (auto& w : program_.warnings)
            if (w.pos.line == p.line && w.pos.col == p.col && w.message == message)
                return;
        program_.warnings.push_back(Warning{p, message});
    }

    void check_pure_invariant(const Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Call:
            if (e.builtin_list_reserve || e.builtin_list_resize)
                throw Error(e.pos, "invariant calls impure builtin '" + e.lhs->text + "'");
            if (e.lhs && e.lhs->kind == Expr::Kind::Var) {
                auto it = functions_by_name_.find(e.lhs->text);
                if (it != functions_by_name_.end() && !it->second->pure)
                    throw Error(e.pos, "invariant calls impure function '" + e.lhs->text + "'");
            }
            if (e.lhs)
                check_pure_invariant(*e.lhs);
            for (auto& a : e.args)
                check_pure_invariant(*a);
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Cast:
        case Expr::Kind::Field:
        case Expr::Kind::Try:
        case Expr::Kind::Is:
            if (e.lhs)
                check_pure_invariant(*e.lhs);
            break;
        case Expr::Kind::Binary:
        case Expr::Kind::Index:
            if (e.lhs)
                check_pure_invariant(*e.lhs);
            if (e.rhs)
                check_pure_invariant(*e.rhs);
            break;
        case Expr::Kind::If:
            if (e.cond)
                check_pure_invariant(*e.cond);
            if (e.then_e)
                check_pure_invariant(*e.then_e);
            if (e.else_e)
                check_pure_invariant(*e.else_e);
            break;
        case Expr::Kind::Match:
            if (e.lhs)
                check_pure_invariant(*e.lhs);
            for (auto& arm : e.arms)
                if (arm.body)
                    check_pure_invariant(*arm.body);
            break;
        case Expr::Kind::Block:
            if (e.block)
                for (auto& s : e.block->stmts) {
                    if (s->expr)
                        check_pure_invariant(*s->expr);
                    if (s->rhs)
                        check_pure_invariant(*s->rhs);
                }
            break;
        case Expr::Kind::List:
        case Expr::Kind::RecordLit:
            for (auto& a : e.args)
                check_pure_invariant(*a);
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    check_pure_invariant(*part.expr);
            break;
        default:
            break;
        }
    }

    void check_pure_expr(const Expr& e, const std::string& owner) {
        switch (e.kind) {
        case Expr::Kind::Call:
            if (e.lhs && e.lhs->kind == Expr::Kind::Var) {
                const std::string& name = e.lhs->text;
                if (name == "print" || name.rfind("immix::", 0) == 0)
                    throw Error(e.pos, "pure function '" + owner + "' calls impure builtin '" +
                                           name + "'");
                if (e.builtin_list_reserve || e.builtin_list_resize)
                    throw Error(e.pos, "pure function '" + owner + "' calls impure builtin '" +
                                           name + "'");
                auto it = functions_by_name_.find(name);
                if (it != functions_by_name_.end() && !it->second->pure)
                    throw Error(e.pos, "pure function '" + owner + "' calls impure function '" +
                                           name + "'");
            }
            if (e.lhs)
                check_pure_expr(*e.lhs, owner);
            for (auto& a : e.args)
                check_pure_expr(*a, owner);
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Cast:
        case Expr::Kind::Field:
        case Expr::Kind::Try:
        case Expr::Kind::Is:
            if (e.lhs)
                check_pure_expr(*e.lhs, owner);
            break;
        case Expr::Kind::Binary:
        case Expr::Kind::Index:
            if (e.lhs)
                check_pure_expr(*e.lhs, owner);
            if (e.rhs)
                check_pure_expr(*e.rhs, owner);
            break;
        case Expr::Kind::If:
            if (e.cond)
                check_pure_expr(*e.cond, owner);
            if (e.then_e)
                check_pure_expr(*e.then_e, owner);
            if (e.else_e)
                check_pure_expr(*e.else_e, owner);
            break;
        case Expr::Kind::Match:
            if (e.lhs)
                check_pure_expr(*e.lhs, owner);
            for (auto& arm : e.arms)
                if (arm.body)
                    check_pure_expr(*arm.body, owner);
            break;
        case Expr::Kind::Block:
            if (e.block)
                for (auto& s : e.block->stmts)
                    check_pure_stmt(*s, owner);
            break;
        case Expr::Kind::List:
        case Expr::Kind::RecordLit:
            for (auto& a : e.args)
                check_pure_expr(*a, owner);
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    check_pure_expr(*part.expr, owner);
            break;
        case Expr::Kind::Lambda:
            if (e.arrow)
                check_pure_expr(*e.arrow, owner);
            if (e.block)
                for (auto& s : e.block->stmts)
                    check_pure_stmt(*s, owner);
            break;
        default:
            break;
        }
    }

    void check_pure_stmt(const Stmt& s, const std::string& owner) {
        if (s.expr)
            check_pure_expr(*s.expr, owner);
        if (s.rhs)
            check_pure_expr(*s.rhs, owner);
        if (s.cond)
            check_pure_expr(*s.cond, owner);
        if (s.lo)
            check_pure_expr(*s.lo, owner);
        if (s.hi)
            check_pure_expr(*s.hi, owner);
        for (auto& inv : s.invariants)
            check_pure_expr(*inv, owner);
        if (s.block)
            for (auto& inner : s.block->stmts)
                check_pure_stmt(*inner, owner);
    }

    void inherit_trait_contracts(Function& actual, const TraitMethod& decl) {
        if (decl.contracts.empty())
            return;

        std::unordered_set<std::string> used;
        for (auto& p : actual.params)
            used.insert(p.name);
        for (auto& c : actual.contracts)
            if (!c.result_name.empty())
                used.insert(c.result_name);

        std::unordered_map<std::string, std::string> renamed_results;
        for (auto& c : decl.contracts) {
            if (c.result_name.empty() || renamed_results.count(c.result_name))
                continue;
            std::string name = c.result_name;
            if (used.count(name)) {
                name = "_trait_" + c.result_name;
                int suffix = 1;
                while (used.count(name))
                    name = "_trait_" + c.result_name + std::to_string(suffix++);
            }
            renamed_results[c.result_name] = name;
            used.insert(name);
        }

        std::vector<std::unique_ptr<Expr>> holders;
        auto variable = [&](const std::string& name) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Var;
            e->text = name;
            holders.push_back(std::move(e));
            return holders.back().get();
        };

        Subst subst;
        size_t count = std::min(decl.params.size(), actual.params.size());
        for (size_t i = 0; i < count; i++)
            subst[decl.params[i].name] = variable(actual.params[i].name);
        for (auto& entry : renamed_results)
            subst[entry.first] = variable(entry.second);

        for (auto& c : decl.contracts) {
            Contract copy;
            copy.kind = c.kind;
            copy.runtime = c.runtime;
            copy.pos = c.pos;
            copy.name = c.name;
            auto renamed = renamed_results.find(c.result_name);
            copy.result_name = renamed == renamed_results.end() ? c.result_name : renamed->second;
            for (auto& arg : c.args)
                copy.args.push_back(clone_expr(*arg, subst));
            if (c.expr)
                copy.expr = clone_expr(*c.expr, subst);
            actual.contracts.push_back(std::move(copy));
        }
    }

    TypePtr resolve_impl_target(const ImplDecl& impl) {
        TypePtr target = impl.target;
        if (!target)
            throw Error(impl.pos, "impl declaration has no target type");
        if (target->kind == Type::Kind::Unknown) {
            auto it = types_.find(target->name);
            if (it != types_.end())
                return it->second;
            return target;
        }
        return target;
    }

    void collect_trait_methods(TraitDecl& trait, const TypeSubst& subst,
                               std::vector<TraitDecl*>& stack, std::vector<ResolvedMethod>& out) {
        if (std::find(stack.begin(), stack.end(), &trait) != stack.end())
            throw Error(trait.pos, "recursive trait composition involving '" + trait.name + "'");
        stack.push_back(&trait);

        for (auto& base : trait.bases) {
            auto it = traits_.find(base.name);
            if (it == traits_.end())
                throw Error(base.pos, "unknown base trait '" + base.name + "'");
            TraitDecl& parent = *it->second;
            if (base.args.size() != parent.type_params.size())
                throw Error(base.pos, "trait '" + parent.name + "' expects " +
                                          std::to_string(parent.type_params.size()) +
                                          " type arguments");
            TypeSubst parent_subst;
            for (size_t i = 0; i < parent.type_params.size(); i++)
                parent_subst[parent.type_params[i]] = substitute_type(base.args[i], subst);
            collect_trait_methods(parent, parent_subst, stack, out);
        }

        for (auto& method : trait.methods) {
            bool skip = false;
            for (auto& existing : out) {
                if (existing.method->name != method.name)
                    continue;
                if (existing.method == &method) {
                    skip = true;
                    break;
                }
                throw Error(method.pos, "trait '" + trait.name + "' inherits conflicting method '" +
                                            method.name + "'");
            }
            if (!skip)
                out.push_back(ResolvedMethod{&method, &trait, subst});
        }

        stack.pop_back();
    }

    void validate_trait_bases() {
        for (auto& tr : program_.traits) {
            TypeSubst none;
            std::vector<TraitDecl*> stack;
            std::vector<ResolvedMethod> methods;
            collect_trait_methods(*tr, none, stack, methods);
        }
    }

    static bool trait_args_match(const std::vector<TypePtr>& actual,
                                 const std::vector<TypePtr>& expected) {
        if (actual.size() != expected.size())
            return false;
        for (size_t i = 0; i < actual.size(); i++)
            if (!same_type(actual[i], expected[i]))
                return false;
        return true;
    }

    std::vector<TypePtr> trait_args(const TraitDecl& trait, const TypeSubst& subst) {
        std::vector<TypePtr> args;
        for (auto& param : trait.type_params) {
            auto it = subst.find(param);
            args.push_back(it == subst.end() ? t_unknown("?") : it->second);
        }
        return args;
    }

    bool trait_lineage_contains(TraitDecl& source, const TypeSubst& subst, TraitDecl& target,
                                const std::vector<TypePtr>& target_args,
                                std::vector<TraitDecl*>& stack) {
        if (std::find(stack.begin(), stack.end(), &source) != stack.end())
            return false;
        stack.push_back(&source);
        bool found =
            source.name == target.name && trait_args_match(trait_args(source, subst), target_args);
        if (!found) {
            for (auto& base : source.bases) {
                auto it = traits_.find(base.name);
                if (it == traits_.end())
                    continue;
                TraitDecl& parent = *it->second;
                TypeSubst parent_subst;
                for (size_t i = 0; i < parent.type_params.size() && i < base.args.size(); i++)
                    parent_subst[parent.type_params[i]] = substitute_type(base.args[i], subst);
                if (trait_lineage_contains(parent, parent_subst, target, target_args, stack)) {
                    found = true;
                    break;
                }
            }
        }
        stack.pop_back();
        return found;
    }

    bool type_satisfies(const TypePtr& type, const ResolvedBound& bound) {
        std::vector<TypePtr> wanted = trait_args(*bound.trait, bound.subst);
        if (type && type->kind == Type::Kind::Param) {
            auto it = current_bounds_.find(type->name);
            if (it == current_bounds_.end())
                return false;
            for (auto& candidate : it->second.traits) {
                std::vector<TraitDecl*> stack;
                if (trait_lineage_contains(*candidate.trait, candidate.subst, *bound.trait, wanted,
                                           stack))
                    return true;
            }
            return false;
        }

        auto it = impl_traits_.find(type_name(type));
        if (it == impl_traits_.end())
            return false;
        for (auto& info : it->second) {
            if (info.trait->name == bound.trait->name && trait_args_match(info.args, wanted))
                return true;
        }
        return false;
    }

    std::unordered_map<std::string, BoundSet> resolve_function_bounds(Function& fn) {
        std::unordered_map<std::string, BoundSet> result;
        for (auto& param : fn.type_params) {
            auto bound_it = fn.type_bounds.find(param);
            if (bound_it == fn.type_bounds.end())
                continue;
            BoundSet& set = result[param];
            for (auto& raw : bound_it->second) {
                auto it = traits_.find(raw.name);
                if (it == traits_.end())
                    throw Error(raw.pos, "unknown trait '" + raw.name + "'");
                TraitDecl& trait = *it->second;
                TypeSubst subst;
                if (raw.args.size() != trait.type_params.size()) {
                    if (raw.args.empty() && trait.type_params.size() == 1) {
                        subst[trait.type_params[0]] = t_param(param);
                    } else {
                        throw Error(raw.pos, "trait '" + trait.name + "' expects " +
                                                 std::to_string(trait.type_params.size()) +
                                                 " type arguments");
                    }
                } else {
                    for (size_t i = 0; i < trait.type_params.size(); i++)
                        subst[trait.type_params[i]] = raw.args[i];
                }
                subst["Self"] = t_param(param);
                set.traits.push_back(ResolvedBound{&trait, subst, raw.pos});
                std::vector<TraitDecl*> stack;
                collect_trait_methods(trait, subst, stack, set.methods);
            }
        }
        return result;
    }

    void validate_generic_bounds(Function& fn, const TypeSubst& subst, Pos p) {
        auto bounds = resolve_function_bounds(fn);
        for (auto& param : fn.type_params) {
            auto bound_it = bounds.find(param);
            if (bound_it == bounds.end())
                continue;
            auto actual_it = subst.find(param);
            if (actual_it == subst.end())
                continue;
            for (auto& raw_bound : bound_it->second.traits) {
                ResolvedBound bound = raw_bound;
                TypeSubst self_actual;
                self_actual[param] = actual_it->second;
                for (auto& entry : bound.subst)
                    entry.second = substitute_type(entry.second, self_actual);
                if (!type_satisfies(actual_it->second, bound))
                    throw Error(p, "type '" + type_name(actual_it->second) +
                                       "' does not implement trait '" + bound.trait->name +
                                       "' required by type parameter '" + param + "'");
            }
        }
    }

    std::unique_ptr<Function> trait_method_function(const TraitMethod& method,
                                                    const std::string& module) {
        auto fn = std::make_unique<Function>();
        fn->name = method.name;
        fn->module = module;
        fn->pure = method.pure;
        fn->pub = method.pub;
        fn->pos = method.pos;
        fn->ret = method.ret;
        for (auto& p : method.params)
            fn->params.push_back(p);
        for (auto& c : method.contracts) {
            Contract copy;
            copy.kind = c.kind;
            copy.runtime = c.runtime;
            copy.result_name = c.result_name;
            copy.name = c.name;
            copy.pos = c.pos;
            for (auto& arg : c.args)
                copy.args.push_back(clone_expr(*arg, {}));
            if (c.expr)
                copy.expr = clone_expr(*c.expr, {});
            fn->contracts.push_back(std::move(copy));
        }
        if (method.arrow)
            fn->arrow = clone_expr(*method.arrow, {});
        if (method.body)
            fn->body = clone_block(*method.body, {});
        return fn;
    }

    void record_impl_trait(TraitDecl& trait, const TypeSubst& subst, const TypePtr& target) {
        std::vector<TypePtr> args = trait_args(trait, subst);
        auto& list = impl_traits_[type_name(target)];
        for (auto& existing : list) {
            if (existing.trait == &trait && trait_args_match(existing.args, args))
                return;
        }
        list.push_back(ImplTraitInfo{&trait, std::move(args)});
        for (auto& base : trait.bases) {
            auto it = traits_.find(base.name);
            if (it == traits_.end())
                continue;
            TraitDecl& parent = *it->second;
            TypeSubst parent_subst;
            for (size_t i = 0; i < parent.type_params.size() && i < base.args.size(); i++)
                parent_subst[parent.type_params[i]] = substitute_type(base.args[i], subst);
            record_impl_trait(parent, parent_subst, target);
        }
    }

    void register_impls() {
        for (auto& impl : program_.impls) {
            TypePtr target = resolve_impl_target(*impl);
            if (!target || target->kind == Type::Kind::Unknown)
                throw Error(impl->pos, "unknown type '" +
                                           (impl->target ? impl->target->name : std::string("?")) +
                                           "' in impl declaration");
            if (target->kind == Type::Kind::Void)
                throw Error(impl->pos, "cannot implement a trait for void");
            if (target->kind == Type::Kind::GenericRef) {
                if (!target->base)
                    throw Error(impl->pos, "unknown generic type '" + target->name + "'");
                if (contains_type_param(target))
                    throw Error(impl->pos, "impl target must be a concrete type, not '" +
                                               type_name(target) + "'");
                target = instantiate_generic_type(target->base, target->params);
            } else if (!target->type_params.empty()) {
                throw Error(impl->pos, "generic type '" + target->name +
                                           "' requires type arguments in impl declaration");
            }

            auto trait_it = traits_.find(impl->trait_name);
            if (trait_it == traits_.end())
                throw Error(impl->pos, "unknown trait '" + impl->trait_name + "'");
            TraitDecl& trait = *trait_it->second;

            TypeSubst trait_subst;
            if (!impl->trait_args.empty()) {
                if (impl->trait_args.size() != trait.type_params.size())
                    throw Error(impl->pos, "trait '" + trait.name + "' expects " +
                                               std::to_string(trait.type_params.size()) +
                                               " type arguments");
                for (size_t i = 0; i < trait.type_params.size(); i++)
                    trait_subst[trait.type_params[i]] = impl->trait_args[i];
            } else if (trait.type_params.size() == 1) {
                trait_subst[trait.type_params[0]] = target;
            } else if (!trait.type_params.empty()) {
                throw Error(impl->pos, "trait '" + trait.name + "' requires type arguments");
            }

            TypeSubst self_subst;
            self_subst["Self"] = target;

            std::unordered_map<std::string, Function*> implemented;
            for (auto& method : impl->methods) {
                std::string key = type_name(target) + "." + method->name;
                if (methods_.count(key))
                    throw Error(method->pos, "type '" + type_name(target) +
                                                 "' already implements method '" + method->name +
                                                 "'");
                if (!implemented.insert({method->name, nullptr}).second)
                    throw Error(method->pos,
                                "duplicate method '" + method->name + "' in impl declaration");
                auto fn = instantiate_function_ast(*method, self_subst, key);
                program_.functions.push_back(std::move(fn));
                Function* generated = program_.functions.back().get();
                implemented[method->name] = generated;
                methods_[key] = generated->name;
            }

            std::vector<ResolvedMethod> required;
            std::vector<TraitDecl*> stack;
            TypeSubst trait_method_subst = trait_subst;
            trait_method_subst["Self"] = target;
            collect_trait_methods(trait, trait_method_subst, stack, required);
            validate_impl(*impl, trait, target, required, implemented);
            record_impl_trait(trait, trait_method_subst, target);
        }
        program_.impls.clear();
    }

    void validate_impl(ImplDecl& impl, TraitDecl& trait, const TypePtr& target,
                       const std::vector<ResolvedMethod>& required,
                       std::unordered_map<std::string, Function*>& implemented) {
        for (auto& expected : required) {
            TypeSubst subst = expected.subst;
            subst["Self"] = target;
            auto it = implemented.find(expected.method->name);
            if (it != implemented.end()) {
                Function& actual = *it->second;
                if (actual.params.size() != expected.method->params.size())
                    throw Error(actual.pos, "method '" + expected.method->name + "' has " +
                                                std::to_string(actual.params.size()) +
                                                " parameters, but the trait declares " +
                                                std::to_string(expected.method->params.size()));
                for (size_t i = 0; i < expected.method->params.size(); i++) {
                    TypePtr want = substitute_type(expected.method->params[i].type, subst);
                    if (!same_type(want, actual.params[i].type))
                        throw Error(actual.params[i].pos,
                                    "method '" + expected.method->name + "' parameter " +
                                        std::to_string(i + 1) + " has type " +
                                        type_name(actual.params[i].type) + ", expected " +
                                        type_name(want) + " from trait '" + trait.name + "'");
                }
                TypePtr want = substitute_type(expected.method->ret, subst);
                if (!same_type(want, actual.ret))
                    throw Error(actual.pos, "method '" + expected.method->name + "' returns " +
                                                type_name(actual.ret) + ", expected " +
                                                type_name(want) + " from trait '" + trait.name +
                                                "'");
                inherit_trait_contracts(actual, *expected.method);
                continue;
            }

            if (!expected.method->body && !expected.method->arrow)
                throw Error(impl.pos, "type '" + type_name(target) +
                                          "' does not implement method '" + expected.method->name +
                                          "' required by trait '" + trait.name + "'");

            std::string key = type_name(target) + "." + expected.method->name;
            if (methods_.count(key))
                throw Error(expected.method->pos, "type '" + type_name(target) +
                                                      "' already implements method '" +
                                                      expected.method->name + "'");
            auto temp = trait_method_function(*expected.method, expected.owner->module);
            auto generated = instantiate_function_ast(*temp, subst, key);
            program_.functions.push_back(std::move(generated));
            implemented[expected.method->name] = program_.functions.back().get();
            methods_[key] = program_.functions.back()->name;
        }
    }

    void check_type_invariants() {
        Scope* saved = scope_;
        std::string saved_module = current_module_;
        for (auto& t : program_.types) {
            if (t->invariants.empty())
                continue;
            current_module_ = t->module;
            scope_ = new Scope();
            if (t->refinement) {
                TypePtr base = unrefined(t);
                scope_->declare("self", base, true, t->pos);
            } else {
                for (auto& f : t->fields)
                    scope_->declare(f.name, f.type, true, f.pos);
            }
            for (auto& inv : t->invariants) {
                TypePtr ty = check_expr(*inv);
                if (ty->kind != Type::Kind::Bool)
                    throw Error(inv->pos, "type invariant must be bool");
                check_pure_invariant(*inv);
            }
            delete scope_;
            scope_ = nullptr;
        }
        scope_ = saved;
        current_module_ = saved_module;
    }

    void validate_contract_expr(const Expr& e, const std::unordered_set<std::string>& allowed,
                                bool callee = false) {
        switch (e.kind) {
        case Expr::Kind::Var:
            if (!callee && !allowed.count(e.text) && !globals_.count(e.text) &&
                !sigs_.count(e.text) && !ctors_.count(e.text) && !generic_ctors_.count(e.text) &&
                !types_.count(e.text) && e.text.find("::") == std::string::npos &&
                e.text.find('.') == std::string::npos)
                throw Error(e.pos, "undefined name '" + e.text + "' in contract");
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Cast:
        case Expr::Kind::Try:
        case Expr::Kind::Is:
        case Expr::Kind::Field:
            if (e.lhs)
                validate_contract_expr(*e.lhs, allowed);
            break;
        case Expr::Kind::Binary:
        case Expr::Kind::Index:
        case Expr::Kind::Assign:
            if (e.lhs)
                validate_contract_expr(*e.lhs, allowed);
            if (e.rhs)
                validate_contract_expr(*e.rhs, allowed);
            break;
        case Expr::Kind::Call:
            if (e.lhs) {
                if (e.lhs->kind == Expr::Kind::Var)
                    validate_contract_expr(*e.lhs, allowed, true);
                else
                    validate_contract_expr(*e.lhs, allowed);
            }
            for (auto& arg : e.args)
                if (arg)
                    validate_contract_expr(*arg, allowed);
            break;
        case Expr::Kind::If:
            if (e.cond)
                validate_contract_expr(*e.cond, allowed);
            if (e.then_e)
                validate_contract_expr(*e.then_e, allowed);
            if (e.else_e)
                validate_contract_expr(*e.else_e, allowed);
            break;
        case Expr::Kind::Match: {
            if (e.lhs)
                validate_contract_expr(*e.lhs, allowed);
            for (auto& arm : e.arms) {
                std::unordered_set<std::string> arm_names = allowed;
                for (auto& binder : arm.pat.binders)
                    if (binder != "_")
                        arm_names.insert(binder);
                if (arm.body)
                    validate_contract_expr(*arm.body, arm_names);
            }
            break;
        }
        case Expr::Kind::Block: {
            std::unordered_set<std::string> block_names = allowed;
            validate_contract_block(*e.block, block_names);
            break;
        }
        case Expr::Kind::List:
        case Expr::Kind::RecordLit:
            for (auto& arg : e.args)
                if (arg)
                    validate_contract_expr(*arg, allowed);
            break;
        case Expr::Kind::Lambda: {
            std::unordered_set<std::string> lambda_names = allowed;
            for (auto& param : e.params)
                lambda_names.insert(param.name);
            if (e.arrow)
                validate_contract_expr(*e.arrow, lambda_names);
            break;
        }
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    validate_contract_expr(*part.expr, allowed);
            break;
        default:
            break;
        }
    }

    void validate_contract_block(const Block& b, std::unordered_set<std::string>& names) {
        for (auto& s : b.stmts) {
            switch (s->kind) {
            case Stmt::Kind::Let:
            case Stmt::Kind::Var:
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                names.insert(s->name);
                break;
            case Stmt::Kind::Assign:
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                if (s->rhs)
                    validate_contract_expr(*s->rhs, names);
                break;
            case Stmt::Kind::Return:
            case Stmt::Kind::Assert:
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                break;
            case Stmt::Kind::ForRange: {
                if (s->lo)
                    validate_contract_expr(*s->lo, names);
                if (s->hi)
                    validate_contract_expr(*s->hi, names);
                std::unordered_set<std::string> inner = names;
                inner.insert(s->name);
                for (auto& inv : s->invariants)
                    validate_contract_expr(*inv, inner);
                if (s->block)
                    validate_contract_block(*s->block, inner);
                break;
            }
            case Stmt::Kind::ForIn: {
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                std::unordered_set<std::string> inner = names;
                inner.insert(s->name);
                for (auto& inv : s->invariants)
                    validate_contract_expr(*inv, inner);
                if (s->block)
                    validate_contract_block(*s->block, inner);
                break;
            }
            case Stmt::Kind::ForCond: {
                if (s->cond)
                    validate_contract_expr(*s->cond, names);
                for (auto& inv : s->invariants)
                    validate_contract_expr(*inv, names);
                if (s->block)
                    validate_contract_block(*s->block, names);
                break;
            }
            case Stmt::Kind::Expr:
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                break;
            case Stmt::Kind::Block: {
                std::unordered_set<std::string> inner = names;
                if (s->block)
                    validate_contract_block(*s->block, inner);
                break;
            }
            case Stmt::Kind::Defer: {
                if (s->expr)
                    validate_contract_expr(*s->expr, names);
                std::unordered_set<std::string> inner = names;
                if (s->block)
                    validate_contract_block(*s->block, inner);
                break;
            }
            case Stmt::Kind::Break:
            case Stmt::Kind::Continue:
                break;
            }
        }
    }

    void check_contract_declarations() {
        for (auto& fn : program_.functions) {
            for (auto& c : fn->contracts) {
                if (c.name.empty())
                    continue;
                auto it = contracts_.find(c.name);
                if (it == contracts_.end())
                    throw Error(c.pos, "unknown contract '" + c.name + "'");
                if (c.args.size() != it->second->params.size())
                    throw Error(c.pos, "contract '" + c.name + "' expects " +
                                           std::to_string(it->second->params.size()) +
                                           " arguments");
            }
        }

        Scope* saved_scope = scope_;
        TypePtr saved_ret = current_ret_;
        std::string saved_fn = current_fn_;
        std::string saved_module = current_module_;
        for (auto& decl : program_.contracts) {
            current_module_ = decl->module;
            std::unordered_set<std::string> allowed;
            for (auto& p : decl->params)
                allowed.insert(p.name);
            std::unordered_set<std::string> result_names;
            for (auto& clause : decl->clauses)
                if (clause.kind == Contract::Kind::Post && !clause.result_name.empty())
                    result_names.insert(clause.result_name);
            for (auto& clause : decl->clauses) {
                std::unordered_set<std::string> clause_names = allowed;
                if (clause.kind == Contract::Kind::Post && !clause.result_name.empty())
                    clause_names.insert(result_names.begin(), result_names.end());
                validate_contract_expr(*clause.expr, clause_names);
            }

            scope_ = new Scope();
            current_ret_ = t_void();
            current_fn_ = "<contract " + decl->name + ">";
            for (auto& p : decl->params)
                scope_->declare(p.name, p.type, true, p.pos);

            for (auto& base : decl->bases) {
                auto it = contracts_.find(base.name);
                if (it == contracts_.end())
                    throw Error(base.pos, "unknown contract '" + base.name + "'");
                ContractDecl& base_decl = *it->second;
                if (base.args.size() != base_decl.params.size())
                    throw Error(base.pos, "contract '" + base.name + "' expects " +
                                              std::to_string(base_decl.params.size()) +
                                              " arguments");
                for (size_t i = 0; i < base.args.size(); i++) {
                    TypePtr at = check_expr(*base.args[i]);
                    if (!value_assignable(base_decl.params[i].type, at, *base.args[i]))
                        throw Error(base.args[i]->pos, "contract argument has type " +
                                                           type_name(at) + ", expected " +
                                                           type_name(base_decl.params[i].type));
                }
            }

            for (auto& clause : decl->clauses) {
                if (clause.kind == Contract::Kind::Post && !clause.result_name.empty())
                    continue;
                TypePtr t = check_expr(*clause.expr);
                if (t->kind != Type::Kind::Bool)
                    throw Error(clause.pos, "contract expression must be bool");
            }

            delete scope_;
            scope_ = nullptr;
        }
        scope_ = saved_scope;
        current_ret_ = saved_ret;
        current_fn_ = saved_fn;
        current_module_ = saved_module;
    }

    void check_field_write(const TypePtr& base, const Field& field, Pos pos) {
        if (base->kind != Type::Kind::Record)
            return;
        if (base->module.empty() || base->module == current_module_)
            return;
        if (field.pub)
            return;
        throw Error(pos, "cannot write field '" + field.name + "' of '" + type_name(base) +
                             "' from outside module '" + base->module +
                             "'; mark the field 'pub'");
    }

    void validate_type(const TypePtr& t, Pos p) {
        if (!t)
            throw Error(p, "missing type");
        if (t->kind == Type::Kind::Unknown)
            throw Error(p, "unknown type '" + t->name + "'");
        if (!t->type_params.empty())
            throw Error(p, "generic type '" + t->name + "' requires type arguments");
        if (t->kind == Type::Kind::GenericRef) {
            if (!t->base)
                throw Error(p, "unknown generic type '" + t->name + "'");
            for (auto& arg : t->params)
                validate_type(arg, p);
            if (t->base && t->base->type_params.size() != t->params.size())
                throw Error(p, "generic type '" + t->base->name + "' expects " +
                                   std::to_string(t->base->type_params.size()) + " type arguments");
        }
        if (t->kind == Type::Kind::List) {
            if (t->elem && t->elem->kind == Type::Kind::ExternRecord)
                throw Error(p, "extern values are not allowed inside lists");
            validate_type(t->elem, p);
        }
        if (t->kind == Type::Kind::Map) {
            validate_type(t->key, p);
            validate_type(t->value, p);
            if (!hashable_key(t->key) && t->key->kind != Type::Kind::Param &&
                !contains_type_param(t->key))
                throw Error(p, "map keys must be scalar, str, or enum, got " + type_name(t->key));
            if (t->value->kind == Type::Kind::Void)
                throw Error(p, "map values cannot have type void");
            if (t->value->kind == Type::Kind::ExternRecord)
                throw Error(p, "extern values are not allowed inside maps");
        }
        if (t->kind == Type::Kind::Option)
            validate_type(t->elem, p);
        if (t->kind == Type::Kind::Result) {
            validate_type(t->elem, p);
            validate_type(t->err, p);
        }
        if (t->kind == Type::Kind::Function) {
            for (auto& param : t->params)
                validate_type(param, p);
            validate_type(t->ret, p);
        }
    }

    static bool c_callback_value_type(const TypePtr& t) {
        if (!t)
            return false;
        switch (t->kind) {
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::I64:
        case Type::Kind::U64:
        case Type::Kind::F64:
        case Type::Kind::Bool:
        case Type::Kind::Ptr:
        case Type::Kind::CStr:
            return true;
        default:
            return false;
        }
    }

    void validate_c_callback(Function& fn) {
        if (fn.ret->kind != Type::Kind::Void && !c_callback_value_type(fn.ret))
            throw Error(fn.pos,
                        "C callback return type must be a C-compatible scalar, ptr, or cstr; got " +
                            type_name(fn.ret));
        for (auto& p : fn.params)
            if (!c_callback_value_type(p.type))
                throw Error(p.pos,
                            "C callback parameter must be a C-compatible scalar, ptr, or cstr; got " +
                                type_name(p.type));
    }

    std::vector<Contract> contract_clauses(ContractDecl& decl, std::vector<ContractDecl*>& stack) {
        if (std::find(stack.begin(), stack.end(), &decl) != stack.end())
            throw Error(decl.pos, "recursive contract composition involving '" + decl.name + "'");
        stack.push_back(&decl);

        std::vector<Contract> out;
        for (auto& base : decl.bases) {
            auto it = contracts_.find(base.name);
            if (it == contracts_.end())
                throw Error(base.pos, "unknown contract '" + base.name + "'");
            ContractDecl& base_decl = *it->second;
            if (base.args.size() != base_decl.params.size())
                throw Error(base.pos, "contract '" + base.name + "' expects " +
                                          std::to_string(base_decl.params.size()) + " arguments");

            Subst subst;
            for (size_t i = 0; i < base_decl.params.size(); i++)
                subst[base_decl.params[i].name] = base.args[i].get();

            for (auto& clause : contract_clauses(base_decl, stack)) {
                Contract nc;
                nc.kind = clause.kind;
                nc.runtime = clause.runtime;
                nc.pos = base.pos;
                nc.result_name = clause.result_name;
                nc.expr = clone_expr(*clause.expr, subst);
                out.push_back(std::move(nc));
            }
        }

        for (auto& clause : decl.clauses) {
            Contract nc;
            nc.kind = clause.kind;
            nc.runtime = clause.runtime;
            nc.pos = clause.pos;
            nc.result_name = clause.result_name;
            nc.expr = clone_expr(*clause.expr, {});
            out.push_back(std::move(nc));
        }

        stack.pop_back();
        return out;
    }

    void expand_contracts(Function& fn) {
        std::vector<Contract> out;
        for (auto& c : fn.contracts) {
            if (c.name.empty()) {
                out.push_back(std::move(c));
                continue;
            }
            auto it = contracts_.find(c.name);
            if (it == contracts_.end())
                throw Error(c.pos, "unknown contract '" + c.name + "'");
            ContractDecl& decl = *it->second;
            if (c.args.size() != decl.params.size())
                throw Error(c.pos, "contract '" + c.name + "' expects " +
                                       std::to_string(decl.params.size()) + " arguments");
            for (size_t i = 0; i < c.args.size(); i++) {
                TypePtr at = check_expr(*c.args[i]);
                if (!value_assignable(decl.params[i].type, at, *c.args[i]))
                    throw Error(c.args[i]->pos, "contract argument has type " + type_name(at) +
                                                    ", expected " + type_name(decl.params[i].type));
            }
            Subst subst;
            for (size_t i = 0; i < decl.params.size(); i++)
                subst[decl.params[i].name] = c.args[i].get();
            std::vector<ContractDecl*> stack;
            for (auto& clause : contract_clauses(decl, stack)) {
                Contract nc;
                nc.kind = clause.kind;
                nc.runtime = clause.runtime;
                nc.pos = c.pos;
                nc.result_name = clause.result_name;
                nc.expr = clone_expr(*clause.expr, subst);
                out.push_back(std::move(nc));
            }
        }
        fn.contracts = std::move(out);
    }

    static bool printable(const TypePtr& t) {
        return t && (is_int(t) || is_float(t) || is_rune(t) || t->kind == Type::Kind::Bool ||
                     t->kind == Type::Kind::Str);
    }

    TypePtr unify_int(const TypePtr& a, const TypePtr& b, Pos p) {
        if (!is_int(a) || !is_int(b))
            throw Error(p, "integer operands required");
        bool as = is_signed_int(a);
        bool bs = is_signed_int(b);
        int ar = int_rank(a);
        int br = int_rank(b);
        if (as == bs) {
            int rank = std::max(ar, br);
            if (rank < 3)
                rank = 3;
            if (as)
                return rank == 4 ? t_i64() : t_i32();
            return rank == 4 ? t_u64() : t_u32();
        }
        int srank = as ? ar : br;
        int urank = as ? br : ar;
        if (srank > urank) {
            if (srank < 3)
                srank = 3;
            return srank == 4 ? t_i64() : t_i32();
        }
        int needed = urank + 1;
        if (needed < 3)
            needed = 3;
        if (needed > 4)
            return t_u64();
        return needed == 4 ? t_i64() : t_i32();
    }

    // Combine two compatible types so that concrete information replaces
    // Unknown in each position.  Arm unification may otherwise keep a
    // partial Result/Option type such as Result[T, Unknown], which codegen
    // then treats as a word payload.
    TypePtr merge_unknown(const TypePtr& a, const TypePtr& b) {
        if (!a)
            return b;
        if (!b)
            return a;
        if (a->kind == Type::Kind::Unknown)
            return b;
        if (b->kind == Type::Kind::Unknown)
            return a;
        if (a->kind == Type::Kind::List && b->kind == Type::Kind::List)
            return t_list(merge_unknown(a->elem, b->elem));
        if (a->kind == Type::Kind::Map && b->kind == Type::Kind::Map)
            return t_map(merge_unknown(a->key, b->key), merge_unknown(a->value, b->value));
        if (a->kind == Type::Kind::Option && b->kind == Type::Kind::Option)
            return t_option(merge_unknown(a->elem, b->elem));
        if (a->kind == Type::Kind::Result && b->kind == Type::Kind::Result)
            return t_result(merge_unknown(a->elem, b->elem), merge_unknown(a->err, b->err));
        if (a->kind == Type::Kind::GenericRef && b->kind == Type::Kind::GenericRef &&
            a->name == b->name && a->params.size() == b->params.size()) {
            std::vector<TypePtr> params;
            for (size_t i = 0; i < a->params.size(); i++)
                params.push_back(merge_unknown(a->params[i], b->params[i]));
            return t_generic_ref(a->name, std::move(params));
        }
        if (a->kind == Type::Kind::Function && b->kind == Type::Kind::Function &&
            a->params.size() == b->params.size()) {
            std::vector<TypePtr> params;
            for (size_t i = 0; i < a->params.size(); i++)
                params.push_back(merge_unknown(a->params[i], b->params[i]));
            return t_function(std::move(params), merge_unknown(a->ret, b->ret));
        }
        return a;
    }

    static void numeric_pair(const TypePtr& a, const TypePtr& b, TypePtr& out, Pos p) {
        if (is_float(a) || is_float(b)) {
            if ((is_float(a) || is_int(a)) && (is_float(b) || is_int(b))) {
                out = t_f64();
                return;
            }
            throw Error(p, "numeric operands required");
        }
        if (!is_int(a) || !is_int(b))
            throw Error(p, "numeric operands required");
        out = nullptr;
    }

    static bool constant_int(const Expr& e, long long& out) {
        switch (e.kind) {
        case Expr::Kind::Int:
            if (e.unsigned_literal)
                return false;
            out = e.ival;
            return true;
        case Expr::Kind::Unary: {
            long long v = 0;
            if (e.op != "-" || !constant_int(*e.lhs, v))
                return false;
            out = -v;
            return true;
        }
        case Expr::Kind::Cast: {
            long long v = 0;
            if (!constant_int(*e.lhs, v))
                return false;
            out = truncate_int(v, e.ty);
            return true;
        }
        case Expr::Kind::Binary: {
            long long a = 0;
            long long b = 0;
            if (!constant_int(*e.lhs, a) || !constant_int(*e.rhs, b))
                return false;
            if (e.op == "+")
                out = a + b;
            else if (e.op == "-")
                out = a - b;
            else if (e.op == "*")
                out = a * b;
            else if (e.op == "/") {
                if (b == 0)
                    return false;
                out = a / b;
            } else if (e.op == "%") {
                if (b == 0)
                    return false;
                out = a % b;
            } else {
                return false;
            }
            return true;
        }
        default:
            return false;
        }
    }

    static bool constant_unsigned(const Expr& e, unsigned long long& out) {
        if (e.kind != Expr::Kind::Int)
            return false;
        out = e.uval;
        return true;
    }

    static bool potential_constant(const Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Int:
        case Expr::Kind::Float:
        case Expr::Kind::Bool:
        case Expr::Kind::String:
        case Expr::Kind::Var:
            return true;
        case Expr::Kind::Unary:
            return e.lhs && potential_constant(*e.lhs);
        case Expr::Kind::Binary:
            return e.lhs && e.rhs && potential_constant(*e.lhs) && potential_constant(*e.rhs);
        case Expr::Kind::Cast:
            return e.lhs && potential_constant(*e.lhs);
        case Expr::Kind::Call:
            if (!e.lhs || e.lhs->kind != Expr::Kind::Var)
                return false;
            for (auto& a : e.args)
                if (!potential_constant(*a))
                    return false;
            return true;
        default:
            return false;
        }
    }

    static bool same_underlying(const TypePtr& a, const TypePtr& b) {
        return a && b && a->kind == b->kind;
    }

    bool provably_constant(const Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Int:
        case Expr::Kind::Float:
        case Expr::Kind::Bool:
        case Expr::Kind::String:
            return true;
        case Expr::Kind::Var: {
            const VarInfo* v = scope_ ? scope_->lookup(e.text) : nullptr;
            return !v || v->constant_init;
        }
        case Expr::Kind::Unary:
            return e.lhs && provably_constant(*e.lhs);
        case Expr::Kind::Binary:
            return e.lhs && e.rhs && provably_constant(*e.lhs) && provably_constant(*e.rhs);
        case Expr::Kind::Cast:
            return e.lhs && provably_constant(*e.lhs);
        case Expr::Kind::Call: {
            if (!e.lhs || e.lhs->kind != Expr::Kind::Var)
                return false;
            auto it = functions_by_name_.find(e.lhs->text);
            if (it == functions_by_name_.end() || !it->second->pure)
                return false;
            for (auto& a : e.args)
                if (!provably_constant(*a))
                    return false;
            return true;
        }
        default:
            return false;
        }
    }

    bool all_provably_constant_args(const Expr& e) {
        for (auto& a : e.args)
            if (!provably_constant(*a))
                return false;
        return true;
    }

    static bool record_lit_needs_check(const Expr& e) {
        if (!e.ty)
            return false;
        if (e.ty->refinement) {
            if (e.args.size() == 1)
                return !(e.args[0]->ty && same_type(e.ty, e.args[0]->ty));
            return true;
        }
        if (e.ty->has_invariants())
            return true;
        if (e.ty->kind == Type::Kind::Record) {
            for (size_t i = 0; i < e.args.size(); i++) {
                for (auto& f : e.ty->fields)
                    if (f.name == e.names[i] && f.type->has_invariants() &&
                        !(e.args[i]->ty && same_type(f.type, e.args[i]->ty)))
                        return true;
            }
        }
        return false;
    }

    static bool value_assignable(const TypePtr& to, const TypePtr& from, const Expr& value) {
        if (assignable(to, from))
            return true;
        if (is_int(to) && is_int(from)) {
            if (to->kind == Type::Kind::U64) {
                unsigned long long u = 0;
                if (constant_unsigned(value, u))
                    return true;
            }
            long long v = 0;
            if (constant_int(value, v))
                return int_constant_fits(v, to);
        }
        if (to && to->refinement && to->has_invariants() && same_underlying(to, from) &&
            potential_constant(value))
            return true;
        if (to && to->refinement && to->has_invariants() && same_underlying(to, from)) {
            if (to->kind == Type::Kind::Bool && value.kind == Expr::Kind::Bool)
                return true;
            if (to->kind == Type::Kind::F64 && value.kind == Expr::Kind::Float)
                return true;
            if ((to->kind == Type::Kind::Str || to->kind == Type::Kind::Rune) &&
                value.kind == Expr::Kind::String)
                return true;
        }
        return false;
    }

    static bool constant_out_of_range(const TypePtr& to, const Expr& value, long long& v) {
        if (!is_int(to))
            return false;
        if (to->kind == Type::Kind::U64)
            return false;
        return constant_int(value, v) && !int_constant_fits(v, to);
    }

    struct FormatSpec {
        char fill = ' ';
        char align = '<';
        bool zero = false;
        int width = 0;
        int precision = -1;
        char type = 0;
    };

    static FormatSpec parse_format_spec(const std::string& spec, Pos p) {
        FormatSpec out;
        size_t i = 0;
        auto is_align = [](char c) { return c == '<' || c == '^' || c == '>'; };
        if (i + 1 < spec.size() && is_align(spec[i + 1])) {
            out.fill = spec[i];
            out.align = spec[i + 1];
            i += 2;
        } else if (i < spec.size() && is_align(spec[i])) {
            out.align = spec[i++];
        }
        if (i < spec.size() && spec[i] == '0') {
            out.zero = true;
            out.align = '>';
            i++;
        }
        long long width = 0;
        while (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
            width = width * 10 + (spec[i++] - '0');
            if (width > 65536)
                throw Error(p, "format width is too large");
        }
        out.width = static_cast<int>(width);
        if (i < spec.size() && spec[i] == '.') {
            i++;
            if (i >= spec.size() || !std::isdigit(static_cast<unsigned char>(spec[i])))
                throw Error(p, "expected precision digits after '.'");
            long long precision = 0;
            while (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
                precision = precision * 10 + (spec[i++] - '0');
                if (precision > 10000)
                    throw Error(p, "format precision is too large");
            }
            out.precision = static_cast<int>(precision);
        }
        if (i < spec.size())
            out.type = spec[i++];
        if (i != spec.size())
            throw Error(p, "invalid format specification '" + spec + "'");
        return out;
    }

    static void validate_format_spec(const TypePtr& type, const std::string& spec, Pos p) {
        FormatSpec parsed = parse_format_spec(spec, p);
        if (type->kind == Type::Kind::Enum || type->kind == Type::Kind::Option ||
            type->kind == Type::Kind::Result) {
            if (!spec.empty())
                throw Error(p, "format specifications are not supported for " + type_name(type));
            return;
        }
        if (is_int(type)) {
            if (parsed.precision >= 0)
                throw Error(p, "integer formats do not support precision");
            if (parsed.type && parsed.type != 'x' && parsed.type != 'X' && parsed.type != 'b' &&
                parsed.type != 'o')
                throw Error(p, "unsupported integer format type '" + std::string(1, parsed.type) +
                                   "'");
            return;
        }
        if (is_float(type)) {
            if (parsed.type && parsed.type != 'f' && parsed.type != 'e' && parsed.type != 'g')
                throw Error(p,
                            "unsupported float format type '" + std::string(1, parsed.type) + "'");
            return;
        }
        if (is_rune(type)) {
            if (parsed.precision >= 0)
                throw Error(p, "rune formats do not support precision");
            if (parsed.type && parsed.type != 'x' && parsed.type != 'X' && parsed.type != 'b' &&
                parsed.type != 'o' && parsed.type != 'u')
                throw Error(p,
                            "unsupported rune format type '" + std::string(1, parsed.type) + "'");
            return;
        }
        if (type->kind == Type::Kind::Bool || type->kind == Type::Kind::Str) {
            if (parsed.precision >= 0)
                throw Error(p, "text formats do not support precision");
            if (parsed.type && parsed.type != 's')
                throw Error(p,
                            "unsupported text format type '" + std::string(1, parsed.type) + "'");
            return;
        }
        throw Error(p, "cannot interpolate " + type_name(type));
    }

    void check_function(Function& fn) {
        auto saved_bounds = std::move(current_bounds_);
        current_bounds_.clear();
        if (!fn.type_params.empty())
            current_bounds_ = resolve_function_bounds(fn);

        std::string saved_module = current_module_;
        current_module_ = fn.module;
        scope_ = new Scope();
        current_ret_ = fn.ret;
        current_fn_ = fn.name;
        loop_depth_ = 0;
        defer_depth_ = 0;

        for (auto& p : fn.params) {
            validate_type(p.type, p.pos);
            if (p.type->kind == Type::Kind::Unknown)
                throw Error(p.pos, "unknown type '" + p.type->name + "'");
            if (p.type->kind == Type::Kind::Void)
                throw Error(p.pos, "parameter cannot have type void");
            scope_->declare(p.name, p.type, false, p.pos);
        }
        validate_type(fn.ret, fn.pos);
        if (fn.c_abi)
            validate_c_callback(fn);

        expand_contracts(fn);

        std::unordered_set<std::string> post_names;
        for (auto& c : fn.contracts) {
            if (c.kind != Contract::Kind::Post || c.result_name.empty())
                continue;
            if (scope_->lookup(c.result_name))
                throw Error(c.pos, "duplicate declaration of '" + c.result_name + "'");
            post_names.insert(c.result_name);
        }
        for (auto& c : fn.contracts) {
            if (c.kind == Contract::Kind::Post && !c.result_name.empty()) {
                scope_->push();
                for (auto& name : post_names)
                    scope_->declare(name, fn.ret, true, c.pos);
                TypePtr t = check_expr(*c.expr);
                if (t->kind != Type::Kind::Bool)
                    throw Error(c.pos, "contract expression must be bool");
                scope_->pop();
            } else {
                TypePtr t = check_expr(*c.expr);
                if (t->kind != Type::Kind::Bool)
                    throw Error(c.pos, "contract expression must be bool");
            }
        }

        if (fn.arrow) {
            if (fn.ret->kind == Type::Kind::Void)
                throw Error(fn.pos, "expression-bodied function must return a value");
            if (fn.arrow->kind == Expr::Kind::Embed && !fn.arrow->ty)
                fn.arrow->ty = fn.ret;
            if (fn.arrow->kind == Expr::Kind::List &&
                ((fn.ret->kind == Type::Kind::List && !fn.arrow->map_literal &&
                  fn.arrow->args.empty()) ||
                 (fn.ret->kind == Type::Kind::Map && fn.arrow->map_literal)))
                fn.arrow->ty = fn.ret;
            TypePtr t = check_expr_with(*fn.arrow, fn.ret);
            if (!value_assignable(fn.ret, t, *fn.arrow))
                throw Error(fn.arrow->pos,
                            "function returns " + type_name(t) + ", expected " + type_name(fn.ret));
        } else if (fn.body) {
            if (!fn.body->stmts.empty()) {
                Stmt* last_stmt = fn.body->stmts.back().get();
                if (last_stmt->kind == Stmt::Kind::Expr && last_stmt->expr &&
                    last_stmt->expr->kind == Expr::Kind::List &&
                    ((fn.ret->kind == Type::Kind::List && !last_stmt->expr->map_literal &&
                      last_stmt->expr->args.empty()) ||
                     (fn.ret->kind == Type::Kind::Map && last_stmt->expr->map_literal)))
                    last_stmt->expr->ty = fn.ret;
            }
            TypePtr last = check_block_expected(
                *fn.body, fn.ret->kind == Type::Kind::Void ? nullptr : fn.ret);
            if (fn.ret->kind != Type::Kind::Void) {
                bool implicit_ok =
                    last && last->kind != Type::Kind::Void && assignable(fn.ret, last);
                if (implicit_ok && !fn.body->stmts.empty() &&
                    fn.body->stmts.back()->kind == Stmt::Kind::Expr &&
                    fn.body->stmts.back()->expr) {
                    implicit_ok = value_assignable(fn.ret, last, *fn.body->stmts.back()->expr);
                }
                if (implicit_ok) {
                    /* The final expression is the implicit return value. */
                } else if (!contains_return(*fn.body)) {
                    throw Error(fn.body->pos, "function '" + fn.name +
                                                  "' can finish "
                                                  "without returning a value");
                }
            }
        } else {
            throw Error(fn.pos, "function has no body");
        }

        if (fn.pure) {
            if (fn.arrow)
                check_pure_expr(*fn.arrow, fn.name);
            if (fn.body)
                for (auto& stmt : fn.body->stmts)
                    check_pure_stmt(*stmt, fn.name);
        }

        delete scope_;
        scope_ = nullptr;
        current_bounds_ = std::move(saved_bounds);
        current_module_ = saved_module;
    }

    static bool contains_return(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Return)
                return true;
            if (s->kind == Stmt::Kind::Expr && s->expr && s->expr->kind == Expr::Kind::If) {
                if (expr_contains_return(*s->expr))
                    return true;
            }
            if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForIn ||
                s->kind == Stmt::Kind::ForCond) {
                if (s->block && contains_return(*s->block))
                    return true;
            }
            if (s->kind == Stmt::Kind::Block && s->block && contains_return(*s->block))
                return true;
        }
        return false;
    }

    static bool expr_contains_return(const Expr& e) {
        if (e.kind == Expr::Kind::If) {
            if (e.then_e && e.then_e->kind == Expr::Kind::Block && e.then_e->block &&
                contains_return(*e.then_e->block))
                return true;
            if (e.else_e && e.else_e->kind == Expr::Kind::Block && e.else_e->block &&
                contains_return(*e.else_e->block))
                return true;
            if (e.else_e && e.else_e->kind == Expr::Kind::If && expr_contains_return(*e.else_e))
                return true;
        }
        if (e.kind == Expr::Kind::Match) {
            for (auto& arm : e.arms)
                if (arm.body && arm.body->kind == Expr::Kind::Block && arm.body->block &&
                    contains_return(*arm.body->block))
                    return true;
        }
        if (e.kind == Expr::Kind::Block && e.block && contains_return(*e.block))
            return true;
        return false;
    }

    TypePtr check_block(Block& b) {
        scope_->push();
        TypePtr last;
        for (auto& s : b.stmts) {
            last = check_stmt(*s);
        }
        scope_->pop();
        return last ? last : t_void();
    }

    TypePtr check_block_expected(Block& b, TypePtr expected) {
        if (!expected || b.stmts.empty())
            return check_block(b);
        scope_->push();
        TypePtr last;
        for (size_t i = 0; i < b.stmts.size(); i++) {
            Stmt& s = *b.stmts[i];
            if (i + 1 == b.stmts.size() && s.kind == Stmt::Kind::Expr && s.expr)
                last = check_expr_with(*s.expr, expected);
            else
                last = check_stmt(s);
        }
        scope_->pop();
        return last ? last : t_void();
    }

    TypePtr check_stmt(Stmt& s) {
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var: {
            TypePtr init;
            if (s.decl_type && s.expr->kind == Expr::Kind::Embed && !s.expr->ty)
                s.expr->ty = s.decl_type;
            if (s.decl_type && s.expr->kind == Expr::Kind::List && s.expr->args.empty()) {
                s.expr->ty = s.decl_type;
                init = s.decl_type;
            } else {
                if (s.decl_type && s.decl_type->kind == Type::Kind::Map &&
                    s.expr->kind == Expr::Kind::List && s.expr->map_literal)
                    s.expr->ty = s.decl_type;
                init = check_expr_with(*s.expr, s.decl_type);
            }
            TypePtr t = s.decl_type ? s.decl_type : init;
            if (t->kind == Type::Kind::Unknown)
                throw Error(s.pos, "unknown type '" + t->name + "'");
            if (t->kind == Type::Kind::Void)
                throw Error(s.pos, "variable cannot have type void");
            if (s.decl_type)
                validate_type(s.decl_type, s.pos);
            if (s.decl_type && !value_assignable(t, init, *s.expr)) {
                long long v = 0;
                if (constant_out_of_range(t, *s.expr, v))
                    throw Error(s.pos, "integer constant " + std::to_string(v) +
                                           " does not fit in " + type_name(t));
                throw Error(s.pos,
                            "cannot initialise " + type_name(t) + " with " + type_name(init));
            }
            scope_->declare(s.name, t, s.kind == Stmt::Kind::Let, s.pos,
                            s.kind == Stmt::Kind::Let && provably_constant(*s.expr));
            return t_void();
        }
        case Stmt::Kind::Assign: {
            if (s.expr->kind != Expr::Kind::Var && s.expr->kind != Expr::Kind::Index &&
                s.expr->kind != Expr::Kind::Field)
                throw Error(s.pos, "assignment target must be a variable, field, or index");
            if (s.expr->kind != Expr::Kind::Var) {
                Expr* root = s.expr.get();
                while (root->kind == Expr::Kind::Index || root->kind == Expr::Kind::Field)
                    root = root->lhs.get();
                if (root->kind == Expr::Kind::Var) {
                    const VarInfo* rv = scope_->lookup(root->text);
                    if (rv && rv->is_const)
                        throw Error(s.pos, "cannot assign through const '" + root->text + "'");
                }
                TypePtr target = check_expr(*s.expr);
                if (s.expr->kind == Expr::Kind::Field && s.expr->lhs->ty &&
                    s.expr->lhs->ty->kind == Type::Kind::Record) {
                    for (auto& f : s.expr->lhs->ty->fields)
                        if (f.name == s.expr->text)
                            check_field_write(s.expr->lhs->ty, f, s.expr->pos);
                }
                if (s.expr->kind == Expr::Kind::Field && s.expr->lhs->ty &&
                    s.expr->lhs->ty->kind == Type::Kind::Record &&
                    s.expr->lhs->ty->has_invariants())
                    throw Error(s.pos, "cannot assign to a field of '" +
                                           type_name(s.expr->lhs->ty) +
                                           "' because it has invariants; replace the whole value");
                if (s.expr->kind == Expr::Kind::Index && s.expr->lhs->ty &&
                    s.expr->lhs->ty->kind == Type::Kind::Str)
                    throw Error(s.pos, "str values are immutable");
                if ((target->kind == Type::Kind::List || target->kind == Type::Kind::Map) &&
                    s.rhs->kind == Expr::Kind::List && s.rhs->args.empty() &&
                    s.rhs->map_literal == (target->kind == Type::Kind::Map))
                    s.rhs->ty = target;
                TypePtr rhs = check_expr_with(*s.rhs, target);
                bool map_target = s.expr->kind == Expr::Kind::Index && s.expr->lhs->ty &&
                                  s.expr->lhs->ty->kind == Type::Kind::Map;
                if (s.op == "=") {
                    if (!value_assignable(target, rhs, *s.rhs))
                        throw Error(s.pos,
                                    "cannot assign " + type_name(rhs) + " to " + type_name(target));
                } else if (map_target) {
                    if (target->refinement)
                        throw Error(s.pos, "compound assignment on refinement type '" +
                                               type_name(target) +
                                               "' requires explicit construction");
                    if (target->kind == Type::Kind::List && s.op == "+=" &&
                        rhs->kind == Type::Kind::List && same_type(target->elem, rhs->elem)) {
                        /* append to the list stored at this key */
                    } else if (target->kind == Type::Kind::Str && s.op == "+=" &&
                               rhs->kind == Type::Kind::Str) {
                        /* concatenate the string stored at this key */
                    } else {
                        if (!is_int(target) || !is_int(rhs))
                            throw Error(s.pos, "compound assignment requires integers");
                        if (is_narrow_int(target))
                            throw Error(s.pos, "compound assignment on " + type_name(target) +
                                                   " requires an explicit trunc");
                        if (int_rank(rhs) > int_rank(target))
                            throw Error(s.pos, "cannot narrow " + type_name(rhs) + " to " +
                                                   type_name(target));
                    }
                } else if (target->refinement) {
                    throw Error(s.pos, "compound assignment on refinement type '" +
                                           type_name(target) + "' requires explicit construction");
                } else if (target->kind == Type::Kind::List && s.op == "+=" &&
                           rhs->kind == Type::Kind::List && same_type(target->elem, rhs->elem)) {
                    throw Error(s.pos, "list append with += requires a variable target");
                } else if (target->kind == Type::Kind::Str && s.op == "+=" &&
                           rhs->kind == Type::Kind::Str) {
                    /* string concatenation */
                } else {
                    if (!is_int(target) || !is_int(rhs))
                        throw Error(s.pos, "compound assignment requires integers");
                    if (is_narrow_int(target))
                        throw Error(s.pos, "compound assignment on " + type_name(target) +
                                               " requires an explicit trunc");
                    if (int_rank(rhs) > int_rank(target))
                        throw Error(s.pos,
                                    "cannot narrow " + type_name(rhs) + " to " + type_name(target));
                }
                return t_void();
            }
            const VarInfo* v = scope_->lookup(s.expr->text);
            if (!v)
                throw Error(s.pos, "undefined variable '" + s.expr->text + "'");
            if (v->is_const)
                throw Error(s.pos, "cannot assign to '" + s.expr->text + "'");
            s.expr->ty = v->type;
            if ((v->type->kind == Type::Kind::List || v->type->kind == Type::Kind::Map) &&
                s.rhs->kind == Expr::Kind::List && s.rhs->args.empty() &&
                s.rhs->map_literal == (v->type->kind == Type::Kind::Map))
                s.rhs->ty = v->type;
            TypePtr rhs = check_expr_with(*s.rhs, v->type);
            if (s.op == "=") {
                if (!value_assignable(v->type, rhs, *s.rhs)) {
                    long long c = 0;
                    if (constant_out_of_range(v->type, *s.rhs, c))
                        throw Error(s.pos, "integer constant " + std::to_string(c) +
                                               " does not fit in " + type_name(v->type));
                    throw Error(s.pos,
                                "cannot assign " + type_name(rhs) + " to " + type_name(v->type));
                }
            } else if (s.op == "+=" && v->type->kind == Type::Kind::List &&
                       rhs->kind == Type::Kind::List && same_type(v->type->elem, rhs->elem)) {
                /* list append via concatenation */
            } else if (s.op == "+=" && v->type->kind == Type::Kind::Str &&
                       rhs->kind == Type::Kind::Str) {
                /* string concatenation */
            } else {
                if (v->type->refinement)
                    throw Error(s.pos, "compound assignment on refinement type '" +
                                           type_name(v->type) + "' requires explicit construction");
                if (!is_int(v->type) || !is_int(rhs))
                    throw Error(s.pos, "compound assignment requires integers");
                if (is_narrow_int(v->type))
                    throw Error(s.pos, "compound assignment on " + type_name(v->type) +
                                           " requires an explicit trunc");
                if (int_rank(rhs) > int_rank(v->type))
                    throw Error(s.pos,
                                "cannot narrow " + type_name(rhs) + " to " + type_name(v->type));
            }
            return t_void();
        }
        case Stmt::Kind::Return: {
            if (defer_depth_ > 0)
                throw Error(s.pos, "cannot return from inside a defer body");
            if (s.expr) {
                if (s.expr->kind == Expr::Kind::Embed && !s.expr->ty)
                    s.expr->ty = current_ret_;
                if (s.expr->kind == Expr::Kind::List &&
                    ((current_ret_->kind == Type::Kind::List && !s.expr->map_literal &&
                      s.expr->args.empty()) ||
                     (current_ret_->kind == Type::Kind::Map && s.expr->map_literal)))
                    s.expr->ty = current_ret_;
                TypePtr t = check_expr_with(*s.expr, current_ret_);
                if (current_ret_->kind == Type::Kind::Void)
                    throw Error(s.pos, "void function cannot return a value");
                if (!value_assignable(current_ret_, t, *s.expr))
                    throw Error(s.pos, "returning " + type_name(t) +
                                           " from function "
                                           "returning " +
                                           type_name(current_ret_));
            } else if (current_ret_->kind != Type::Kind::Void) {
                throw Error(s.pos, "return value required");
            }
            return t_void();
        }
        case Stmt::Kind::Assert: {
            TypePtr t = check_expr(*s.expr);
            if (t->kind != Type::Kind::Bool)
                throw Error(s.expr->pos, "assert condition must be bool");
            return t_void();
        }
        case Stmt::Kind::ForRange: {
            TypePtr lo = check_expr(*s.lo);
            TypePtr hi = check_expr(*s.hi);
            TypePtr it = unify_int(lo, hi, s.pos);
            scope_->push();
            scope_->declare(s.name, it, false, s.pos);
            loop_depth_++;
            for (auto& inv : s.invariants) {
                TypePtr t = check_expr(*inv);
                if (t->kind != Type::Kind::Bool)
                    throw Error(inv->pos, "loop invariant must be bool");
            }
            check_block(*s.block);
            loop_depth_--;
            scope_->pop();
            return t_void();
        }
        case Stmt::Kind::ForIn: {
            TypePtr it = check_expr(*s.expr);
            if (it->kind != Type::Kind::List && it->kind != Type::Kind::Map)
                throw Error(s.pos, "for-in requires a list or map");
            scope_->push();
            scope_->declare(s.name, it->kind == Type::Kind::Map ? it->key : it->elem, false, s.pos);
            loop_depth_++;
            for (auto& inv : s.invariants) {
                TypePtr t = check_expr(*inv);
                if (t->kind != Type::Kind::Bool)
                    throw Error(inv->pos, "loop invariant must be bool");
            }
            check_block(*s.block);
            loop_depth_--;
            scope_->pop();
            return t_void();
        }
        case Stmt::Kind::ForCond: {
            TypePtr c = check_expr(*s.cond);
            if (c->kind != Type::Kind::Bool)
                throw Error(s.pos, "for condition must be bool");
            for (auto& inv : s.invariants) {
                TypePtr t = check_expr(*inv);
                if (t->kind != Type::Kind::Bool)
                    throw Error(inv->pos, "loop invariant must be bool");
            }
            loop_depth_++;
            check_block(*s.block);
            loop_depth_--;
            return t_void();
        }
        case Stmt::Kind::Break:
            if (defer_depth_ > 0 && !loop_depth_)
                throw Error(s.pos, "cannot break out of a defer body");
            if (!loop_depth_)
                throw Error(s.pos, "break outside a loop");
            return t_void();
        case Stmt::Kind::Continue:
            if (defer_depth_ > 0 && !loop_depth_)
                throw Error(s.pos, "cannot continue out of a defer body");
            if (!loop_depth_)
                throw Error(s.pos, "continue outside a loop");
            return t_void();
        case Stmt::Kind::Expr:
            check_expr(*s.expr);
            return (s.expr->ty && s.expr->ty->kind != Type::Kind::Void) ? s.expr->ty : t_void();
        case Stmt::Kind::Block:
            return check_block(*s.block);
        case Stmt::Kind::Defer: {
            int saved_loop = loop_depth_;
            loop_depth_ = 0;
            defer_depth_++;
            if (s.expr) {
                check_expr(*s.expr);
            } else if (s.block) {
                check_block(*s.block);
            } else {
                throw Error(s.pos, "defer requires a call or a block");
            }
            defer_depth_--;
            loop_depth_ = saved_loop;
            return t_void();
        }
        }
        return t_void();
    }

    TypePtr function_type(const FuncSig& sig) {
        return sig.c_abi ? t_cfunction(sig.params, sig.ret) : t_function(sig.params, sig.ret);
    }

    void infer_type(const TypePtr& pattern, const TypePtr& actual, TypeSubst& subst, Pos p) {
        if (!pattern || !actual)
            return;
        if (pattern->kind == Type::Kind::Param) {
            if (actual->kind == Type::Kind::Unknown || contains_type_param(actual))
                return;
            auto it = subst.find(pattern->name);
            if (it == subst.end()) {
                subst[pattern->name] = actual;
            } else if (!same_type(it->second, actual)) {
                throw Error(p, "conflicting types for type parameter '" + pattern->name + "'");
            }
            return;
        }
        if (pattern->kind == Type::Kind::List && actual->kind == Type::Kind::List) {
            infer_type(pattern->elem, actual->elem, subst, p);
            return;
        }
        if (pattern->kind == Type::Kind::Option && actual->kind == Type::Kind::Option) {
            infer_type(pattern->elem, actual->elem, subst, p);
            return;
        }
        if (pattern->kind == Type::Kind::Result && actual->kind == Type::Kind::Result) {
            infer_type(pattern->elem, actual->elem, subst, p);
            infer_type(pattern->err, actual->err, subst, p);
            return;
        }
        if (pattern->kind == Type::Kind::GenericRef && pattern->base && actual->base &&
            pattern->base == actual->base && pattern->params.size() == actual->params.size()) {
            for (size_t i = 0; i < pattern->params.size(); i++)
                infer_type(pattern->params[i], actual->params[i], subst, p);
            return;
        }
        if (pattern->kind == Type::Kind::GenericRef && actual->kind == Type::Kind::GenericRef &&
            pattern->base && actual->base && pattern->base == actual->base &&
            pattern->params.size() == actual->params.size()) {
            for (size_t i = 0; i < pattern->params.size(); i++)
                infer_type(pattern->params[i], actual->params[i], subst, p);
            return;
        }
        if (pattern->kind == Type::Kind::Function && actual->kind == Type::Kind::Function) {
            if (pattern->params.size() != actual->params.size())
                throw Error(p, "function argument has the wrong number of parameters");
            for (size_t i = 0; i < pattern->params.size(); i++)
                infer_type(pattern->params[i], actual->params[i], subst, p);
            infer_type(pattern->ret, actual->ret, subst, p);
        }
    }

    std::string instantiate_generic(const std::string& name, const TypeSubst& subst, Pos p) {
        Function* original = functions_by_name_[name];
        validate_generic_bounds(*original, subst, p);
        std::string key = name;
        for (auto& param : original->type_params) {
            auto it = subst.find(param);
            if (it == subst.end())
                throw Error(p, "cannot infer type parameter '" + param + "'");
            key += "|" + type_name(it->second);
        }
        auto existing = instances_.find(key);
        if (existing != instances_.end())
            return existing->second;

        std::string instance_name = name + "$" + std::to_string(instance_counter_++);
        auto instance = instantiate_function_ast(*original, subst, instance_name);
        FuncSig sig;
        sig.ret = instance->ret;
        sig.c_abi = original->c_abi;
        for (auto& param : instance->params)
            sig.params.push_back(param.type);
        sigs_[instance_name] = std::move(sig);
        functions_by_name_[instance_name] = instance.get();
        program_.functions.push_back(std::move(instance));
        instances_[key] = instance_name;
        return instance_name;
    }

    TypePtr check_lambda(Expr& e, TypePtr expected) {
        if (e.ty && e.ty->kind == Type::Kind::Function && !e.arrow && !e.block)
            return e.ty;

        TypePtr exp_fn = expected && expected->kind == Type::Kind::Function ? expected : nullptr;
        if (exp_fn && e.params.size() != exp_fn->params.size())
            throw Error(e.pos, "lambda takes " + std::to_string(e.params.size()) +
                                   " parameters, expected " +
                                   std::to_string(exp_fn->params.size()));

        std::vector<TypePtr> param_types;
        for (size_t i = 0; i < e.params.size(); i++) {
            TypePtr pt = e.params[i].type;
            if (!pt && exp_fn)
                pt = exp_fn->params[i];
            if (!pt || pt->kind == Type::Kind::Param)
                throw Error(e.params[i].pos,
                            "cannot infer the type of lambda parameter '" + e.params[i].name + "'");
            param_types.push_back(pt);
        }

        std::string name = current_fn_ + "$lambda" + std::to_string(lambda_counter_++);
        std::string saved_fn = current_fn_;
        TypePtr saved_ret = current_ret_;
        int saved_loop = loop_depth_;
        int saved_defer = defer_depth_;
        current_fn_ = name;
        current_ret_ = e.lambda_ret ? e.lambda_ret : (exp_fn ? exp_fn->ret : t_void());
        loop_depth_ = 0;
        defer_depth_ = 0;

        scope_->push();
        for (size_t i = 0; i < e.params.size(); i++)
            scope_->declare(e.params[i].name, param_types[i], true, e.params[i].pos);

        TypePtr body_ty;
        if (e.arrow)
            body_ty = check_expr_with(*e.arrow, current_ret_);
        else if (e.block)
            body_ty = check_block_expected(*e.block, current_ret_);
        else
            throw Error(e.pos, "lambda has no body");

        TypePtr ret = e.lambda_ret ? e.lambda_ret : body_ty;
        if ((!ret || ret->kind == Type::Kind::Void) && exp_fn && exp_fn->ret &&
            exp_fn->ret->kind != Type::Kind::Param && exp_fn->ret->kind != Type::Kind::Void)
            ret = exp_fn->ret;
        if (exp_fn && exp_fn->ret && exp_fn->ret->kind != Type::Kind::Param &&
            exp_fn->ret->kind != Type::Kind::Void && ret && assignable(exp_fn->ret, ret))
            ret = exp_fn->ret;
        if (!ret)
            ret = t_void();

        scope_->pop();
        current_fn_ = saved_fn;
        current_ret_ = saved_ret;
        loop_depth_ = saved_loop;
        defer_depth_ = saved_defer;

        auto fn = std::make_unique<Function>();
        fn->name = name;
        fn->module = program_.module;
        fn->ret = ret;
        fn->is_lambda = true;
        fn->pos = e.pos;
        for (size_t i = 0; i < e.params.size(); i++) {
            Param p;
            p.name = e.params[i].name;
            p.pos = e.params[i].pos;
            p.type = param_types[i];
            fn->params.push_back(std::move(p));
        }
        fn->arrow = std::move(e.arrow);
        fn->body = std::move(e.block);
        program_.functions.push_back(std::move(fn));

        e.text = name;
        e.params.clear();
        e.lambda_ret.reset();
        e.ty = t_function(std::move(param_types), ret);
        return e.ty;
    }

    bool mutable_receiver(const Expr& e) {
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field || root->kind == Expr::Kind::Index)
            root = root->lhs.get();
        if (root->kind != Expr::Kind::Var)
            return false;
        const VarInfo* v = scope_->lookup(root->text);
        return v && !v->is_const;
    }

    TypePtr check_call(Expr& e, TypePtr expected = nullptr) {
        if (e.lhs->kind == Expr::Kind::Var && e.lhs->variant_literal) {
            TypePtr t = check_variant_call(e, expected);
            e.lhs->ty = t;
            return t;
        }
        if (e.lhs->kind == Expr::Kind::Field && e.lhs->lhs &&
            e.lhs->lhs->kind == Expr::Kind::Var && !scope_->lookup(e.lhs->lhs->text)) {
            auto it = types_.find(e.lhs->lhs->text);
            if (it != types_.end() && it->second->kind == Type::Kind::Sum) {
                TypePtr t = check_qualified_variant(e, it->second, expected);
                e.lhs->ty = t;
                return t;
            }
        }

        if (e.method_call && e.lhs->kind == Expr::Kind::Var && !e.args.empty()) {
            const std::string& method_name = e.lhs->text;
            TypePtr recv = check_expr(*e.args[0]);
            if (recv->kind == Type::Kind::List &&
                (method_name == "reserve" || method_name == "resize")) {
                if (!mutable_receiver(*e.args[0]))
                    throw Error(e.pos, method_name + " requires a mutable list receiver");
                if (e.args[0]->kind == Expr::Kind::Field && e.args[0]->lhs->ty &&
                    e.args[0]->lhs->ty->kind == Type::Kind::Record &&
                    e.args[0]->lhs->ty->has_invariants())
                    throw Error(e.pos, "cannot mutate a field of '" +
                                           type_name(e.args[0]->lhs->ty) +
                                           "' because it has invariants; replace the whole value");
                if (method_name == "reserve") {
                    if (e.args.size() != 2)
                        throw Error(e.pos, "reserve expects 1 argument");
                    TypePtr amount = check_expr(*e.args[1]);
                    if (!is_int(amount))
                        throw Error(e.args[1]->pos, "reserve expects an integer capacity");
                    e.builtin_list_reserve = true;
                    return t_result(t_void(), t_str());
                }
                if (e.args.size() != 3)
                    throw Error(e.pos, "resize expects 2 arguments");
                TypePtr amount = check_expr(*e.args[1]);
                if (!is_int(amount))
                    throw Error(e.args[1]->pos, "resize expects an integer length");
                if (!e.args[2]->ty && e.args[2]->kind == Expr::Kind::List &&
                    e.args[2]->args.empty() && recv->elem->kind == Type::Kind::List)
                    e.args[2]->ty = recv->elem;
                TypePtr fill = check_expr(*e.args[2]);
                if (!value_assignable(recv->elem, fill, *e.args[2]))
                    throw Error(e.args[2]->pos,
                                "cannot fill " + type_name(recv) + " with " + type_name(fill));
                e.builtin_list_resize = true;
                return t_result(t_void(), t_str());
            }
            if (recv->kind == Type::Kind::Map) {
                if (method_name == "get" || method_name == "remove" || method_name == "has" ||
                    method_name == "contains") {
                    if (e.args.size() != 2)
                        throw Error(e.pos, method_name + " expects 1 argument");
                    TypePtr key_type = check_expr(*e.args[1]);
                    if (!value_assignable(recv->key, key_type, *e.args[1]))
                        throw Error(e.args[1]->pos, "map key has type " + type_name(key_type) +
                                                        ", expected " + type_name(recv->key));
                    if (method_name == "get") {
                        e.builtin_map_get = true;
                        return t_option(recv->value);
                    }
                    if (method_name == "remove") {
                        if (!mutable_receiver(*e.args[0]))
                            throw Error(e.pos, "remove requires a mutable map receiver");
                        e.builtin_map_remove = true;
                        return t_option(recv->value);
                    }
                    e.builtin_map_has = true;
                    return t_bool();
                }
                if (method_name == "keys" || method_name == "values") {
                    if (e.args.size() != 1)
                        throw Error(e.pos, method_name + " expects no arguments");
                    if (method_name == "keys") {
                        e.builtin_map_keys = true;
                        return t_list(recv->key);
                    }
                    e.builtin_map_values = true;
                    return t_list(recv->value);
                }
                throw Error(e.pos, "unknown map method '" + method_name + "'");
            }
            std::string key = type_name(recv) + "." + method_name;
            auto method = methods_.find(key);
            if (method == methods_.end() && recv && recv->base)
                method = methods_.find(type_name(recv->base) + "." + method_name);
            if (method != methods_.end()) {
                auto sig_it = sigs_.find(method->second);
                if (sig_it == sigs_.end())
                    throw Error(e.pos, "unknown method '" + method_name + "'");
                FuncSig& sig = sig_it->second;
                if (e.args.size() != sig.params.size()) {
                    size_t expected = sig.params.empty() ? 0 : sig.params.size() - 1;
                    throw Error(e.pos, "method '" + method_name + "' expects " +
                                           std::to_string(expected) + " arguments");
                }
                for (size_t i = 0; i < e.args.size(); i++) {
                    TypePtr at;
                    if (i == 0)
                        at = recv;
                    else if (e.args[i]->kind == Expr::Kind::Lambda)
                        at = check_lambda(*e.args[i], sig.params[i]);
                    else
                        at = check_expr_with(*e.args[i], sig.params[i]);
                    if (!value_assignable(sig.params[i], at, *e.args[i]))
                        throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                        " has type " + type_name(at) +
                                                        ", expected " + type_name(sig.params[i]));
                }
                e.lhs->text = method->second;
                e.lhs->ty = function_type(sig);
                return sig.ret;
            }

            if (recv && recv->kind == Type::Kind::Param) {
                auto bound_it = current_bounds_.find(recv->name);
                if (bound_it != current_bounds_.end()) {
                    const ResolvedMethod* found = nullptr;
                    for (auto& candidate : bound_it->second.methods) {
                        if (candidate.method->name != method_name)
                            continue;
                        if (found && found->method != candidate.method)
                            throw Error(e.pos, "ambiguous method '" + method_name +
                                                   "' for type parameter '" + recv->name + "'");
                        found = &candidate;
                    }
                    if (found) {
                        TypeSubst subst = found->subst;
                        subst["Self"] = recv;
                        std::vector<TypePtr> params;
                        for (auto& p : found->method->params)
                            params.push_back(substitute_type(p.type, subst));
                        TypePtr ret = substitute_type(found->method->ret, subst);
                        if (e.args.size() != params.size())
                            throw Error(e.pos, "method '" + method_name + "' expects " +
                                                   std::to_string(params.size() - 1) +
                                                   " arguments");
                        for (size_t i = 0; i < e.args.size(); i++) {
                            TypePtr at;
                            if (i == 0)
                                at = recv;
                            else if (e.args[i]->kind == Expr::Kind::Lambda)
                                at = check_lambda(*e.args[i], params[i]);
                            else
                                at = check_expr_with(*e.args[i], params[i]);
                            if (!value_assignable(params[i], at, *e.args[i]))
                                throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                                " has type " + type_name(at) +
                                                                ", expected " +
                                                                type_name(params[i]));
                        }
                        e.lhs->ty = t_function(params, ret);
                        return ret;
                    }
                }
            }

            if (recv && recv->kind == Type::Kind::Record) {
                for (auto& field : recv->fields) {
                    if (field.name != method_name || !field.type ||
                        field.type->kind != Type::Kind::Function)
                        continue;
                    Error err(e.pos, "function-valued field '" + method_name +
                                         "' cannot be called with method syntax");
                    err.at(e.end);
                    err.primary("method syntax only resolves free functions and trait "
                                "methods");
                    err.hint("bind the field first: `const " + method_name +
                             " = value." + method_name + "` then call `" + method_name +
                             "(...)`");
                    throw err;
                }
            }
        }

        // No built-in or impl method matched.  If the member spelling also
        // names an imported free function, treat the receiver as its first
        // argument (UFCS-style method syntax).
        if (e.method_call && e.lhs->kind == Expr::Kind::Var && !e.method_import.empty())
            e.lhs->text = e.method_import;

        if (e.lhs->kind != Expr::Kind::Var) {
            TypePtr ft = check_expr(*e.lhs);
            if (ft->kind != Type::Kind::Function)
                throw Error(e.pos, "called expression is not a function");
            if (e.args.size() != ft->params.size())
                throw Error(e.pos,
                            "function expects " + std::to_string(ft->params.size()) + " arguments");
            for (size_t i = 0; i < e.args.size(); i++) {
                TypePtr at = e.args[i]->kind == Expr::Kind::Lambda
                                 ? check_lambda(*e.args[i], ft->params[i])
                                 : check_expr_with(*e.args[i], ft->params[i]);
                if (!value_assignable(ft->params[i], at, *e.args[i]))
                    throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) + " has type " +
                                                    type_name(at) + ", expected " +
                                                    type_name(ft->params[i]));
            }
            return ft->ret;
        }

        const std::string& name = e.lhs->text;

        const VarInfo* local = scope_->lookup(name);
        if (local && local->type->kind == Type::Kind::Function) {
            TypePtr ft = local->type;
            if (e.args.size() != ft->params.size())
                throw Error(e.pos,
                            "function expects " + std::to_string(ft->params.size()) + " arguments");
            for (size_t i = 0; i < e.args.size(); i++) {
                TypePtr at = e.args[i]->kind == Expr::Kind::Lambda
                                 ? check_lambda(*e.args[i], ft->params[i])
                                 : check_expr_with(*e.args[i], ft->params[i]);
                if (!value_assignable(ft->params[i], at, *e.args[i]))
                    throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) + " has type " +
                                                    type_name(at) + ", expected " +
                                                    type_name(ft->params[i]));
            }
            e.lhs->ty = ft;
            return ft->ret;
        }

        if (!ctors_.count(name) && !generic_ctors_.count(name) &&
            (name == "Some" || name == "Success" || name == "Error")) {
            if (e.args.size() != 1)
                throw Error(e.pos, name + " expects exactly one argument");
            TypePtr at = check_expr(*e.args[0]);
            if (name == "Some")
                return t_option(at);
            if (name == "Success")
                return t_result(at, t_unknown("?"));
            return t_result(t_unknown("?"), at);
        }

        if (name == "hash") {
            if (e.args.size() != 1)
                throw Error(e.pos, "hash expects exactly one argument");
            TypePtr t = check_expr(*e.args[0]);
            if (!(is_int(t) || is_float(t) || is_rune(t) || t->kind == Type::Kind::Bool ||
                  t->kind == Type::Kind::Str || t->kind == Type::Kind::Enum))
                throw Error(e.pos, "cannot hash " + type_name(t));
            return t_u64();
        }

        if (name == "cstr::from_str" || name == "cstr::to_str" || name == "cstr::to_bytes" ||
            name == "cstr::is_null" || name == "cstr::null" || name == "cstr::from_ptr" ||
            name == "ptr::null" || name == "ptr::add" || name == "ptr::from_cstr") {
            for (auto& a : e.args)
                check_expr(*a);
            auto require = [&](size_t count) {
                if (e.args.size() != count)
                    throw Error(e.pos, name + " expects " + std::to_string(count) + " arguments");
            };
            if (name == "cstr::from_str") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Str)
                    throw Error(e.pos, "cstr::from_str expects str");
                return t_cstr();
            }
            if (name == "cstr::from_ptr") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Ptr)
                    throw Error(e.pos, "cstr::from_ptr expects ptr");
                return t_cstr();
            }
            if (name == "cstr::to_str") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::CStr)
                    throw Error(e.pos, "cstr::to_str expects cstr");
                return t_result(t_str(), t_cstr_error());
            }
            if (name == "cstr::to_bytes") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::CStr)
                    throw Error(e.pos, "cstr::to_bytes expects cstr");
                return t_result(t_bytes(), t_cstr_error());
            }
            if (name == "cstr::is_null") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::CStr)
                    throw Error(e.pos, "cstr::is_null expects cstr");
                return t_bool();
            }
            if (name == "cstr::null") {
                require(0);
                return t_cstr();
            }
            if (name == "ptr::add") {
                require(2);
                if (e.args[0]->ty->kind != Type::Kind::Ptr || !is_int(e.args[1]->ty))
                    throw Error(e.pos, "ptr::add expects (ptr, integer)");
                return t_ptr();
            }
            if (name == "ptr::from_cstr") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::CStr)
                    throw Error(e.pos, "ptr::from_cstr expects cstr");
                return t_ptr();
            }
            require(0);
            return t_ptr();
        }

        if (name == "rune::from_u32" || name == "rune::to_u32" || name == "str::rune_count" ||
            name == "str::rune_count_lossy" || name == "str::rune_at" || name == "str::runes" ||
            name == "str::runes_lossy" || name == "str::slice_runes" ||
            name == "str::slice_runes_lossy") {
            for (auto& a : e.args)
                check_expr(*a);
            auto require = [&](size_t count) {
                if (e.args.size() != count)
                    throw Error(e.pos, name + " expects " + std::to_string(count) + " arguments");
            };
            if (name == "rune::from_u32") {
                require(1);
                if (!is_int(e.args[0]->ty))
                    throw Error(e.pos, "rune::from_u32 expects u32");
                return t_result(t_rune(), t_utf8_error());
            }
            if (name == "rune::to_u32") {
                require(1);
                if (!is_rune(e.args[0]->ty))
                    throw Error(e.pos, "rune::to_u32 expects rune");
                return t_u32();
            }
            if (name == "str::rune_count" || name == "str::rune_count_lossy") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Str)
                    throw Error(e.pos, name + " expects str");
                if (name == "str::rune_count")
                    return t_result(t_u64(), t_utf8_error());
                return t_u64();
            }
            if (name == "str::rune_at") {
                require(2);
                if (e.args[0]->ty->kind != Type::Kind::Str || !is_int(e.args[1]->ty))
                    throw Error(e.pos, "str::rune_at expects (str, u64)");
                return t_result(t_rune(), t_utf8_error());
            }
            if (name == "str::runes" || name == "str::runes_lossy") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Str)
                    throw Error(e.pos, name + " expects str");
                TypePtr list = t_list(t_rune());
                if (name == "str::runes")
                    return t_result(list, t_utf8_error());
                return list;
            }
            require(3);
            if (e.args[0]->ty->kind != Type::Kind::Str || !is_int(e.args[1]->ty) ||
                !is_int(e.args[2]->ty))
                throw Error(e.pos, name + " expects (str, u64, u64)");
            if (name == "str::slice_runes")
                return t_result(t_str(), t_utf8_error());
            return t_str();
        }

        if (name == "bytes::new" || name == "bytes::from_str" || name == "bytes::from_ptr" ||
            name == "bytes::to_str" || name == "bytes::append" || name == "bytes::slice" ||
            name == "str::slice" || name == "bytes::ptr") {
            for (auto& a : e.args)
                check_expr(*a);
            auto require = [&](size_t count) {
                if (e.args.size() != count)
                    throw Error(e.pos, name + " expects " + std::to_string(count) + " arguments");
            };
            if (name == "bytes::new") {
                require(1);
                if (!is_int(e.args[0]->ty))
                    throw Error(e.pos, "bytes::new expects an integer length");
                return t_bytes();
            }
            if (name == "bytes::from_str") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Str)
                    throw Error(e.pos, "bytes::from_str expects str");
                return t_bytes();
            }
            if (name == "bytes::from_ptr") {
                require(2);
                if (e.args[0]->ty->kind != Type::Kind::Ptr || !is_int(e.args[1]->ty))
                    throw Error(e.pos, "bytes::from_ptr expects (ptr, u64)");
                return t_bytes();
            }
            if (name == "bytes::to_str") {
                require(1);
                if (e.args[0]->ty->kind != Type::Kind::Bytes)
                    throw Error(e.pos, "bytes::to_str expects bytes");
                return t_str();
            }
            if (name == "bytes::append") {
                require(2);
                if (e.args[0]->ty->kind != Type::Kind::Bytes || !is_int(e.args[1]->ty))
                    throw Error(e.pos, "bytes::append expects (bytes, u8)");
                return t_bytes();
            }
            if (name == "bytes::slice") {
                require(3);
                if (e.args[0]->ty->kind != Type::Kind::Bytes || !is_int(e.args[1]->ty) ||
                    !is_int(e.args[2]->ty))
                    throw Error(e.pos, "bytes::slice expects (bytes, u64, u64)");
                return t_bytes();
            }
            if (name == "str::slice") {
                require(3);
                if (e.args[0]->ty->kind != Type::Kind::Str || !is_int(e.args[1]->ty) ||
                    !is_int(e.args[2]->ty))
                    throw Error(e.pos, "str::slice expects (str, u64, u64)");
                return t_str();
            }
            require(1);
            if (e.args[0]->ty->kind != Type::Kind::Bytes)
                throw Error(e.pos, "bytes::ptr expects bytes");
            return t_ptr();
        }

        if (name == "print" || name == "immix::alloc" || name == "immix::store" ||
            name == "immix::load" || name == "immix::alive" || name == "immix::collect" ||
            name == "immix::verify" || name == "immix::pin" || name == "immix::unpin") {
            for (auto& a : e.args)
                check_expr(*a);
            if (name == "print") {
                if (e.args.size() != 1)
                    throw Error(e.pos, "print takes exactly one argument");
                if (!printable(e.args[0]->ty))
                    throw Error(e.pos, "cannot print " + type_name(e.args[0]->ty));
                return t_void();
            }
            if (name == "immix::alloc") {
                if (e.args.size() != 1 || !is_int(e.args[0]->ty))
                    throw Error(e.pos, "immix::alloc takes one integer");
                return t_ptr();
            }
            if (name == "immix::store") {
                if (e.args.size() != 3 || e.args[0]->ty->kind != Type::Kind::Ptr ||
                    !is_int(e.args[1]->ty) || e.args[2]->ty->kind != Type::Kind::Ptr)
                    throw Error(e.pos, "immix::store takes (ptr, i32, ptr)");
                return t_void();
            }
            if (name == "immix::load") {
                if (e.args.size() != 2 || e.args[0]->ty->kind != Type::Kind::Ptr ||
                    !is_int(e.args[1]->ty))
                    throw Error(e.pos, "immix::load takes (ptr, i32)");
                return t_ptr();
            }
            if (name == "immix::alive") {
                if (e.args.size() != 1 || e.args[0]->ty->kind != Type::Kind::Ptr)
                    throw Error(e.pos, "immix::alive takes a ptr");
                return t_bool();
            }
            if (name == "immix::collect" || name == "immix::verify") {
                if (!e.args.empty())
                    throw Error(e.pos, name + " takes no arguments");
                return t_void();
            }
            if (e.args.size() != 1 || e.args[0]->ty->kind != Type::Kind::Ptr)
                throw Error(e.pos, name + " takes a ptr");
            return t_void();
        }

        if (name == "get" && !sigs_.count(name)) {
            if (e.args.size() != 2)
                throw Error(e.pos, "get expects (list, index)");
            TypePtr base = check_expr(*e.args[0]);
            TypePtr index = check_expr(*e.args[1]);
            if (base->kind != Type::Kind::List)
                throw Error(e.pos, "get expects a list as its first argument");
            if (!is_int(index))
                throw Error(e.args[1]->pos, "get index must be an integer");
            e.builtin_list_get = true;
            return t_option(base->elem);
        }

        auto it = sigs_.find(name);
        if (it == sigs_.end()) {
            if (ctors_.count(name) || generic_ctors_.count(name))
                unqualified_variant_error(*e.lhs, name);
            throw Error(e.pos, "unknown function '" + name + "'");
        }
        FuncSig sig = it->second;
        Function* original = functions_by_name_.count(name) ? functions_by_name_[name] : nullptr;

        std::vector<TypePtr> arg_types(e.args.size());
        if (original && !original->type_params.empty()) {
            TypeSubst subst;
            for (size_t i = 0; i < e.args.size(); i++) {
                if (e.args[i]->kind == Expr::Kind::Lambda)
                    continue;
                TypePtr want = substitute_type(sig.params[i], subst);
                arg_types[i] = check_expr_with(*e.args[i], want);
                infer_type(sig.params[i], arg_types[i], subst, e.args[i]->pos);
            }
            for (size_t i = 0; i < e.args.size(); i++) {
                if (e.args[i]->kind != Expr::Kind::Lambda)
                    continue;
                TypePtr expected = substitute_type(sig.params[i], subst);
                arg_types[i] = check_lambda(*e.args[i], expected);
                infer_type(expected, arg_types[i], subst, e.args[i]->pos);
            }
            for (size_t i = 0; i < e.args.size(); i++) {
                substitute_expr_types(*e.args[i], subst);
                arg_types[i] = substitute_type(arg_types[i], subst);
            }
            std::string instance;
            validate_generic_bounds(*original, subst, e.pos);

            bool unresolved = false;
            for (auto& param : original->type_params) {
                auto found = subst.find(param);
                if (found != subst.end() && contains_type_param(found->second))
                    unresolved = true;
            }
            for (auto& type : arg_types)
                if (type && contains_type_param(type))
                    unresolved = true;

            if (unresolved) {
                FuncSig abstract_sig;
                abstract_sig.ret = substitute_type(sig.ret, subst);
                for (auto& param : sig.params)
                    abstract_sig.params.push_back(substitute_type(param, subst));
                if (e.args.size() != abstract_sig.params.size())
                    throw Error(e.pos, "function '" + name + "' expects " +
                                           std::to_string(abstract_sig.params.size()) +
                                           " arguments");
                for (size_t i = 0; i < e.args.size(); i++) {
                    if (!value_assignable(abstract_sig.params[i], arg_types[i], *e.args[i]))
                        throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                        " has type " + type_name(arg_types[i]) +
                                                        ", expected " +
                                                        type_name(abstract_sig.params[i]));
                }
                e.lhs->ty = function_type(abstract_sig);
                return abstract_sig.ret;
            }

            instance = instantiate_generic(name, subst, e.pos);
            FuncSig& instantiated = sigs_[instance];
            if (e.args.size() != instantiated.params.size())
                throw Error(e.pos, "function '" + name + "' expects " +
                                       std::to_string(instantiated.params.size()) + " arguments");
            for (size_t i = 0; i < e.args.size(); i++) {
                if (!value_assignable(instantiated.params[i], arg_types[i], *e.args[i]))
                    throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) + " has type " +
                                                    type_name(arg_types[i]) + ", expected " +
                                                    type_name(instantiated.params[i]));
            }
            e.lhs->text = instance;
            e.lhs->ty = function_type(instantiated);
            return instantiated.ret;
        }

        if (e.args.size() != sig.params.size())
            throw Error(e.pos, "function '" + name + "' expects " +
                                   std::to_string(sig.params.size()) + " arguments");
        for (size_t i = 0; i < e.args.size(); i++) {
            TypePtr expected = sig.params[i];
            if (expected &&
                (expected->kind == Type::Kind::List || expected->kind == Type::Kind::Map) &&
                e.args[i]->kind == Expr::Kind::List &&
                e.args[i]->map_literal == (expected->kind == Type::Kind::Map))
                e.args[i]->ty = expected;
            TypePtr at = e.args[i]->kind == Expr::Kind::Lambda
                             ? check_lambda(*e.args[i], sig.params[i])
                             : check_expr_with(*e.args[i], sig.params[i]);
            if (!value_assignable(sig.params[i], at, *e.args[i]))
                throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) + " has type " +
                                                type_name(at) + ", expected " +
                                                type_name(sig.params[i]));
        }
        e.lhs->ty = function_type(sig);
        return sig.ret;
    }

    void validate_pattern_literals(const Pattern& pat) {
        if (pat.literals.empty())
            return;
        if (pat.literals.size() != pat.binder_types.size())
            throw Error(pat.pos, "malformed pattern literal");
        for (size_t i = 0; i < pat.literals.size(); i++) {
            const PatternLiteral& literal = pat.literals[i];
            if (literal.kind == 0)
                continue;
            TypePtr actual;
            if (literal.kind == 1)
                actual = t_i32();
            else if (literal.kind == 2)
                actual = t_bool();
            else if (literal.kind == 3)
                actual = t_str();
            else
                actual = t_f64();
            TypePtr expected = pat.binder_types[i];
            bool ok = assignable(expected, actual);
            if (!ok && literal.kind == 1 && is_int(expected) &&
                int_constant_fits(literal.integer, expected))
                ok = true;
            if (!ok)
                throw Error(pat.pos, "pattern literal of type " + type_name(actual) +
                                         " cannot match " + type_name(expected));
        }
    }

    void bind_pattern(const TypePtr& s, Pattern& pat) {
        pat.binder_types.clear();
        if (s->kind == Type::Kind::Option) {
            if (pat.ctor == "Some") {
                if (pat.binders.size() != 1)
                    throw Error(pat.pos, "Some expects one binding");
                pat.binder_types.push_back(s->elem);
            } else if (pat.ctor == "None") {
                if (!pat.binders.empty())
                    throw Error(pat.pos, "None takes no bindings");
            } else {
                throw Error(pat.pos, "Option pattern must be Some or None");
            }
            validate_pattern_literals(pat);
            return;
        }
        if (s->kind == Type::Kind::Result) {
            if (pat.ctor == "Success" || pat.ctor == "Error") {
                if (pat.binders.size() != 1)
                    throw Error(pat.pos, pat.ctor + " expects one binding");
                pat.binder_types.push_back(pat.ctor == "Success" ? s->elem : s->err);
            } else {
                throw Error(pat.pos, "Result pattern must be Success or Error");
            }
            validate_pattern_literals(pat);
            return;
        }
        if (s->kind == Type::Kind::Enum) {
            size_t dot = pat.ctor.rfind('.');
            std::string variant = pat.ctor;
            if (dot != std::string::npos) {
                std::string type_part = pat.ctor.substr(0, dot);
                variant = pat.ctor.substr(dot + 1);
                bool matches = type_part == s->name;
                if (!matches && s->name.size() > type_part.size() + 2 &&
                    s->name.compare(s->name.size() - type_part.size() - 2, 2, "::") == 0 &&
                    s->name.substr(s->name.size() - type_part.size()) == type_part)
                    matches = true;
                if (!matches)
                    throw Error(pat.pos,
                                "pattern '" + pat.ctor + "' does not belong to " + type_name(s));
            }
            bool found = false;
            for (auto& v : s->variants)
                if (v.name == variant)
                    found = true;
            if (!found)
                throw Error(pat.pos,
                            "enum '" + type_name(s) + "' has no variant '" + variant + "'");
            if (!pat.binders.empty())
                throw Error(pat.pos, "enum variants take no bindings");
            return;
        }
        const Variant* variant = nullptr;
        size_t dot = pat.ctor.rfind('.');
        std::string variant_name = pat.ctor;
        if (dot != std::string::npos) {
            std::string type_part = pat.ctor.substr(0, dot);
            variant_name = pat.ctor.substr(dot + 1);
            bool matches = type_part == s->name;
            if (!matches && s->base) {
                std::string base_name = s->base->name;
                size_t sep = base_name.rfind("::");
                if (sep != std::string::npos)
                    base_name = base_name.substr(sep + 2);
                matches = type_part == base_name;
            }
            if (!matches && s->name.size() > type_part.size() + 2 &&
                s->name.compare(s->name.size() - type_part.size() - 2, 2, "::") == 0 &&
                s->name.substr(s->name.size() - type_part.size()) == type_part)
                matches = true;
            if (!matches)
                throw Error(pat.pos,
                            "pattern '" + pat.ctor + "' does not belong to " + type_name(s));
        }
        for (auto& v : s->variants)
            if (v.name == variant_name)
                variant = &v;
        if (!variant)
            throw Error(pat.pos, "pattern '" + pat.ctor + "' does not belong to " + type_name(s));
        if (pat.binders.size() != variant->fields.size())
            throw Error(pat.pos, "pattern '" + pat.ctor + "' expects " +
                                     std::to_string(variant->fields.size()) + " bindings");
        for (auto& f : variant->fields)
            pat.binder_types.push_back(f.type);
        validate_pattern_literals(pat);
    }

    void check_match_exhaustive(const TypePtr& subject, const Expr& e) {
        std::unordered_set<std::string> seen;
        bool wildcard = false;
        for (auto& arm : e.arms) {
            if (arm.pat.wildcard) {
                wildcard = true;
                continue;
            }
            std::string name = arm.pat.ctor;
            if (subject->kind == Type::Kind::Enum || subject->kind == Type::Kind::Sum) {
                size_t dot = name.rfind('.');
                if (dot != std::string::npos)
                    name = name.substr(dot + 1);
            }
            seen.insert(name);
        }
        if (wildcard)
            return;

        std::vector<std::string> expected;
        if (subject->kind == Type::Kind::Option) {
            expected = {"Some", "None"};
        } else if (subject->kind == Type::Kind::Result) {
            expected = {"Success", "Error"};
        } else {
            for (auto& variant : subject->variants)
                expected.push_back(variant.name);
        }

        std::string missing;
        for (auto& name : expected) {
            if (seen.count(name))
                continue;
            if (!missing.empty())
                missing += ", ";
            missing += name;
        }
        if (!missing.empty())
            throw Error(e.pos, "match is not exhaustive for " + type_name(subject) +
                                   "; missing pattern(s): " + missing);
    }

    static std::string short_type_name(const TypePtr& t) {
        if (!t)
            return "";
        const std::string& name = t->name;
        size_t pos = name.rfind("::");
        std::string out = pos == std::string::npos ? name : name.substr(pos + 2);
        size_t generic = out.find('<');
        if (generic != std::string::npos)
            out = out.substr(0, generic);
        return out;
    }

    static const Variant* find_variant(const TypePtr& type, const std::string& name) {
        TypePtr t = unrefined(type);
        if (!t || (t->kind != Type::Kind::Sum && t->kind != Type::Kind::Enum))
            return nullptr;
        for (auto& variant : t->variants)
            if (variant.name == name)
                return &variant;
        return nullptr;
    }

    static TypePtr variant_subject(const TypePtr& expected) {
        TypePtr t = unrefined(expected);
        if (t && t->kind == Type::Kind::GenericRef && t->base &&
            t->base->kind == Type::Kind::Sum)
            return instantiate_generic_type(t->base, t->params);
        return t;
    }

    static int variant_index(const TypePtr& type, const Variant* variant) {
        for (size_t i = 0; i < type->variants.size(); i++)
            if (&type->variants[i] == variant)
                return static_cast<int>(i);
        return 0;
    }

    [[noreturn]] void unqualified_variant_error(const Expr& e, const std::string& name) {
        std::vector<std::string> owners;
        auto add_owner = [&](const TypePtr& sum) {
            std::string owner = short_type_name(sum);
            if (owner.empty())
                return;
            for (auto& existing : owners)
                if (existing == owner)
                    return;
            owners.push_back(owner);
        };
        auto concrete = ctors_.find(name);
        if (concrete != ctors_.end())
            for (auto& info : concrete->second)
                add_owner(info.sum);
        auto generic = generic_ctors_.find(name);
        if (generic != generic_ctors_.end())
            for (auto& info : generic->second)
                add_owner(info.tmpl);

        Error err(e.pos, "sum variant '" + name + "' must be qualified");
        if (owners.size() == 1) {
            err.hint("write '." + name +
                     "' when the expected type is known, or '" + owners[0] + "." + name + "'");
        } else if (!owners.empty()) {
            std::string options;
            for (size_t i = 0; i < owners.size(); i++) {
                if (i)
                    options += ", ";
                options += owners[i] + "." + name;
            }
            err.hint("write '." + name +
                     "' when the expected type is known, or one of: " + options);
        } else {
            err.hint("write '." + name +
                     "' when the expected type is known, or qualify it as 'Type." + name + "'");
        }
        throw err;
    }

    TypePtr check_expr_with(Expr& e, TypePtr expected) {
        TypePtr saved = expected_;
        expected_ = std::move(expected);
        TypePtr t = check_expr(e);
        expected_ = std::move(saved);
        return t;
    }

    TypePtr check_variant_value(Expr& e, const TypePtr& expected) {
        TypePtr target = variant_subject(expected);
        if (!target || target->kind == Type::Kind::Unknown ||
            target->kind == Type::Kind::Param) {
            Error err(e.pos, "cannot infer the sum type of variant '." + e.text + "'");
            err.hint("add a type annotation, or write the variant as 'Type." + e.text + "'");
            throw err;
        }
        const Variant* variant = find_variant(target, e.text);
        if (!variant) {
            Error err(e.pos, "'." + e.text + "' is not a variant of " +
                                  short_type_name(target));
            err.hint("write the variant as 'Type." + e.text + "'");
            throw err;
        }
        if (!variant->fields.empty()) {
            throw Error(e.pos, "variant '." + e.text + "' requires " +
                                   std::to_string(variant->fields.size()) + " argument(s)");
        }
        e.ctor_type = target;
        e.ctor_variant = variant;
        e.ctor_index = variant_index(target, variant);
        return target;
    }

    TypePtr check_variant_call(Expr& e, const TypePtr& expected) {
        const std::string& name = e.lhs->text;
        TypePtr target = variant_subject(expected);
        if (!target || target->kind == Type::Kind::Unknown ||
            target->kind == Type::Kind::Param) {
            Error err(e.pos, "cannot infer the sum type of constructor '." + name + "'");
            err.hint("add a type annotation, or write the constructor as 'Type." + name + "'");
            throw err;
        }
        const Variant* variant = find_variant(target, name);
        if (!variant) {
            Error err(e.pos, "'." + name + "' is not a variant of " +
                                  short_type_name(target));
            err.hint("write the constructor as 'Type." + name + "'");
            throw err;
        }
        if (e.args.size() != variant->fields.size())
            throw Error(e.pos, "constructor '." + name + "' expects " +
                                   std::to_string(variant->fields.size()) + " arguments");
        for (size_t i = 0; i < e.args.size(); i++) {
            TypePtr at = check_expr_with(*e.args[i], variant->fields[i].type);
            if (!value_assignable(variant->fields[i].type, at, *e.args[i]))
                throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                " has type " + type_name(at) + ", expected " +
                                                type_name(variant->fields[i].type));
        }
        e.ctor_type = target;
        e.ctor_variant = variant;
        e.ctor_index = variant_index(target, variant);
        return target;
    }

    TypePtr check_qualified_variant(Expr& e, const TypePtr& tmpl, const TypePtr& expected) {
        bool call = e.kind == Expr::Kind::Call;
        const Expr& at = call ? *e.lhs : e;
        const std::string& name = call ? e.lhs->text : e.text;
        TypePtr target = tmpl;
        if (!tmpl->type_params.empty()) {
            TypePtr ex = unrefined(expected);
            if (ex && ex->kind == Type::Kind::Sum && ex->base == tmpl)
                target = ex;
            else if (ex && ex->kind == Type::Kind::GenericRef && ex->base == tmpl)
                target = instantiate_generic_type(ex->base, ex->params);
            else if (!call)
                throw Error(at.pos, "cannot infer type argument(s) for '" +
                                        short_type_name(tmpl) + "." + name +
                                        "'; add a type annotation or use '." + name + "'");
        }
        const Variant* variant = find_variant(target, name);
        if (!variant) {
            throw Error(at.pos, "'" + short_type_name(tmpl) + "." + name + "' is not a variant of " +
                                    short_type_name(tmpl));
        }
        if (call) {
            if (e.args.size() != variant->fields.size())
                throw Error(e.pos, "constructor '" + short_type_name(tmpl) + "." + name +
                                       "' expects " +
                                       std::to_string(variant->fields.size()) + " arguments");
            if (target != tmpl || tmpl->type_params.empty()) {
                for (size_t i = 0; i < e.args.size(); i++) {
                    TypePtr want = variant->fields[i].type;
                    TypePtr atype = check_expr_with(*e.args[i], want);
                    if (!value_assignable(want, atype, *e.args[i]))
                        throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                        " has type " + type_name(atype) +
                                                        ", expected " + type_name(want));
                }
            } else {
                TypeSubst subst;
                std::vector<TypePtr> arg_types(e.args.size());
                std::vector<bool> checked(e.args.size(), false);
                if (!tmpl->type_params.empty()) {
                    // Infer type arguments from fields whose type is a bare
                    // parameter first. This lets later arguments use the
                    // resulting concrete expected type (for example
                    // `Tree.Node(Tree.Leaf, 2, Tree.Leaf)`).
                    for (size_t i = 0; i < e.args.size(); i++) {
                        if (variant->fields[i].type->kind != Type::Kind::Param)
                            continue;
                        arg_types[i] = check_expr(*e.args[i]);
                        checked[i] = true;
                        infer_type(variant->fields[i].type, arg_types[i], subst, e.args[i]->pos);
                    }
                }
                bool missing = false;
                for (auto& param : tmpl->type_params)
                    if (!subst.count(param))
                        missing = true;
                if (missing) {
                    for (size_t i = 0; i < e.args.size(); i++) {
                        if (checked[i])
                            continue;
                        arg_types[i] = check_expr(*e.args[i]);
                        checked[i] = true;
                        infer_type(variant->fields[i].type, arg_types[i], subst,
                                   e.args[i]->pos);
                    }
                }
                if (!tmpl->type_params.empty()) {
                    std::vector<TypePtr> targs;
                    bool unresolved = false;
                    for (auto& param : tmpl->type_params) {
                        auto found = subst.find(param);
                        if (found == subst.end()) {
                            unresolved = true;
                            break;
                        }
                        targs.push_back(found->second);
                    }
                    if (unresolved)
                        throw Error(e.pos, "cannot infer type argument(s) for '" +
                                               short_type_name(tmpl) + "." + name + "'");
                    target = instantiate_generic_type(tmpl, targs);
                    variant = find_variant(target, name);
                    for (size_t i = 0; i < e.args.size(); i++) {
                        if (checked[i])
                            continue;
                        arg_types[i] = check_expr_with(*e.args[i], variant->fields[i].type);
                        checked[i] = true;
                    }
                }
                for (size_t i = 0; i < e.args.size(); i++) {
                    TypePtr want = variant->fields[i].type;
                    if (!value_assignable(want, arg_types[i], *e.args[i]))
                        throw Error(e.args[i]->pos, "argument " + std::to_string(i + 1) +
                                                        " has type " + type_name(arg_types[i]) +
                                                        ", expected " + type_name(want));
                }
            }
            e.ctor_type = target;
            e.ctor_variant = variant;
            e.ctor_index = variant_index(target, variant);
            return target;
        }
        if (!variant->fields.empty())
            throw Error(at.pos, "variant '" + short_type_name(tmpl) + "." + name +
                                    "' requires " + std::to_string(variant->fields.size()) +
                                    " argument(s)");
        e.kind = Expr::Kind::Var;
        e.text = name;
        e.variant_literal = false;
        e.ctor_type = target;
        e.ctor_variant = variant;
        e.ctor_index = variant_index(target, variant);
        return target;
    }

    TypePtr check_expr(Expr& e) {
        TypePtr expected = expected_;
        expected_ = nullptr;
        TypePtr t;
        switch (e.kind) {
        case Expr::Kind::Int:
            if (e.unsigned_literal)
                t = t_u64();
            else if (e.ival >= INT32_MIN && e.ival <= INT32_MAX)
                t = t_i32();
            else
                t = t_i64();
            break;
        case Expr::Kind::Bool:
            t = t_bool();
            break;
        case Expr::Kind::String:
            t = t_str();
            break;
        case Expr::Kind::Float:
            t = t_f64();
            break;
        case Expr::Kind::Var: {
            if (e.variant_literal) {
                t = check_variant_value(e, expected);
                break;
            }
            if (e.text == "None" && !ctors_.count("None") && !generic_ctors_.count("None")) {
                t = t_option(t_unknown("?"));
                break;
            }
            const VarInfo* v = scope_->lookup(e.text);
            if (v) {
                t = v->type;
                break;
            }
            auto g = globals_.find(e.text);
            if (g != globals_.end()) {
                t = g->second;
                break;
            }
            auto f = sigs_.find(e.text);
            if (f != sigs_.end()) {
                Function* fn = functions_by_name_[e.text];
                if (fn && fn->is_extern)
                    throw Error(e.pos,
                                "extern function '" + e.text + "' cannot be used as a value");
                if (fn && !fn->type_params.empty())
                    throw Error(e.pos,
                                "generic function '" + e.text + "' cannot be used as a value");
                t = function_type(f->second);
                break;
            }
            if (ctors_.count(e.text) || generic_ctors_.count(e.text))
                unqualified_variant_error(e, e.text);
            throw Error(e.pos, "undefined variable '" + e.text + "'");
        }
        case Expr::Kind::Unary: {
            TypePtr a = check_expr(*e.lhs);
            if (e.op == "-") {
                if (is_float(a)) {
                    t = t_f64();
                } else if (is_signed_int(a)) {
                    t = is_narrow_int(a) ? t_i32() : unrefined(a);
                } else if (is_unsigned_int(a)) {
                    throw Error(e.pos, "unary '-' requires a signed integer or f64");
                } else {
                    throw Error(e.pos, "unary '-' requires a signed integer or f64");
                }
            } else if (e.op == "~") {
                if (!is_int(a))
                    throw Error(e.pos, "unary '~' requires an integer");
                t = unrefined(a);
            } else {
                if (a->kind != Type::Kind::Bool)
                    throw Error(e.pos, "unary '!' requires bool");
                t = t_bool();
            }
            break;
        }
        case Expr::Kind::Binary: {
            TypePtr a = check_expr(*e.lhs);
            TypePtr b = check_expr(*e.rhs);
            if (e.op == "+" && a->kind == Type::Kind::List && b->kind == Type::Kind::List) {
                if (!same_type(a->elem, b->elem))
                    throw Error(e.pos,
                                "cannot concatenate " + type_name(a) + " and " + type_name(b));
                t = a;
            } else if (e.op == "+" && a->kind == Type::Kind::Str && b->kind == Type::Kind::Str) {
                t = t_str();
            } else if (e.op == "+" || e.op == "-" || e.op == "*" || e.op == "/" || e.op == "%") {
                TypePtr common;
                numeric_pair(a, b, common, e.pos);
                if (common) {
                    if (e.op == "%")
                        throw Error(e.pos, "remainder requires integers");
                    t = common;
                } else {
                    t = unify_int(a, b, e.pos);
                }
                e.operand_type = t;
            } else if (e.op == "<" || e.op == "<=" || e.op == ">" || e.op == ">=") {
                TypePtr common;
                numeric_pair(a, b, common, e.pos);
                if (!common)
                    common = unify_int(a, b, e.pos);
                e.operand_type = common;
                t = t_bool();
            } else if (e.op == "==" || e.op == "!=") {
                if (is_int(a) && is_int(b)) {
                    e.operand_type = unify_int(a, b, e.pos);
                } else if ((is_float(a) || is_int(a)) && (is_float(b) || is_int(b))) {
                    TypePtr common;
                    numeric_pair(a, b, common, e.pos);
                    e.operand_type = common;
                } else if (!(a->kind == Type::Kind::Bool && b->kind == Type::Kind::Bool) &&
                           !(a->kind == Type::Kind::Str && b->kind == Type::Kind::Str) &&
                           !(a->kind == Type::Kind::Ptr && b->kind == Type::Kind::Ptr) &&
                           !(a->kind == Type::Kind::CStr && b->kind == Type::Kind::CStr) &&
                           !(a->kind == Type::Kind::Enum && b->kind == Type::Kind::Enum &&
                             same_type(a, b)) &&
                           !(is_rune(a) && is_rune(b))) {
                    throw Error(e.pos, "operands are not comparable");
                }
                t = t_bool();
            } else if (e.op == "&" || e.op == "|" || e.op == "^") {
                t = unify_int(a, b, e.pos);
                e.operand_type = t;
            } else if (e.op == "<<" || e.op == ">>") {
                if (!is_int(a) || !is_int(b))
                    throw Error(e.pos, "shift operands must be integers");
                if (is_narrow_int(a))
                    t = is_signed_int(a) ? t_i32() : t_u32();
                else
                    t = unrefined(a);
                e.operand_type = t;
            } else if (e.op == "&&" || e.op == "||") {
                if (a->kind != Type::Kind::Bool || b->kind != Type::Kind::Bool)
                    throw Error(e.pos, "logical operands must be bool");
                t = t_bool();
            } else {
                throw Error(e.pos, "unknown operator '" + e.op + "'");
            }
            break;
        }
        case Expr::Kind::Call:
            t = check_call(e, expected);
            break;
        case Expr::Kind::Is: {
            TypePtr s = check_expr(*e.lhs);
            auto rit = types_.find(e.pattern.ctor);
            if (rit != types_.end() && rit->second->refinement) {
                TypePtr rt = rit->second;
                if (!same_underlying(rt, s))
                    throw Error(e.pos, "cannot test " + type_name(s) + " as " + type_name(rt));
                if (e.pattern.binders.size() > 1)
                    throw Error(e.pattern.pos, "refinement pattern '" + e.pattern.ctor +
                                                   "' takes at most one binding");
                e.pattern.binder_types.clear();
                if (!e.pattern.binders.empty())
                    e.pattern.binder_types.push_back(rt);
                t = t_bool();
                break;
            }
            if (s->kind != Type::Kind::Sum && s->kind != Type::Kind::Enum &&
                s->kind != Type::Kind::Option && s->kind != Type::Kind::Result)
                throw Error(e.pos, "is requires a sum, enum, Option, or Result value, got " +
                                       type_name(s));
            bind_pattern(s, e.pattern);
            t = t_bool();
            break;
        }
        case Expr::Kind::Try: {
            if (defer_depth_ > 0)
                throw Error(e.pos, "'?' is not allowed inside a defer body");
            if (e.lhs->kind == Expr::Kind::RecordLit) {
                e.lhs->checked_construction = true;
                TypePtr inner = check_expr(*e.lhs);
                if (!record_lit_needs_check(*e.lhs)) {
                    warn(e.pos, "redundant '?' check: construction can be verified at "
                                "compile time");
                    t = inner;
                    break;
                }
                e.lhs->needs_runtime_check = !all_provably_constant_args(*e.lhs);
                if (e.lhs->needs_runtime_check) {
                    if (current_ret_->kind != Type::Kind::Result)
                        throw Error(e.pos, "checked construction requires the enclosing "
                                           "function to return Result[_, str]");
                    if (!same_type(current_ret_->err, t_str()))
                        throw Error(e.pos, "checked construction requires the enclosing "
                                           "function to return Result[_, str]");
                }
                t = inner;
                break;
            }
            TypePtr inner = check_expr(*e.lhs);
            if (inner->kind != Type::Kind::Result)
                throw Error(e.pos, "'?' requires a Result value");
            if (current_ret_->kind != Type::Kind::Result)
                throw Error(e.pos, "'?' requires the enclosing function to return Result");
            if (!same_type(inner->err, current_ret_->err))
                throw Error(e.pos, "'?' error type " + type_name(inner->err) +
                                       " does not match function error type " +
                                       type_name(current_ret_->err));
            t = inner->elem;
            break;
        }
        case Expr::Kind::Interp: {
            for (auto& part : e.interp) {
                if (!part.expr)
                    continue;
                part.type = check_expr(*part.expr);
                validate_format_spec(part.type, part.spec, part.expr->pos);
            }
            t = t_str();
            break;
        }
        case Expr::Kind::Cast: {
            if (!e.ty)
                throw Error(e.pos, "cast requires a target type");
            if (e.ty->kind == Type::Kind::Unknown)
                throw Error(e.pos, "unknown type '" + e.ty->name + "'");
            if (e.ty->kind == Type::Kind::Void)
                throw Error(e.pos, "cannot cast to void");
            if (e.ty->refinement)
                throw Error(e.pos, "cannot cast to refinement type '" + type_name(e.ty) +
                                       "'; use checked construction '?'");
            TypePtr src = check_expr(*e.lhs);
            if (src->kind == Type::Kind::Str || e.ty->kind == Type::Kind::Str)
                throw Error(e.pos, "cannot cast between str and " +
                                       type_name(src->kind == Type::Kind::Str ? e.ty : src) +
                                       ": strings are managed values");
            if (!is_int(src) && !is_float(src))
                throw Error(e.pos, "cast requires numeric source, got " + type_name(src));
            if (!is_int(e.ty) && !is_float(e.ty))
                throw Error(e.pos, "cast requires numeric target, got " + type_name(e.ty));
            bool trunc = e.op == "trunc";
            if (trunc && (!is_int(src) || !is_int(e.ty)))
                throw Error(e.pos, "trunc requires integer source and target");
            if (trunc && int_rank(e.ty) >= int_rank(src))
                throw Error(e.pos, "trunc target " + type_name(e.ty) + " must be narrower than " +
                                       type_name(src) + "; use cast for widening");
            if (!trunc && is_int(src) && is_int(e.ty) && int_rank(e.ty) < int_rank(src))
                throw Error(e.pos, "narrowing cast from " + type_name(src) + " to " +
                                       type_name(e.ty) + " requires trunc");
            t = e.ty;
            break;
        }
        case Expr::Kind::Embed: {
            if (!e.ty || e.ty->kind == Type::Kind::Unknown) {
                e.ty = text_embed_path(e.text) ? t_str() : t_bytes();
            }
            if (e.ty->kind != Type::Kind::Str && e.ty->kind != Type::Kind::Bytes)
                throw Error(e.pos, "embed target must be str or bytes, got " + type_name(e.ty));
            if (!e.embed_loaded) {
                std::ifstream in(e.text, std::ios::binary);
                if (!in)
                    throw Error(e.pos, "cannot read embedded file '" + e.text + "'");
                std::ostringstream ss;
                ss << in.rdbuf();
                if (!in.good() && !in.eof())
                    throw Error(e.pos, "cannot read embedded file '" + e.text + "'");
                e.embedded = ss.str();
                e.embed_loaded = true;
            }
            if (e.ty->kind == Type::Kind::Str) {
                if (e.embedded.find('\0') != std::string::npos)
                    throw Error(e.pos, "embedded str file contains a NUL byte; embed it as bytes");
                if (!valid_utf8(e.embedded))
                    throw Error(e.pos, "embedded str file is not valid UTF-8; embed it as bytes");
            }
            t = e.ty;
            break;
        }
        case Expr::Kind::Lambda:
            t = check_lambda(e, nullptr);
            break;
        case Expr::Kind::If: {
            TypePtr c = check_expr(*e.cond);
            if (c->kind != Type::Kind::Bool)
                throw Error(e.pos, "if condition must be bool");
            TypePtr a;
            if (e.cond->kind == Expr::Kind::Is) {
                scope_->push();
                for (size_t i = 0; i < e.cond->pattern.binders.size(); i++)
                    if (e.cond->pattern.binders[i] != "_")
                        scope_->declare(e.cond->pattern.binders[i], e.cond->pattern.binder_types[i],
                                        true, e.cond->pattern.pos);
                a = e.then_e->kind == Expr::Kind::Block
                        ? check_block_expected(*e.then_e->block, expected)
                        : check_expr_with(*e.then_e, expected);
                scope_->pop();
            } else {
                a = e.then_e->kind == Expr::Kind::Block
                        ? check_block_expected(*e.then_e->block, expected)
                        : check_expr_with(*e.then_e, expected);
            }
            TypePtr b = t_void();
            if (e.else_e) {
                b = e.else_e->kind == Expr::Kind::Block
                        ? check_block_expected(*e.else_e->block, expected)
                        : check_expr_with(*e.else_e, expected);
            }
            if (!e.else_e) {
                t = t_void();
            } else if (a->kind == Type::Kind::Void && b->kind == Type::Kind::Void) {
                t = t_void();
            } else if (a->kind == Type::Kind::Void || b->kind == Type::Kind::Void) {
                throw Error(e.pos, "both branches of an if expression must produce "
                                   "a value");
            } else if (assignable(a, b)) {
                t = merge_unknown(a, b);
            } else if (assignable(b, a)) {
                t = merge_unknown(b, a);
            } else {
                throw Error(e.pos, "if branches have incompatible types " + type_name(a) + " and " +
                                       type_name(b));
            }
            break;
        }
        case Expr::Kind::Match: {
            TypePtr s = check_expr(*e.lhs);
            if (s->kind != Type::Kind::Sum && s->kind != Type::Kind::Enum &&
                s->kind != Type::Kind::Option && s->kind != Type::Kind::Result)
                throw Error(e.pos, "match requires a sum, enum, Option, or Result type");
            if (e.arms.empty())
                throw Error(e.pos, "match requires at least one arm");
            TypePtr result = t_void();
            bool have_result = false;
            for (auto& arm : e.arms) {
                scope_->push();
                if (!arm.pat.wildcard) {
                    bind_pattern(s, arm.pat);
                    for (size_t i = 0; i < arm.pat.binders.size(); i++)
                        if (arm.pat.binders[i] != "_")
                            scope_->declare(arm.pat.binders[i], arm.pat.binder_types[i], true,
                                            arm.pat.pos);
                }
                TypePtr bt = arm.body->kind == Expr::Kind::Block
                                 ? check_block_expected(*arm.body->block, expected)
                                 : check_expr_with(*arm.body, expected);
                scope_->pop();
                if (!have_result) {
                    result = bt;
                    have_result = true;
                } else if (result->kind == Type::Kind::Void && bt->kind == Type::Kind::Void) {
                    /* still void */
                } else if (result->kind == Type::Kind::Void || bt->kind == Type::Kind::Void) {
                    throw Error(arm.body->pos, "all match arms must produce a value or none may");
                } else if (assignable(result, bt)) {
                    result = merge_unknown(result, bt);
                } else if (assignable(bt, result)) {
                    result = merge_unknown(bt, result);
                } else {
                    throw Error(arm.body->pos, "match arms have incompatible types " +
                                                   type_name(result) + " and " + type_name(bt));
                }
            }
            check_match_exhaustive(s, e);
            t = result;
            break;
        }
        case Expr::Kind::Block:
            t = check_block_expected(*e.block, expected);
            break;
        case Expr::Kind::List: {
            TypePtr literal_expected = e.ty ? e.ty : expected;
            if (e.map_literal) {
                if (e.args.empty()) {
                    if (literal_expected && literal_expected->kind == Type::Kind::Map) {
                        t = literal_expected;
                        break;
                    }
                    throw Error(e.pos, "cannot infer the key and value types of an empty map");
                }
                if (e.args.size() % 2 != 0)
                    throw Error(e.pos, "map literal requires key:value pairs");
                TypePtr expected_key =
                    literal_expected && literal_expected->kind == Type::Kind::Map
                        ? literal_expected->key
                        : nullptr;
                TypePtr expected_value =
                    literal_expected && literal_expected->kind == Type::Kind::Map
                        ? literal_expected->value
                        : nullptr;
                auto prepare = [&](Expr& arg, const TypePtr& expected) {
                    if (expected &&
                        (expected->kind == Type::Kind::List || expected->kind == Type::Kind::Map) &&
                        arg.kind == Expr::Kind::List && arg.args.empty() &&
                        arg.map_literal == (expected->kind == Type::Kind::Map))
                        arg.ty = expected;
                };
                prepare(*e.args[0], expected_key);
                prepare(*e.args[1], expected_value);
                TypePtr key = check_expr_with(*e.args[0], expected_key);
                TypePtr value = check_expr_with(*e.args[1], expected_value);
                for (size_t i = 2; i + 1 < e.args.size(); i += 2) {
                    prepare(*e.args[i], expected_key);
                    prepare(*e.args[i + 1], expected_value);
                    TypePtr next_key = check_expr_with(*e.args[i], expected_key);
                    TypePtr next_value = check_expr_with(*e.args[i + 1], expected_value);
                    if (is_int(key) && is_int(next_key)) {
                        if (key->kind == Type::Kind::I64 || next_key->kind == Type::Kind::I64)
                            key = t_i64();
                        else if (key->kind == Type::Kind::I32 || next_key->kind == Type::Kind::I32)
                            key = t_i32();
                        else if (int_rank(next_key) > int_rank(key))
                            key = next_key;
                    } else if (assignable(key, next_key)) {
                        /* keep key */
                    } else if (assignable(next_key, key)) {
                        key = next_key;
                    } else {
                        throw Error(e.args[i]->pos, "map keys have incompatible types " +
                                                        type_name(key) + " and " +
                                                        type_name(next_key));
                    }
                    if (is_int(value) && is_int(next_value)) {
                        if (value->kind == Type::Kind::I64 || next_value->kind == Type::Kind::I64)
                            value = t_i64();
                        else if (value->kind == Type::Kind::I32 ||
                                 next_value->kind == Type::Kind::I32)
                            value = t_i32();
                        else if (int_rank(next_value) > int_rank(value))
                            value = next_value;
                    } else if (assignable(value, next_value)) {
                        /* keep value */
                    } else if (assignable(next_value, value)) {
                        value = next_value;
                    } else {
                        throw Error(e.args[i + 1]->pos, "map values have incompatible types " +
                                                            type_name(value) + " and " +
                                                            type_name(next_value));
                    }
                }
                if (!hashable_key(key))
                    throw Error(e.pos,
                                "map keys must be scalar, str, or enum, got " + type_name(key));
                if (value->kind == Type::Kind::ExternRecord)
                    throw Error(e.pos, "extern values are not allowed inside maps");
                t = t_map(std::move(key), std::move(value));
                break;
            }
            if (e.args.empty()) {
                if (literal_expected && literal_expected->kind == Type::Kind::List) {
                    t = literal_expected;
                    break;
                }
                throw Error(e.pos, "cannot infer the element type of an empty list");
            }
            TypePtr element_expected =
                literal_expected && literal_expected->kind == Type::Kind::List
                    ? literal_expected->elem
                    : nullptr;
            TypePtr elem = check_expr_with(*e.args[0], element_expected);
            for (size_t i = 1; i < e.args.size(); i++) {
                TypePtr bt = check_expr_with(*e.args[i], element_expected);
                if (is_int(elem) && is_int(bt)) {
                    if (elem->kind == Type::Kind::I64 || bt->kind == Type::Kind::I64)
                        elem = t_i64();
                    else if (elem->kind == Type::Kind::I32 || bt->kind == Type::Kind::I32)
                        elem = t_i32();
                    else if (int_rank(bt) > int_rank(elem))
                        elem = bt;
                } else if (assignable(elem, bt)) {
                    /* keep elem */
                } else if (assignable(bt, elem)) {
                    elem = bt;
                } else {
                    throw Error(e.args[i]->pos, "list elements have incompatible types " +
                                                    type_name(elem) + " and " + type_name(bt));
                }
            }
            if (elem->kind == Type::Kind::ExternRecord)
                throw Error(e.pos, "extern values are not allowed inside lists");
            t = t_list(elem);
            break;
        }
        case Expr::Kind::RecordLit: {
            TypePtr rt = e.lit_type;
            if (rt && rt->kind == Type::Kind::GenericRef) {
                if (rt->base && !contains_type_param(rt))
                    rt = instantiate_generic_type(rt->base, rt->params);
                else
                    throw Error(e.pos, "unresolved generic record type '" + type_name(rt) + "'");
            }
            if (!rt) {
                auto it = types_.find(e.text);
                if (it == types_.end())
                    throw Error(e.pos, "unknown record type '" + e.text + "'");
                rt = it->second;
            }
            if (!rt->type_params.empty())
                throw Error(e.pos, "generic type '" + rt->name + "' requires type arguments");
            if (rt->refinement) {
                if (e.args.size() != 1)
                    throw Error(e.pos, "refinement type '" + type_name(rt) +
                                           "' expects exactly one value");
                TypePtr at = check_expr(*e.args[0]);
                bool ok = value_assignable(rt, at, *e.args[0]);
                if (!ok && e.checked_construction && same_underlying(rt, at))
                    ok = true;
                if (!ok)
                    throw Error(e.args[0]->pos, "cannot construct " + type_name(rt) + " from " +
                                                    type_name(at) +
                                                    "; use checked construction '?'");
                e.names.clear();
                e.text = rt->name;
                t = rt;
                break;
            }
            if (rt->kind != Type::Kind::Record && rt->kind != Type::Kind::ExternRecord)
                throw Error(e.pos, "unknown record type '" + type_name(rt) + "'");
            e.text = rt->name;
            std::unordered_set<std::string> seen;
            for (size_t i = 0; i < e.args.size(); i++) {
                const Field* field = nullptr;
                for (auto& f : rt->fields)
                    if (f.name == e.names[i])
                        field = &f;
                if (!field)
                    throw Error(e.args[i]->pos,
                                "record '" + e.text + "' has no field '" + e.names[i] + "'");
                check_field_write(rt, *field, e.args[i]->pos);
                if (field->type &&
                    (field->type->kind == Type::Kind::List ||
                     field->type->kind == Type::Kind::Map) &&
                    e.args[i]->kind == Expr::Kind::List &&
                    e.args[i]->map_literal == (field->type->kind == Type::Kind::Map))
                    e.args[i]->ty = field->type;
                TypePtr at = check_expr_with(*e.args[i], field->type);
                if (!seen.insert(e.names[i]).second)
                    throw Error(e.args[i]->pos, "duplicate field '" + e.names[i] + "'");
                bool ok = value_assignable(field->type, at, *e.args[i]);
                if (!ok && e.checked_construction && same_underlying(field->type, at))
                    ok = true;
                if (!ok)
                    throw Error(e.args[i]->pos, "cannot initialise field '" + e.names[i] +
                                                    "' of type " + type_name(field->type) +
                                                    " with " + type_name(at) +
                                                    "; use checked construction '?'");
            }
            for (auto& f : rt->fields)
                if (!seen.count(f.name))
                    throw Error(e.pos, "missing field '" + f.name + "' in record literal");
            t = rt;
            break;
        }
        case Expr::Kind::Field: {
            if (e.lhs->kind == Expr::Kind::Var && !scope_->lookup(e.lhs->text)) {
                auto it = types_.find(e.lhs->text);
                if (it != types_.end() && it->second->kind == Type::Kind::Enum) {
                    TypePtr et = it->second;
                    bool found = false;
                    for (auto& v : et->variants)
                        if (v.name == e.text)
                            found = true;
                    if (!found)
                        throw Error(e.pos,
                                    "enum '" + et->name + "' has no variant '" + e.text + "'");
                    e.lhs->ty = et;
                    t = et;
                    break;
                }
                if (it != types_.end() && it->second->kind == Type::Kind::Sum) {
                    e.lhs->ty = it->second;
                    t = check_qualified_variant(e, it->second, expected);
                    break;
                }
            }
            TypePtr base = check_expr(*e.lhs);
            if (base->kind == Type::Kind::List && e.text == "len") {
                t = t_i32();
                break;
            }
            if (base->kind == Type::Kind::List && e.text == "capacity") {
                t = t_i32();
                break;
            }
            if (base->kind == Type::Kind::Map && e.text == "len") {
                t = t_i32();
                break;
            }
            if ((base->kind == Type::Kind::Str || base->kind == Type::Kind::Bytes) &&
                e.text == "len") {
                t = t_u64();
                break;
            }
            if (base->kind == Type::Kind::Str || base->kind == Type::Kind::Bytes)
                throw Error(e.pos, "field access requires a record");
            if (base->kind != Type::Kind::Record && base->kind != Type::Kind::ExternRecord)
                throw Error(e.pos, "field access requires a record");
            const Field* field = nullptr;
            for (auto& f : base->fields)
                if (f.name == e.text)
                    field = &f;
            if (!field)
                throw Error(e.pos,
                            "record '" + type_name(base) + "' has no field '" + e.text + "'");
            t = field->type;
            break;
        }
        case Expr::Kind::Index: {
            TypePtr base = check_expr(*e.lhs);
            TypePtr idx = check_expr(*e.rhs);
            if (base->kind == Type::Kind::Map) {
                if (!value_assignable(base->key, idx, *e.rhs))
                    throw Error(e.rhs->pos, "map key has type " + type_name(idx) + ", expected " +
                                                type_name(base->key));
                t = base->value;
                break;
            }
            if (!is_int(idx))
                throw Error(e.rhs->pos, "list index must be an integer");
            if (base->kind == Type::Kind::List) {
                t = base->elem;
            } else if (base->kind == Type::Kind::Str || base->kind == Type::Kind::Bytes) {
                t = t_u8();
            } else {
                throw Error(e.pos, "indexing requires a list, map, str, or bytes");
            }
            break;
        }
        case Expr::Kind::Assign:
            throw Error(e.pos, "assignment is only valid as a statement");
        }
        e.ty = t;
        return t;
    }
};

} // namespace

ExprPtr clone_expr(const Expr& src) {
    return clone_expr(src, {});
}

namespace {

bool substitute_expr_walk(Expr& e,
                          const std::unordered_map<std::string, const Expr*>& subs) {
    if (e.kind == Expr::Kind::Var && subs.count(e.text)) {
        ExprPtr replacement = clone_expr(*subs.at(e.text));
        e = std::move(*replacement);
        return true;
    }
    switch (e.kind) {
    case Expr::Kind::Field:
    case Expr::Kind::Unary:
    case Expr::Kind::Cast:
    case Expr::Kind::Is:
    case Expr::Kind::Try:
        return !e.lhs || substitute_expr_walk(*e.lhs, subs);
    case Expr::Kind::Binary:
    case Expr::Kind::Index:
        return (!e.lhs || substitute_expr_walk(*e.lhs, subs)) &&
               (!e.rhs || substitute_expr_walk(*e.rhs, subs));
    case Expr::Kind::Call:
        if (e.lhs && !substitute_expr_walk(*e.lhs, subs))
            return false;
        for (auto& arg : e.args)
            if (arg && !substitute_expr_walk(*arg, subs))
                return false;
        return true;
    case Expr::Kind::RecordLit:
    case Expr::Kind::List:
        for (auto& arg : e.args)
            if (arg && !substitute_expr_walk(*arg, subs))
                return false;
        return true;
    case Expr::Kind::If:
        return (!e.cond || substitute_expr_walk(*e.cond, subs)) &&
               (!e.then_e || substitute_expr_walk(*e.then_e, subs)) &&
               (!e.else_e || substitute_expr_walk(*e.else_e, subs));
    case Expr::Kind::Match:
        if (e.lhs && !substitute_expr_walk(*e.lhs, subs))
            return false;
        for (auto& arm : e.arms)
            if (arm.body && !substitute_expr_walk(*arm.body, subs))
                return false;
        return true;
    case Expr::Kind::Interp:
        for (auto& part : e.interp)
            if (part.expr && !substitute_expr_walk(*part.expr, subs))
                return false;
        return true;
    case Expr::Kind::Block:
        if (e.block) {
            for (auto& stmt : e.block->stmts) {
                if (!stmt)
                    continue;
                if (stmt->expr && !substitute_expr_walk(*stmt->expr, subs))
                    return false;
                if (stmt->rhs && !substitute_expr_walk(*stmt->rhs, subs))
                    return false;
                if (stmt->cond && !substitute_expr_walk(*stmt->cond, subs))
                    return false;
                if (stmt->lo && !substitute_expr_walk(*stmt->lo, subs))
                    return false;
                if (stmt->hi && !substitute_expr_walk(*stmt->hi, subs))
                    return false;
                for (auto& inv : stmt->invariants)
                    if (inv && !substitute_expr_walk(*inv, subs))
                        return false;
                if (stmt->block) {
                    auto block_expr = std::make_unique<Expr>();
                    block_expr->kind = Expr::Kind::Block;
                    block_expr->block = std::move(stmt->block);
                    if (!substitute_expr_walk(*block_expr, subs))
                        return false;
                    stmt->block = std::move(block_expr->block);
                }
            }
        }
        return true;
    case Expr::Kind::Lambda:
        return false;
    default:
        return true;
    }
}

} // namespace

ExprPtr substitute_expr(const Expr& src,
                        const std::unordered_map<std::string, const Expr*>& subs) {
    ExprPtr e = clone_expr(src);
    if (!substitute_expr_walk(*e, subs))
        return nullptr;
    return e;
}

void check_program(Program& program) {
    Checker c(program);
    c.run();
    fold_program(program);
    verify_program(program);
}

} // namespace haze
