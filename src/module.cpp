#include "haze.h"

#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace haze {

namespace {

namespace fs = std::filesystem;

fs::path g_stdlib_root;
fs::path g_project_root;

std::string read_source(const fs::path& path,
                        const std::unordered_map<std::string, std::string>* overrides) {
    if (overrides) {
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(path, ec);
        if (ec)
            resolved = path;
        auto it = overrides->find(resolved.generic_string());
        if (it != overrides->end())
            return it->second;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw Error(Pos{}, "cannot read module '" + path.string() + "'");
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct ModuleCtx {
    std::string name;
    fs::path path;
    bool entry = false;
    Program program;

    std::unordered_map<std::string, std::string> function_names;
    std::unordered_map<std::string, std::string> global_names;
    std::unordered_map<std::string, std::string> contract_names;
    std::unordered_map<std::string, std::string> trait_names;
    std::unordered_map<std::string, std::string> type_names;
    std::unordered_map<std::string, TypePtr> type_objects;

    std::unordered_map<std::string, bool> function_pub;
    std::unordered_map<std::string, bool> global_pub;
    std::unordered_map<std::string, bool> contract_pub;
    std::unordered_map<std::string, bool> trait_pub;
    std::unordered_map<std::string, bool> type_pub;
};

std::string qualify(const std::string& module, const std::string& name) {
    return module + "::" + name;
}

class Resolver {
public:
    Resolver(std::unordered_map<std::string, ModuleCtx*>& modules, ModuleCtx& current,
             const fs::path& embed_root)
        : modules_(modules), current_(current), embed_root_(embed_root) {
        for (auto& use : current_.program.uses) {
            if (use.names.empty()) {
                wildcards_.push_back(use.module);
            } else {
                for (auto& name : use.names)
                    explicit_.emplace(name, use.module);
            }
        }
    }

    void run() {
        for (auto& t : current_.program.types) {
            for (auto& f : t->fields)
                f.type = resolve_type(f.type, f.pos);
            for (auto& v : t->variants)
                for (auto& f : v.fields)
                    f.type = resolve_type(f.type, f.pos);
        }

        for (auto& trait : current_.program.traits) {
            for (auto& base : trait->bases) {
                base.name = resolve_trait_name(base.name, base.pos);
                for (auto& arg : base.args)
                    arg = resolve_type(arg, base.pos);
            }
            for (auto& method : trait->methods) {
                push();
                for (auto& p : method.params) {
                    p.type = resolve_type(p.type, p.pos);
                    declare(p.name);
                }
                method.ret = resolve_type(method.ret, method.pos);
                for (auto& c : method.contracts) {
                    if (!c.name.empty())
                        c.name = resolve_contract_name(c.name, c.pos);
                    for (auto& a : c.args)
                        resolve_expr(*a);
                    if (!c.expr)
                        continue;
                    if (c.kind == Contract::Kind::Post && !c.result_name.empty())
                        declare(c.result_name);
                    resolve_expr(*c.expr);
                }
                if (method.arrow)
                    resolve_expr(*method.arrow);
                if (method.body)
                    resolve_block(*method.body);
                pop();
            }
        }

        for (auto& impl : current_.program.impls) {
            impl->target = resolve_type(impl->target, impl->pos);
            impl->trait_name = resolve_trait_name(impl->trait_name, impl->pos);
            for (auto& arg : impl->trait_args)
                arg = resolve_type(arg, impl->pos);
            for (auto& fn : impl->methods) {
                push();
                for (auto& p : fn->params) {
                    p.type = resolve_type(p.type, p.pos);
                    declare(p.name);
                }
                fn->ret = resolve_type(fn->ret, fn->pos);
                for (auto& c : fn->contracts) {
                    if (!c.name.empty())
                        c.name = resolve_contract_name(c.name, c.pos);
                    for (auto& a : c.args)
                        resolve_expr(*a);
                    if (!c.expr)
                        continue;
                    if (c.kind == Contract::Kind::Post && !c.result_name.empty())
                        declare(c.result_name);
                    resolve_expr(*c.expr);
                }
                if (fn->arrow)
                    resolve_expr(*fn->arrow);
                if (fn->body)
                    resolve_block(*fn->body);
                pop();
            }
        }

        for (auto& g : current_.program.globals) {
            if (g.type)
                g.type = resolve_type(g.type, g.pos);
            if (g.expr)
                resolve_expr(*g.expr);
        }

        for (auto& c : current_.program.contracts) {
            push();
            for (auto& p : c->params) {
                p.type = resolve_type(p.type, p.pos);
                declare(p.name);
            }
            for (auto& base : c->bases) {
                base.name = resolve_contract_name(base.name, base.pos);
                for (auto& a : base.args)
                    resolve_expr(*a);
            }
            for (auto& clause : c->clauses) {
                if (!clause.result_name.empty())
                    declare(clause.result_name);
                if (clause.expr)
                    resolve_expr(*clause.expr);
            }
            pop();
        }

        for (auto& fn : current_.program.functions) {
            push();
            for (auto& p : fn->params) {
                p.type = resolve_type(p.type, p.pos);
                declare(p.name);
            }
            fn->ret = resolve_type(fn->ret, fn->pos);
            for (auto& entry : fn->type_bounds) {
                for (auto& bound : entry.second) {
                    bound.name = resolve_trait_name(bound.name, bound.pos);
                    for (auto& arg : bound.args)
                        arg = resolve_type(arg, bound.pos);
                }
            }
            for (auto& c : fn->contracts) {
                if (!c.name.empty())
                    c.name = resolve_contract_name(c.name, c.pos);
                for (auto& a : c.args)
                    resolve_expr(*a);
                if (!c.expr)
                    continue;
                if (c.kind == Contract::Kind::Post && !c.result_name.empty())
                    declare(c.result_name);
                resolve_expr(*c.expr);
            }
            if (fn->arrow)
                resolve_expr(*fn->arrow);
            if (fn->body)
                resolve_block(*fn->body);
            pop();
        }

        for (auto& test : current_.program.tests) {
            push();
            resolve_block(*test->body);
            pop();
        }
    }

private:
    std::unordered_map<std::string, ModuleCtx*>& modules_;
    ModuleCtx& current_;
    fs::path embed_root_;
    std::vector<std::unordered_set<std::string>> scopes_;
    std::unordered_map<std::string, std::string> explicit_;
    std::vector<std::string> wildcards_;

    void push() {
        scopes_.emplace_back();
    }
    void pop() {
        scopes_.pop_back();
    }
    void declare(const std::string& name) {
        scopes_.back().insert(name);
    }
    bool local(const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it)
            if (it->count(name))
                return true;
        return false;
    }

    static bool reserved_builtin(const std::string& name) {
        return name == "print" || name == "hash";
    }

    static bool split_qualified(const std::string& name, std::string& module, std::string& symbol) {
        auto pos = name.find("::");
        if (pos == std::string::npos)
            return false;
        module = name.substr(0, pos);
        symbol = name.substr(pos + 2);
        return true;
    }

    ModuleCtx* find_module(const std::string& name, Pos p) {
        auto it = modules_.find(name);
        if (it == modules_.end())
            throw Error(p, "unknown module '" + name + "'");
        return it->second;
    }

    static bool value_in(ModuleCtx& module, const std::string& name, std::string& canonical,
                         bool& pub) {
        auto f = module.function_names.find(name);
        if (f != module.function_names.end()) {
            canonical = f->second;
            pub = module.function_pub[name];
            return true;
        }
        auto g = module.global_names.find(name);
        if (g != module.global_names.end()) {
            canonical = g->second;
            pub = module.global_pub[name];
            return true;
        }
        return false;
    }

    static bool type_in(ModuleCtx& module, const std::string& name, std::string& canonical,
                        bool& pub) {
        auto t = module.type_names.find(name);
        if (t == module.type_names.end())
            return false;
        canonical = t->second;
        pub = module.type_pub[name];
        return true;
    }

    static bool contract_in(ModuleCtx& module, const std::string& name, std::string& canonical,
                            bool& pub) {
        auto c = module.contract_names.find(name);
        if (c == module.contract_names.end())
            return false;
        canonical = c->second;
        pub = module.contract_pub[name];
        return true;
    }

    static bool trait_in(ModuleCtx& module, const std::string& name, std::string& canonical,
                         bool& pub) {
        auto t = module.trait_names.find(name);
        if (t == module.trait_names.end())
            return false;
        canonical = t->second;
        pub = module.trait_pub[name];
        return true;
    }

    std::string resolve_value_in(ModuleCtx& module, const std::string& name, bool own, Pos p) {
        std::string canonical;
        bool pub = false;
        if (!value_in(module, name, canonical, pub))
            return {};
        if (!own && !pub)
            throw Error(p, "'" + name + "' is private to module '" + module.name + "'");
        return canonical;
    }

    // Method-call targets keep their unqualified spelling so built-in methods
    // such as `map.get` still resolve, but remember the imported free function
    // they would have referred to.  Semantic analysis falls back to it only
    // after all built-in and impl method lookups have failed.
    std::string resolve_method_import(const std::string& name, Pos p) {
        if (local(name))
            return {};

        std::string own = resolve_value_in(current_, name, true, p);
        if (!own.empty())
            return own;

        auto e = explicit_.find(name);
        if (e != explicit_.end()) {
            ModuleCtx* mod = find_module(e->second, p);
            std::string canonical;
            bool pub = false;
            if (value_in(*mod, name, canonical, pub) && pub)
                return canonical;
            return {};
        }

        for (auto& mod_name : wildcards_) {
            ModuleCtx* mod = find_module(mod_name, p);
            std::string canonical;
            bool pub = false;
            if (value_in(*mod, name, canonical, pub) && pub)
                return canonical;
        }
        return {};
    }

    std::string resolve_value_name(const std::string& name, Pos p) {
        if (local(name))
            return name;

        if (name.rfind("str::", 0) == 0 || name.rfind("bytes::", 0) == 0 ||
            name.rfind("rune::", 0) == 0 || name.rfind("cstr::", 0) == 0 ||
            name.rfind("ptr::", 0) == 0 || name.rfind("immix::", 0) == 0)
            return name;

        std::string module;
        std::string symbol;
        if (split_qualified(name, module, symbol)) {
            std::string found = resolve_value_in(*find_module(module, p), symbol, false, p);
            if (found.empty())
                throw Error(p, "unknown name '" + symbol + "' in module '" + module + "'");
            return found;
        }

        auto own = resolve_value_in(current_, name, true, p);
        if (!own.empty())
            return own;

        auto e = explicit_.find(name);
        if (e != explicit_.end()) {
            auto found = resolve_value_in(*find_module(e->second, p), name, false, p);
            if (!found.empty())
                return found;
        }

        if (reserved_builtin(name))
            return name;

        for (auto& mod_name : wildcards_) {
            ModuleCtx* mod = find_module(mod_name, p);
            std::string canonical;
            bool pub = false;
            if (value_in(*mod, name, canonical, pub) && pub)
                return canonical;
        }
        return name;
    }

    std::string resolve_contract_name(const std::string& name, Pos p) {
        std::string module;
        std::string symbol;
        if (split_qualified(name, module, symbol)) {
            ModuleCtx* mod = find_module(module, p);
            std::string canonical;
            bool pub = false;
            if (!contract_in(*mod, symbol, canonical, pub))
                return name;
            if (!pub)
                throw Error(p, "'" + symbol + "' is private to module '" + mod->name + "'");
            return canonical;
        }

        std::string canonical;
        bool pub = false;
        if (contract_in(current_, name, canonical, pub))
            return canonical;

        auto e = explicit_.find(name);
        if (e != explicit_.end()) {
            ModuleCtx* mod = find_module(e->second, p);
            if (contract_in(*mod, name, canonical, pub)) {
                if (!pub)
                    throw Error(p, "'" + name + "' is private to module '" + mod->name + "'");
                return canonical;
            }
        }

        for (auto& mod_name : wildcards_) {
            ModuleCtx* mod = find_module(mod_name, p);
            if (contract_in(*mod, name, canonical, pub) && pub)
                return canonical;
        }
        return name;
    }

    std::string resolve_trait_name(const std::string& name, Pos p) {
        std::string module;
        std::string symbol;
        if (split_qualified(name, module, symbol)) {
            ModuleCtx* mod = find_module(module, p);
            std::string canonical;
            bool pub = false;
            if (!trait_in(*mod, symbol, canonical, pub))
                return name;
            if (!pub)
                throw Error(p, "'" + symbol + "' is private to module '" + mod->name + "'");
            return canonical;
        }

        std::string canonical;
        bool pub = false;
        if (trait_in(current_, name, canonical, pub))
            return canonical;

        auto e = explicit_.find(name);
        if (e != explicit_.end()) {
            ModuleCtx* mod = find_module(e->second, p);
            if (trait_in(*mod, name, canonical, pub)) {
                if (!pub)
                    throw Error(p, "'" + name + "' is private to module '" + mod->name + "'");
                return canonical;
            }
        }

        for (auto& mod_name : wildcards_) {
            ModuleCtx* mod = find_module(mod_name, p);
            if (trait_in(*mod, name, canonical, pub) && pub)
                return canonical;
        }
        return name;
    }

    TypePtr resolve_type_name(const std::string& name, Pos p) {
        std::string module;
        std::string symbol;
        if (split_qualified(name, module, symbol)) {
            ModuleCtx* mod = find_module(module, p);
            std::string canonical;
            bool pub = false;
            if (!type_in(*mod, symbol, canonical, pub))
                return nullptr;
            if (!pub)
                throw Error(p, "'" + symbol + "' is private to module '" + mod->name + "'");
            return mod->type_objects[symbol];
        }

        std::string canonical;
        bool pub = false;
        if (type_in(current_, name, canonical, pub))
            return current_.type_objects[name];

        auto e = explicit_.find(name);
        if (e != explicit_.end()) {
            ModuleCtx* mod = find_module(e->second, p);
            if (type_in(*mod, name, canonical, pub)) {
                if (!pub)
                    throw Error(p, "'" + name + "' is private to module '" + mod->name + "'");
                return mod->type_objects[name];
            }
        }

        for (auto& mod_name : wildcards_) {
            ModuleCtx* mod = find_module(mod_name, p);
            if (type_in(*mod, name, canonical, pub) && pub)
                return mod->type_objects[name];
        }
        return nullptr;
    }

    TypePtr resolve_type(const TypePtr& t, Pos p) {
        if (!t)
            return t;
        switch (t->kind) {
        case Type::Kind::Unknown: {
            TypePtr resolved = resolve_type_name(t->name, p);
            return resolved ? resolved : t;
        }
        case Type::Kind::List:
            return t_list(resolve_type(t->elem, p));
        case Type::Kind::Map:
            return t_map(resolve_type(t->key, p), resolve_type(t->value, p));
        case Type::Kind::Option:
            return t_option(resolve_type(t->elem, p));
        case Type::Kind::Result:
            return t_result(resolve_type(t->elem, p), resolve_type(t->err, p));
        case Type::Kind::GenericRef: {
            TypePtr base = t->base;
            if (!base)
                base = resolve_type_name(t->name, p);
            std::vector<TypePtr> args;
            for (auto& arg : t->params) {
                TypePtr resolved_arg = resolve_type(arg, p);
                if (resolved_arg && resolved_arg->kind == Type::Kind::Unknown)
                    throw Error(p, "unknown type '" + resolved_arg->name + "'");
                args.push_back(resolved_arg);
            }
            std::string base_name = base ? base->name : t->name;
            if (base && base->type_params.size() != args.size())
                throw Error(p, "generic type '" + base->name + "' expects " +
                                   std::to_string(base->type_params.size()) + " type arguments");
            if (base && !contains_type_param(t_generic_ref(base_name, args)))
                return instantiate_generic_type(base, args);
            auto ref = t_generic_ref(base_name, std::move(args));
            ref->base = base;
            return ref;
        }
        case Type::Kind::Function: {
            std::vector<TypePtr> params;
            for (auto& param : t->params)
                params.push_back(resolve_type(param, p));
            return t_function(std::move(params), resolve_type(t->ret, p));
        }
        default:
            return t;
        }
    }

    void resolve_block(Block& b) {
        push();
        for (auto& s : b.stmts)
            resolve_stmt(*s);
        pop();
    }

    void resolve_stmt(Stmt& s) {
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var:
            resolve_expr(*s.expr);
            if (s.decl_type)
                s.decl_type = resolve_type(s.decl_type, s.pos);
            declare(s.name);
            break;
        case Stmt::Kind::Assign:
            resolve_expr(*s.expr);
            resolve_expr(*s.rhs);
            break;
        case Stmt::Kind::Return:
            if (s.expr)
                resolve_expr(*s.expr);
            break;
        case Stmt::Kind::Assert:
            resolve_expr(*s.expr);
            break;
        case Stmt::Kind::ForRange:
            resolve_expr(*s.lo);
            resolve_expr(*s.hi);
            push();
            declare(s.name);
            resolve_block(*s.block);
            pop();
            break;
        case Stmt::Kind::ForIn:
            resolve_expr(*s.expr);
            push();
            declare(s.name);
            resolve_block(*s.block);
            pop();
            break;
        case Stmt::Kind::ForCond:
            resolve_expr(*s.cond);
            resolve_block(*s.block);
            break;
        case Stmt::Kind::Block:
            resolve_block(*s.block);
            break;
        case Stmt::Kind::Defer:
            if (s.expr)
                resolve_expr(*s.expr);
            if (s.block)
                resolve_block(*s.block);
            break;
        case Stmt::Kind::Break:
        case Stmt::Kind::Continue:
        case Stmt::Kind::Expr:
            if (s.kind == Stmt::Kind::Expr)
                resolve_expr(*s.expr);
            break;
        }
    }

    void resolve_enum_pattern(Pattern& pat) {
        if (pat.wildcard)
            return;
        size_t dot = pat.ctor.rfind('.');
        if (dot == std::string::npos)
            return;
        std::string prefix = pat.ctor.substr(0, dot);
        std::string variant = pat.ctor.substr(dot + 1);
        TypePtr t = resolve_type_name(prefix, pat.pos);
        if (t && (t->kind == Type::Kind::Enum || t->kind == Type::Kind::Sum))
            pat.ctor = t->name + "." + variant;
    }

    void resolve_expr(Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Var:
            if (!e.variant_literal)
                e.text = resolve_value_name(e.text, e.pos);
            break;
        case Expr::Kind::Unary:
            resolve_expr(*e.lhs);
            break;
        case Expr::Kind::Binary:
            resolve_expr(*e.lhs);
            resolve_expr(*e.rhs);
            break;
        case Expr::Kind::Call:
            // A method-call target is a member name, not a free-function
            // reference. Built-ins such as `map.get` and UFCS resolution are
            // handled after types are known; qualifying the name here would
            // turn `values.get(key)` into `values.module::get(key)`.
            if (!(e.method_call && e.lhs->kind == Expr::Kind::Var)) {
                resolve_expr(*e.lhs);
            } else {
                std::string fallback = resolve_method_import(e.lhs->text, e.lhs->pos);
                if (!fallback.empty())
                    e.method_import = fallback;
            }
            for (auto& a : e.args)
                resolve_expr(*a);
            break;
        case Expr::Kind::If:
            resolve_expr(*e.cond);
            if (e.cond->kind == Expr::Kind::Is) {
                push();
                for (auto& binder : e.cond->pattern.binders)
                    if (binder != "_")
                        declare(binder);
                resolve_expr(*e.then_e);
                pop();
            } else {
                resolve_expr(*e.then_e);
            }
            if (e.else_e)
                resolve_expr(*e.else_e);
            break;
        case Expr::Kind::Match:
            resolve_expr(*e.lhs);
            for (auto& arm : e.arms) {
                push();
                for (auto& binder : arm.pat.binders)
                    if (binder != "_")
                        declare(binder);
                resolve_enum_pattern(arm.pat);
                resolve_expr(*arm.body);
                pop();
            }
            break;
        case Expr::Kind::Block:
            resolve_block(*e.block);
            break;
        case Expr::Kind::List:
            for (auto& a : e.args)
                resolve_expr(*a);
            break;
        case Expr::Kind::RecordLit: {
            TypePtr resolved = resolve_type_name(e.text, e.pos);
            if (resolved)
                e.text = resolved->name;
            if (e.lit_type)
                e.lit_type = resolve_type(e.lit_type, e.pos);
            for (auto& a : e.args)
                resolve_expr(*a);
            break;
        }
        case Expr::Kind::Field:
            resolve_expr(*e.lhs);
            if (e.lhs->kind == Expr::Kind::Var) {
                TypePtr t = resolve_type_name(e.lhs->text, e.pos);
                if (t && (t->kind == Type::Kind::Enum || t->kind == Type::Kind::Sum))
                    e.lhs->text = t->name;
            }
            break;
        case Expr::Kind::Index:
            resolve_expr(*e.lhs);
            resolve_expr(*e.rhs);
            break;
        case Expr::Kind::Cast:
            if (e.ty)
                e.ty = resolve_type(e.ty, e.pos);
            resolve_expr(*e.lhs);
            break;
        case Expr::Kind::Embed: {
            if (e.ty)
                e.ty = resolve_type(e.ty, e.pos);
            fs::path requested(e.text);
            if (requested.is_absolute())
                throw Error(e.pos, "embed path must be relative to the source file");
            std::error_code ec;
            fs::path base = current_.path.parent_path();
            fs::path resolved = fs::weakly_canonical(base / requested, ec);
            if (ec)
                resolved = (base / requested).lexically_normal();
            auto within = [](const fs::path& path, const fs::path& root) {
                if (root.empty())
                    return false;
                std::error_code rel_ec;
                fs::path rel = fs::relative(path, root, rel_ec);
                if (rel_ec || rel.empty())
                    return !rel_ec;
                return rel.generic_string().rfind("..", 0) != 0;
            };
            if (!within(resolved, embed_root_) && !within(resolved, g_stdlib_root))
                throw Error(e.pos, "embed path escapes the project root: " + e.text);
            e.text = resolved.generic_string();
            break;
        }
        case Expr::Kind::Is:
            resolve_expr(*e.lhs);
            resolve_enum_pattern(e.pattern);
            break;
        case Expr::Kind::Try:
            resolve_expr(*e.lhs);
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    resolve_expr(*part.expr);
            break;
        case Expr::Kind::Lambda:
            push();
            for (auto& p : e.params) {
                if (p.type)
                    p.type = resolve_type(p.type, p.pos);
                declare(p.name);
            }
            if (e.lambda_ret)
                e.lambda_ret = resolve_type(e.lambda_ret, e.pos);
            if (e.arrow)
                resolve_expr(*e.arrow);
            if (e.block)
                resolve_block(*e.block);
            pop();
            break;
        case Expr::Kind::Int:
        case Expr::Kind::Bool:
        case Expr::Kind::String:
        case Expr::Kind::Assign:
            break;
        }
    }
};

} // namespace

void set_stdlib_root(const std::string& path) {
    g_stdlib_root = fs::path(path);
}

void set_project_root(const std::string& path) {
    g_project_root = fs::path(path);
}

std::string stdlib_root() {
    return g_stdlib_root.string();
}

Program load_program(const std::string& entry_path) {
    return load_program(entry_path, {});
}

Program load_program(const std::string& entry_path,
                     const std::unordered_map<std::string, std::string>& overrides) {
    std::unordered_map<std::string, ModuleCtx> modules;
    std::vector<std::string> order;

    struct Pending {
        fs::path path;
        std::string name;
        Pos pos;
    };
    std::deque<Pending> pending;

    std::error_code ec;
    fs::path entry_file = fs::weakly_canonical(fs::absolute(entry_path), ec);
    if (ec)
        entry_file = fs::absolute(entry_path);
    fs::path entry_dir = entry_file.parent_path();

    auto module_name = [&](const fs::path& resolved) {
        fs::path rel;
        std::error_code rel_ec;
        auto relative_to = [&](const fs::path& root_path) -> fs::path {
            if (root_path.empty())
                return {};
            std::error_code local_ec;
            fs::path root = fs::weakly_canonical(fs::absolute(root_path), local_ec);
            if (local_ec)
                root = fs::absolute(root_path);
            fs::path candidate = fs::relative(resolved, root, local_ec);
            if (!local_ec && !candidate.empty() && candidate.generic_string().rfind("..", 0) != 0)
                return candidate;
            return {};
        };
        if (!g_project_root.empty())
            rel = relative_to(g_project_root);
        if (rel.empty() && !g_stdlib_root.empty())
            rel = relative_to(g_stdlib_root);
        if (rel.empty()) {
            rel = fs::relative(resolved, entry_dir, rel_ec);
            if (rel_ec)
                rel = resolved.filename();
        }
        if (rel.filename() == "core.hz")
            rel = rel.parent_path();
        else
            rel.replace_extension();
        std::string name = rel.generic_string();
        if (name.empty())
            name = resolved.stem().string();
        return name;
    };

    auto canonical = [](const fs::path& path) {
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(path, ec);
        return ec ? path : resolved;
    };

    auto find_module_file = [&](const fs::path& base, const std::string& name) {
        fs::path direct = base / fs::path(name + ".hz");
        if (fs::is_regular_file(direct))
            return canonical(direct);
        fs::path core = base / fs::path(name) / "core.hz";
        if (fs::is_regular_file(core))
            return canonical(core);
        return canonical(direct);
    };

    auto load = [&](const fs::path& path, const std::string& name, bool entry) {
        ModuleCtx ctx;
        ctx.name = name;
        ctx.path = path;
        ctx.entry = entry;
        ctx.program = parse_program(read_source(path, &overrides));
        ctx.program.module = name;
        modules.emplace(name, std::move(ctx));
        order.push_back(name);

        for (auto& use : modules[name].program.uses) {
            std::vector<fs::path> bases = {path.parent_path()};
            if (!g_project_root.empty()) {
                bases.push_back(g_project_root);
                bases.push_back(g_project_root / "lib");
                std::error_code lib_ec;
                fs::directory_iterator deps(g_project_root / "lib",
                                            fs::directory_options::skip_permission_denied, lib_ec);
                if (!lib_ec) {
                    for (auto& entry : deps) {
                        if (!entry.is_directory())
                            continue;
                        bases.push_back(entry.path());
                        bases.push_back(entry.path() / "src");
                    }
                }
            }
            fs::path target;
            for (auto& base : bases) {
                target = find_module_file(base, use.module);
                if (fs::is_regular_file(target))
                    break;
            }
            if (!fs::is_regular_file(target) && !g_stdlib_root.empty() &&
                use.module.rfind("std/", 0) == 0) {
                target = find_module_file(g_stdlib_root, use.module);
            }
            std::string dep_name = module_name(target);
            use.module = dep_name;
            pending.push_back(Pending{target, dep_name, use.pos});
        }
    };

    load(entry_file, entry_file.stem().string(), true);

    while (!pending.empty()) {
        Pending p = std::move(pending.front());
        pending.pop_front();
        if (modules.count(p.name))
            continue;
        if (!fs::is_regular_file(p.path))
            throw Error(p.pos, "cannot find module '" + p.name + "'");
        load(p.path, p.name, false);
    }

    std::unordered_map<std::string, ModuleCtx*> by_name;
    for (auto& entry : modules)
        by_name[entry.first] = &entry.second;
    for (auto& entry : modules) {
        auto slash = entry.first.find_last_of("/\\");
        if (slash == std::string::npos)
            continue;
        std::string alias = entry.first.substr(slash + 1);
        if (!alias.empty() && !by_name.count(alias))
            by_name[alias] = &entry.second;
    }

    for (auto& entry : modules) {
        ModuleCtx& ctx = entry.second;
        std::string prefix = ctx.entry ? "" : ctx.name + "::";

        for (auto& fn : ctx.program.functions) {
            ctx.function_names[fn->name] = prefix + fn->name;
            ctx.function_pub[fn->name] = fn->pub;
            fn->module = ctx.name;
            fn->name = prefix + fn->name;
        }
        for (auto& type : ctx.program.types) {
            ctx.type_names[type->name] = prefix + type->name;
            ctx.type_pub[type->name] = type->pub;
            ctx.type_objects[type->name] = type;
            type->module = ctx.name;
            type->name = prefix + type->name;
        }
        for (auto& g : ctx.program.globals) {
            ctx.global_names[g.name] = prefix + g.name;
            ctx.global_pub[g.name] = g.pub;
            g.module = ctx.name;
            g.name = prefix + g.name;
        }
        for (auto& c : ctx.program.contracts) {
            ctx.contract_names[c->name] = prefix + c->name;
            ctx.contract_pub[c->name] = c->pub;
            c->module = ctx.name;
            c->name = prefix + c->name;
        }
        for (auto& trait : ctx.program.traits) {
            ctx.trait_names[trait->name] = prefix + trait->name;
            ctx.trait_pub[trait->name] = trait->pub;
            trait->module = ctx.name;
            trait->name = prefix + trait->name;
        }
        for (auto& impl : ctx.program.impls)
            for (auto& fn : impl->methods)
                fn->module = ctx.name;
        for (auto& t : ctx.program.tests)
            t->module = ctx.name;
    }

    for (auto& entry : modules) {
        Resolver resolver(by_name, entry.second, entry_dir);
        resolver.run();
    }

    Program result;
    result.module = entry_file.stem().string();
    // Functions owned by the entry module are verified strictly; library
    // modules report their unproven obligations as warnings so a shrinking
    // stdlib does not block unrelated programs.
    result.roots = true;
    for (auto& name : order) {
        ModuleCtx& ctx = modules[name];
        for (auto& fn : ctx.program.functions)
            result.functions.push_back(std::move(fn));
        for (auto& type : ctx.program.types)
            result.types.push_back(std::move(type));
        for (auto& contract : ctx.program.contracts)
            result.contracts.push_back(std::move(contract));
        for (auto& trait : ctx.program.traits)
            result.traits.push_back(std::move(trait));
        for (auto& impl : ctx.program.impls)
            result.impls.push_back(std::move(impl));
        for (auto& global : ctx.program.globals)
            result.globals.push_back(std::move(global));
        if (ctx.entry)
            for (auto& test : ctx.program.tests)
                result.tests.push_back(std::move(test));
    }
    return result;
}

} // namespace haze
