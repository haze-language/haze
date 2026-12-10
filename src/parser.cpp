#include "haze.h"

#include <cctype>
#include <climits>
#include <utility>

namespace haze {

namespace {

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

    Program program() {
        Program p;
        while (!at(Tok::End)) {
            ExprPtr cfg;
            if (at(Tok::At))
                cfg = parse_cfg_attribute();
            bool pure = false;
            bool pub = false;
            for (;;) {
                if (is_ident("pure")) {
                    pure = true;
                    advance();
                } else if (is_ident("pub")) {
                    pub = true;
                    advance();
                } else {
                    break;
                }
            }
            if (!cfg && at(Tok::At))
                cfg = parse_cfg_attribute();
            bool enabled = !cfg || eval_cfg_condition(*cfg);
            if (is_ident("fn")) {
                auto fn = parse_fn(pure, pub);
                if (enabled)
                    p.functions.push_back(std::move(fn));
                continue;
            }
            if (is_ident("type")) {
                auto type = parse_type_decl(pub);
                if (enabled)
                    p.types.push_back(std::move(type));
                continue;
            }
            if (is_ident("const") && at(1).kind == Tok::LParen) {
                if (pure)
                    throw Error(cur().pos, "'pure' is only valid on functions");
                std::vector<Global> globals = parse_global_group(pub);
                if (enabled)
                    for (auto& global : globals)
                        p.globals.push_back(std::move(global));
                continue;
            }
            if (is_ident("const")) {
                if (pure)
                    throw Error(cur().pos, "'pure' is only valid on functions");
                auto global = parse_global(pub);
                if (enabled)
                    p.globals.push_back(std::move(global));
                continue;
            }
            if (is_ident("var") && at(1).kind == Tok::LParen)
                throw Error(cur().pos,
                            "mutable globals are not supported; declare variables inside "
                            "a function");
            if (is_ident("extern")) {
                if (pure)
                    throw Error(cur().pos, "'pure' is not valid on extern functions");
                auto fn = parse_extern(pub);
                if (enabled)
                    p.functions.push_back(std::move(fn));
                continue;
            }
            if (pure)
                throw Error(cur().pos, "expected 'fn' after modifier");
            if (is_ident("contract")) {
                auto contract = parse_contract_decl(pub);
                if (enabled)
                    p.contracts.push_back(std::move(contract));
                continue;
            }
            if (is_ident("trait")) {
                auto trait = parse_trait_decl(pub);
                if (enabled)
                    p.traits.push_back(std::move(trait));
                continue;
            }
            if (is_ident("impl")) {
                if (pure)
                    throw Error(cur().pos, "'pure' is not valid on impl blocks");
                auto impl = parse_impl_decl();
                if (enabled)
                    p.impls.push_back(std::move(impl));
                continue;
            }
            if (is_ident("use")) {
                auto use = parse_use();
                if (enabled)
                    p.uses.push_back(std::move(use));
                continue;
            }
            if (is_ident("test")) {
                auto test = parse_test();
                if (enabled)
                    p.tests.push_back(std::move(test));
                continue;
            }
            if (is_ident("interface") || is_ident("import"))
                throw Error(cur().pos, "'" + cur().text + "' declarations are not supported");
            throw Error(cur().pos,
                        "expected 'fn', 'type', 'const', 'contract', 'trait', 'impl', or 'use' "
                        "at top level");
        }
        assign_spans(p);
        return p;
    }

    ExprPtr expression() {
        ExprPtr e = parse_expr();
        if (!at(Tok::End))
            throw Error(cur().pos, "unexpected token after expression");
        return e;
    }

private:
    static constexpr size_t kNoLimit = static_cast<size_t>(-1);

    std::vector<Token> tokens_;
    std::unordered_map<long long, Pos> token_ends_;
    size_t i_ = 0;
    size_t limit_ = kNoLimit;
    size_t record_lit_stop_ = kNoLimit;
    std::unordered_map<std::string, TypePtr> named_types_;
    std::unordered_set<std::string> type_params_;
    std::unordered_set<std::string> imported_names_;
    int test_depth_ = 0;

    const Token& cur() const {
        return i_ < limit_ ? tokens_[i_] : tokens_.back();
    }
    const Token& at(size_t n) const {
        size_t k = i_ + n;
        if (k >= limit_)
            return tokens_.back();
        return k < tokens_.size() ? tokens_[k] : tokens_.back();
    }
    void advance() {
        if (i_ + 1 < tokens_.size() && i_ + 1 <= limit_)
            i_++;
    }
    bool at(Tok k) const {
        return cur().kind == k;
    }

    static bool before(Pos a, Pos b) {
        return a.line < b.line || (a.line == b.line && a.col < b.col);
    }
    static void extend(Pos& a, Pos b) {
        if (b.line > 0 && (a.line == 0 || before(a, b)))
            a = b;
    }
    static long long pos_key(Pos p) {
        return (static_cast<long long>(p.line) << 32) | static_cast<unsigned int>(p.col);
    }
    Pos token_end(Pos p) const {
        auto it = token_ends_.find(pos_key(p));
        if (it != token_ends_.end())
            return it->second;
        return Pos{p.line, p.col + 1};
    }
    void span_expr(Expr* e) {
        if (!e)
            return;
        span_expr(e->lhs.get());
        span_expr(e->rhs.get());
        span_expr(e->cond.get());
        span_expr(e->then_e.get());
        span_expr(e->else_e.get());
        span_expr(e->arrow.get());
        for (auto& arg : e->args)
            span_expr(arg.get());
        for (auto& arm : e->arms)
            span_expr(arm.body.get());
        for (auto& part : e->interp)
            span_expr(part.expr.get());
        span_block(e->block.get());
        Pos end = token_end(e->pos);
        extend(end, e->end);
        extend(end, e->lhs ? e->lhs->end : Pos{});
        extend(end, e->rhs ? e->rhs->end : Pos{});
        extend(end, e->cond ? e->cond->end : Pos{});
        extend(end, e->then_e ? e->then_e->end : Pos{});
        extend(end, e->else_e ? e->else_e->end : Pos{});
        extend(end, e->arrow ? e->arrow->end : Pos{});
        for (auto& arg : e->args)
            extend(end, arg->end);
        for (auto& arm : e->arms)
            extend(end, arm.body ? arm.body->end : Pos{});
        for (auto& part : e->interp)
            extend(end, part.expr ? part.expr->end : Pos{});
        if (e->block)
            extend(end, e->block->end);
        e->end = end;
    }
    void span_stmt(Stmt* s) {
        if (!s)
            return;
        span_expr(s->expr.get());
        span_expr(s->rhs.get());
        span_expr(s->cond.get());
        span_expr(s->lo.get());
        span_expr(s->hi.get());
        for (auto& inv : s->invariants)
            span_expr(inv.get());
        span_block(s->block.get());
        Pos end = token_end(s->pos);
        extend(end, s->end);
        extend(end, s->expr ? s->expr->end : Pos{});
        extend(end, s->rhs ? s->rhs->end : Pos{});
        extend(end, s->cond ? s->cond->end : Pos{});
        extend(end, s->lo ? s->lo->end : Pos{});
        extend(end, s->hi ? s->hi->end : Pos{});
        for (auto& inv : s->invariants)
            extend(end, inv->end);
        if (s->block)
            extend(end, s->block->end);
        s->end = end;
    }
    void span_block(Block* b) {
        if (!b)
            return;
        Pos end = b->end;
        for (auto& s : b->stmts) {
            span_stmt(s.get());
            extend(end, s->end);
        }
        b->end = end;
    }
    void assign_spans(Program& p) {
        token_ends_.clear();
        for (auto& token : tokens_)
            token_ends_[pos_key(token.pos)] = token.end;
        for (auto& fn : p.functions) {
            span_expr(fn->arrow.get());
            span_block(fn->body.get());
            for (auto& c : fn->contracts) {
                for (auto& arg : c.args)
                    span_expr(arg.get());
                span_expr(c.expr.get());
            }
        }
        for (auto& t : p.types) {
            for (auto& inv : t->invariants)
                span_expr(inv.get());
        }
        for (auto& c : p.contracts) {
            for (auto& base : c->bases) {
                for (auto& arg : base.args)
                    span_expr(arg.get());
                span_expr(base.expr.get());
            }
            for (auto& clause : c->clauses) {
                for (auto& arg : clause.args)
                    span_expr(arg.get());
                span_expr(clause.expr.get());
            }
        }
        for (auto& g : p.globals)
            span_expr(g.expr.get());
        for (auto& trait : p.traits) {
            for (auto& method : trait->methods) {
                span_expr(method.arrow.get());
                span_block(method.body.get());
                for (auto& c : method.contracts) {
                    for (auto& arg : c.args)
                        span_expr(arg.get());
                    span_expr(c.expr.get());
                }
            }
        }
        for (auto& impl : p.impls) {
            for (auto& fn : impl->methods) {
                span_expr(fn->arrow.get());
                span_block(fn->body.get());
                for (auto& c : fn->contracts) {
                    for (auto& arg : c.args)
                        span_expr(arg.get());
                    span_expr(c.expr.get());
                }
            }
        }
        for (auto& test : p.tests)
            span_block(test->body.get());
    }
    bool is_ident(const std::string& s) const {
        return cur().kind == Tok::Ident && cur().text == s;
    }
    bool match(Tok k) {
        if (!at(k))
            return false;
        advance();
        return true;
    }
    bool match_ident(const std::string& s) {
        if (!is_ident(s))
            return false;
        advance();
        return true;
    }
    Token expect(Tok k, const std::string& what) {
        if (!at(k))
            throw Error(cur().pos, "expected " + what);
        Token t = cur();
        advance();
        return t;
    }
    std::string expect_ident(const std::string& what = "identifier") {
        if (cur().kind != Tok::Ident)
            throw Error(cur().pos, "expected " + what);
        std::string s = cur().text;
        advance();
        return s;
    }

    static bool is_reserved_word(const std::string& s) {
        return s == "List" || s == "Option" || s == "Result" || s == "Some" || s == "None" ||
               s == "Success" || s == "Error";
    }

    std::string expect_decl_ident(const std::string& what = "identifier") {
        Pos p = cur().pos;
        std::string s = expect_ident(what);
        if (is_reserved_word(s))
            throw Error(p, "'" + s + "' is a reserved word");
        return s;
    }

    TypePtr parse_type() {
        if (cur().kind != Tok::Ident)
            throw Error(cur().pos, "expected a type");
        std::string name = cur().text;
        Pos p = cur().pos;
        advance();
        if (name == "i8")
            return t_i8();
        if (name == "i16")
            return t_i16();
        if (name == "i32")
            return t_i32();
        if (name == "i64")
            return t_i64();
        if (name == "u8")
            return t_u8();
        if (name == "u16")
            return t_u16();
        if (name == "u32")
            return t_u32();
        if (name == "u64")
            return t_u64();
        if (name == "f64")
            return t_f64();
        if (name == "bool")
            return t_bool();
        if (name == "str")
            return t_str();
        if (name == "rune")
            return t_rune();
        if (name == "Utf8Error")
            return t_utf8_error();
        if (name == "CStrError")
            return t_cstr_error();
        if (name == "cstr")
            return t_cstr();
        if (name == "ptr")
            return t_ptr();
        if (name == "bytes")
            return t_bytes();
        if (name == "void")
            return t_void();
        if (name == "List") {
            expect(Tok::LBracket, "'[' after List");
            TypePtr elem = parse_type();
            expect(Tok::RBracket, "']' after List element type");
            return t_list(std::move(elem));
        }
        if (name == "Map") {
            expect(Tok::LBracket, "'[' after Map");
            TypePtr key = parse_type();
            expect(Tok::Comma, "',' between Map key and value types");
            TypePtr value = parse_type();
            expect(Tok::RBracket, "']' after Map types");
            return t_map(std::move(key), std::move(value));
        }
        if (name == "Option") {
            expect(Tok::LBracket, "'[' after Option");
            TypePtr elem = parse_type();
            expect(Tok::RBracket, "']' after Option element type");
            return t_option(std::move(elem));
        }
        if (name == "Result") {
            expect(Tok::LBracket, "'[' after Result");
            TypePtr ok = parse_type();
            expect(Tok::Comma, "',' between Result types");
            TypePtr err = parse_type();
            expect(Tok::RBracket, "']' after Result types");
            return t_result(std::move(ok), std::move(err));
        }
        if (name == "fn") {
            expect(Tok::LParen, "'(' in function type");
            std::vector<TypePtr> params;
            while (!at(Tok::RParen)) {
                params.push_back(parse_type());
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RParen, "')' after function type parameters");
            TypePtr ret = (at(Tok::Arrow) || at(Tok::LBrace) || at(Tok::Comma) || at(Tok::RParen) ||
                           at(Tok::RBracket) || at(Tok::End))
                              ? t_void()
                              : parse_type();
            return t_function(std::move(params), std::move(ret));
        }
        if (match(Tok::LBracket)) {
            std::vector<TypePtr> args;
            while (!at(Tok::RBracket)) {
                args.push_back(parse_type());
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RBracket, "']' after type arguments");
            auto ref = t_generic_ref(name, std::move(args));
            auto known = named_types_.find(name);
            if (known != named_types_.end())
                ref->base = known->second;
            return ref;
        }
        if (type_params_.count(name))
            return t_param(name);
        auto it = named_types_.find(name);
        if (it != named_types_.end())
            return it->second;
        return t_unknown(name);
    }

    void parse_invariant_clauses(const TypePtr& t) {
        while (match(Tok::Colon)) {
            if (!match_ident("invariant"))
                throw Error(cur().pos, "expected 'invariant' after ':'");
            size_t body_start = find_control_body_start();
            size_t saved_stop = record_lit_stop_;
            if (body_start != kNoLimit)
                record_lit_stop_ = body_start;
            t->invariants.push_back(std::shared_ptr<Expr>(parse_expr()));
            record_lit_stop_ = saved_stop;
        }
    }

    TypePtr parse_type_decl(bool pub) {
        Pos p = cur().pos;
        expect_ident("type");
        std::string name = expect_decl_ident("type name");
        if (named_types_.count(name))
            throw Error(p, "duplicate type '" + name + "'");

        std::vector<std::string> generic_params;
        if (match(Tok::LBracket)) {
            while (!at(Tok::RBracket)) {
                if (at(Tok::End))
                    throw Error(cur().pos, "unterminated generic parameter list");
                std::string param = expect_decl_ident("type parameter name");
                if (param == "i8" || param == "i16" || param == "i32" || param == "i64" ||
                    param == "bool" || param == "str" || param == "ptr" || param == "void" ||
                    param == "List" || param == "Option" || param == "Result" || param == "fn")
                    throw Error(cur().pos,
                                "type parameter name '" + param + "' shadows a builtin type");
                for (auto& existing : generic_params)
                    if (existing == param)
                        throw Error(cur().pos, "duplicate type parameter '" + param + "'");
                generic_params.push_back(param);
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RBracket, "']' after type parameters");
        }

        auto saved_type_params = type_params_;
        for (auto& param : generic_params)
            type_params_.insert(param);
        auto restore = [&]() { type_params_ = saved_type_params; };

        if (is_ident("extern")) {
            if (!generic_params.empty()) {
                restore();
                throw Error(cur().pos, "extern types cannot declare type parameters");
            }
            advance();
            auto t = t_extern_record(name);
            t->pub = pub;
            named_types_[name] = t;
            expect(Tok::LBrace, "'{' in extern type declaration");
            while (!at(Tok::RBrace)) {
                if (at(Tok::End)) {
                    restore();
                    throw Error(cur().pos, "unterminated extern type declaration");
                }
                Field f;
                f.pos = cur().pos;
                if (is_ident("pub")) {
                    f.pub = true;
                    advance();
                }
                f.name = expect_decl_ident("field name");
                f.type = parse_type();
                t->fields.push_back(std::move(f));
                match(Tok::Comma);
            }
            expect(Tok::RBrace, "'}' after extern type fields");
            restore();
            return t;
        }

        if (is_ident("enum")) {
            if (!generic_params.empty()) {
                restore();
                throw Error(cur().pos, "enum types cannot declare type parameters");
            }
            advance();
            auto t = t_enum(name);
            t->pub = pub;
            t->type_params = generic_params;
            named_types_[name] = t;
            expect(Tok::LBrace, "'{' in enum declaration");
            while (!at(Tok::RBrace)) {
                if (at(Tok::End)) {
                    restore();
                    throw Error(cur().pos, "unterminated enum declaration");
                }
                Variant v;
                v.pos = cur().pos;
                v.name = expect_decl_ident("enum variant");
                t->variants.push_back(std::move(v));
                match(Tok::Comma);
            }
            expect(Tok::RBrace, "'}' after enum variants");
            restore();
            return t;
        }

        bool is_sum = false;
        if (match(Tok::Assign)) {
            if (!at(Tok::Pipe)) {
                TypePtr base = parse_type();
                if (!at(Tok::Colon)) {
                    restore();
                    throw Error(cur().pos, "expected ': invariant' after refinement base type");
                }
                auto t = std::make_shared<Type>();
                t->kind = base->kind;
                t->name = name;
                t->base = base;
                t->pos = p;
                t->pub = pub;
                t->type_params = generic_params;
                t->refinement = true;
                if (base->refinement)
                    t->invariants = base->invariants;
                named_types_[name] = t;
                parse_invariant_clauses(t);
                restore();
                return t;
            }
            is_sum = true;
        }
        if (!is_sum && at(Tok::Pipe))
            is_sum = true;
        if (!is_sum && !at(Tok::LBrace) && !at(Tok::Pipe) && !at(Tok::Colon)) {
            restore();
            throw Error(cur().pos, "expected '{' or '=' after type name");
        }

        TypePtr t = is_sum ? t_sum(name) : t_record(name);
        t->pub = pub;
        t->type_params = generic_params;
        t->pos = p;
        named_types_[name] = t;

        if (is_sum) {
            if (!at(Tok::Pipe)) {
                restore();
                throw Error(cur().pos, "expected '|' in sum type declaration");
            }
            while (match(Tok::Pipe)) {
                Variant v;
                v.pos = cur().pos;
                v.name = expect_decl_ident("variant name");
                if (match(Tok::LParen)) {
                    while (!at(Tok::RParen)) {
                        Field f;
                        f.pos = cur().pos;
                        if (is_ident("pub")) {
                            f.pub = true;
                            advance();
                        }
                        f.name = expect_decl_ident("field name");
                        f.type = parse_type();
                        v.fields.push_back(std::move(f));
                        if (!match(Tok::Comma))
                            break;
                    }
                    expect(Tok::RParen, "')' after variant fields");
                }
                t->variants.push_back(std::move(v));
            }
            restore();
            return t;
        }

        parse_invariant_clauses(t);
        expect(Tok::LBrace, "'{' in record declaration");
        while (!at(Tok::RBrace)) {
            if (at(Tok::End)) {
                restore();
                throw Error(cur().pos, "unterminated type declaration");
            }
            Field f;
            f.pos = cur().pos;
            if (is_ident("pub")) {
                f.pub = true;
                advance();
            }
            f.name = expect_decl_ident("field name");
            f.type = parse_type();
            t->fields.push_back(std::move(f));
            match(Tok::Comma);
        }
        expect(Tok::RBrace, "'}' after record fields");
        restore();
        return t;
    }

    const Expr* find_try_block(const Block& b) {
        for (auto& stmt : b.stmts) {
            if (stmt->expr) {
                if (const Expr* found = find_try_expr(*stmt->expr))
                    return found;
            }
            if (stmt->rhs) {
                if (const Expr* found = find_try_expr(*stmt->rhs))
                    return found;
            }
            if (stmt->cond) {
                if (const Expr* found = find_try_expr(*stmt->cond))
                    return found;
            }
            if (stmt->lo) {
                if (const Expr* found = find_try_expr(*stmt->lo))
                    return found;
            }
            if (stmt->hi) {
                if (const Expr* found = find_try_expr(*stmt->hi))
                    return found;
            }
            for (auto& inv : stmt->invariants) {
                if (const Expr* found = find_try_expr(*inv))
                    return found;
            }
            if (stmt->block) {
                if (const Expr* found = find_try_block(*stmt->block))
                    return found;
            }
        }
        return nullptr;
    }

    const Expr* find_try_expr(const Expr& e) {
        if (e.kind == Expr::Kind::Try)
            return &e;
        if (e.lhs) {
            if (const Expr* found = find_try_expr(*e.lhs))
                return found;
        }
        if (e.rhs) {
            if (const Expr* found = find_try_expr(*e.rhs))
                return found;
        }
        if (e.cond) {
            if (const Expr* found = find_try_expr(*e.cond))
                return found;
        }
        if (e.then_e) {
            if (const Expr* found = find_try_expr(*e.then_e))
                return found;
        }
        if (e.else_e) {
            if (const Expr* found = find_try_expr(*e.else_e))
                return found;
        }
        if (e.arrow) {
            if (const Expr* found = find_try_expr(*e.arrow))
                return found;
        }
        for (auto& arg : e.args) {
            if (arg) {
                if (const Expr* found = find_try_expr(*arg))
                    return found;
            }
        }
        for (auto& arm : e.arms) {
            if (arm.body) {
                if (const Expr* found = find_try_expr(*arm.body))
                    return found;
            }
        }
        for (auto& part : e.interp) {
            if (part.expr) {
                if (const Expr* found = find_try_expr(*part.expr))
                    return found;
            }
        }
        if (e.block) {
            if (const Expr* found = find_try_block(*e.block))
                return found;
        }
        return nullptr;
    }

    void reject_bulk_try(const Expr& e) {
        if (const Expr* found = find_try_expr(e))
            throw Error(found->pos, "'?' is not allowed in a bulk declaration");
    }

    Global parse_global_entry(bool pub) {
        Global g;
        g.pos = cur().pos;
        g.pub = pub;
        g.name = expect_decl_ident("constant name");
        if (!at(Tok::Assign))
            g.type = parse_type();
        expect(Tok::Assign, "'=' in constant declaration");
        g.expr = parse_expr();
        return g;
    }

    Global parse_global(bool pub) {
        expect_ident("const");
        return parse_global_entry(pub);
    }

    std::vector<Global> parse_global_group(bool pub) {
        expect_ident("const");
        expect(Tok::LParen, "'(' after const");
        std::vector<Global> globals;
        std::unordered_set<std::string> names;
        while (!at(Tok::RParen)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated const declaration group");
            if (match(Tok::Comma))
                continue;
            if (is_ident("pub"))
                throw Error(cur().pos, "'pub' applies to the whole declaration group; write "
                                       "'pub const (' before the block");
            if (is_ident("pure"))
                throw Error(cur().pos, "'pure' is not allowed inside a declaration group");
            Global global = parse_global_entry(pub);
            reject_bulk_try(*global.expr);
            if (!names.insert(global.name).second)
                throw Error(global.pos,
                            "duplicate declaration of '" + global.name + "' in const group");
            globals.push_back(std::move(global));
        }
        expect(Tok::RParen, "')' after const declaration group");
        return globals;
    }

    ExprPtr parse_cfg_attribute() {
        Pos p = cur().pos;
        expect(Tok::At, "'@'");
        expect_ident("cfg");
        expect(Tok::LParen, "'(' after @cfg");
        ExprPtr cond = parse_expr();
        expect(Tok::RParen, "')' after cfg condition");
        if (!cond)
            throw Error(p, "empty cfg condition");
        return cond;
    }

    ExprPtr parse_cfg_value() {
        Pos p = cur().pos;
        expect(Tok::At, "'@'");
        expect_ident("cfg");
        expect(Tok::LBrace, "'{' after @cfg");
        struct Arm {
            ExprPtr condition;
            ExprPtr value;
        };
        std::vector<Arm> arms;
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated @cfg expression");
            ExprPtr condition = parse_expr();
            expect(Tok::Arrow, "'=>' in @cfg arm");
            ExprPtr value = parse_expr();
            arms.push_back(Arm{std::move(condition), std::move(value)});
        }
        expect(Tok::RBrace, "'}' after @cfg arms");
        for (auto& arm : arms)
            if (eval_cfg_condition(*arm.condition))
                return std::move(arm.value);
        throw Error(p, "no @cfg arm matches the target");
    }

    Use parse_use() {
        Pos p = cur().pos;
        expect_ident("use");
        Use u;
        u.pos = p;
        if (at(Tok::DotDot)) {
            u.module = "..";
            advance();
        } else if (match(Tok::Dot)) {
            u.module = ".";
        } else {
            u.module = expect_ident("module name");
        }
        while (match(Tok::Slash)) {
            u.module += "/";
            if (at(Tok::DotDot)) {
                u.module += "..";
                advance();
            } else if (match(Tok::Dot)) {
                u.module += ".";
            } else {
                u.module += expect_ident("module path component");
            }
        }
        if (match(Tok::LBrace)) {
            while (!at(Tok::RBrace)) {
                u.names.push_back(expect_ident("imported name"));
                imported_names_.insert(u.names.back());
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RBrace, "'}' after imported names");
        }
        return u;
    }

    std::unique_ptr<Test> parse_test() {
        Pos p = cur().pos;
        expect_ident("test");
        if (!at(Tok::Str))
            throw Error(cur().pos, "expected test name string");
        auto test = std::make_unique<Test>();
        test->pos = p;
        test->name = cur().text;
        advance();
        test_depth_++;
        test->body = parse_block();
        test_depth_--;
        return test;
    }

    std::vector<Param> parse_params() {
        std::vector<Param> params;
        expect(Tok::LParen, "'('");
        while (!at(Tok::RParen)) {
            Param param;
            param.pos = cur().pos;
            param.name = expect_decl_ident("parameter name");
            param.type = parse_type();
            params.push_back(std::move(param));
            if (!match(Tok::Comma))
                break;
        }
        expect(Tok::RParen, "')' after parameters");
        return params;
    }

    std::vector<Param> parse_method_params() {
        std::vector<Param> params;
        expect(Tok::LParen, "'('");
        bool first = true;
        while (!at(Tok::RParen)) {
            Param param;
            param.pos = cur().pos;
            param.name = expect_decl_ident("parameter name");
            if (first && (at(Tok::Comma) || at(Tok::RParen)))
                param.type = t_param("Self");
            else
                param.type = parse_type();
            params.push_back(std::move(param));
            first = false;
            if (!match(Tok::Comma))
                break;
        }
        expect(Tok::RParen, "')' after parameters");
        return params;
    }

    std::vector<Contract> parse_contract_body(bool decl) {
        std::vector<Contract> clauses;
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated contract");
            Pos p = cur().pos;
            Contract c;
            c.pos = p;
            c.runtime = match_ident("runtime");
            if (match_ident("pre")) {
                c.kind = Contract::Kind::Pre;
            } else if (match_ident("post")) {
                c.kind = Contract::Kind::Post;
                if (cur().kind == Tok::Ident && at(1).kind == Tok::Arrow) {
                    c.result_name = cur().text;
                    advance();
                    advance();
                }
            } else if (decl) {
                throw Error(cur().pos, "expected 'pre' or 'post' in contract body");
            } else {
                break;
            }

            if (match(Tok::LBrace)) {
                while (!at(Tok::RBrace)) {
                    if (at(Tok::End))
                        throw Error(cur().pos, "unterminated contract block");
                    Contract item;
                    item.kind = c.kind;
                    item.runtime = c.runtime;
                    item.pos = c.pos;
                    item.result_name = c.result_name;
                    item.expr = parse_expr();
                    clauses.push_back(std::move(item));
                }
                expect(Tok::RBrace, "'}' after contract block");
            } else {
                c.expr = parse_expr();
                clauses.push_back(std::move(c));
            }
        }
        return clauses;
    }

    void parse_inline_contract_value(std::vector<Contract>& clauses, Contract c) {
        if (match(Tok::LBrace)) {
            while (!at(Tok::RBrace)) {
                if (at(Tok::End))
                    throw Error(cur().pos, "unterminated contract block");
                Contract item;
                item.kind = c.kind;
                item.runtime = c.runtime;
                item.pos = c.pos;
                item.result_name = c.result_name;
                item.expr = parse_expr();
                clauses.push_back(std::move(item));
            }
            expect(Tok::RBrace, "'}' after contract block");
        } else {
            c.expr = parse_expr();
            clauses.push_back(std::move(c));
        }
    }

    void parse_function_contracts(std::vector<Contract>& clauses, Pos p) {
        while (match(Tok::Colon)) {
            bool runtime = match_ident("runtime");
            if (match_ident("pre")) {
                Contract c;
                c.kind = Contract::Kind::Pre;
                c.runtime = runtime;
                c.pos = p;
                parse_inline_contract_value(clauses, std::move(c));
            } else if (match_ident("post")) {
                Contract c;
                c.kind = Contract::Kind::Post;
                c.runtime = runtime;
                c.pos = p;
                if (cur().kind == Tok::Ident && at(1).kind == Tok::Arrow) {
                    c.result_name = cur().text;
                    advance();
                    advance();
                }
                parse_inline_contract_value(clauses, std::move(c));
            } else if (cur().kind == Tok::Ident && !runtime) {
                Contract c;
                c.pos = p;
                c.name = expect_ident("contract name");
                c.args = parse_args();
                clauses.push_back(std::move(c));
            } else if (runtime) {
                throw Error(cur().pos, "'runtime' must be followed by 'pre' or 'post'");
            } else {
                throw Error(cur().pos, "expected a contract name after ':'");
            }
        }
    }

    std::unique_ptr<ContractDecl> parse_contract_decl(bool pub) {
        Pos p = cur().pos;
        expect_ident("contract");
        auto c = std::make_unique<ContractDecl>();
        c->pos = p;
        c->pub = pub;
        c->name = expect_decl_ident("contract name");
        c->params = parse_params();
        while (match(Tok::Colon)) {
            do {
                Contract base;
                base.pos = cur().pos;
                base.name = expect_ident("contract name");
                base.args = parse_args();
                c->bases.push_back(std::move(base));
            } while (match(Tok::Comma));
        }
        expect(Tok::LBrace, "'{' in contract declaration");
        c->clauses = parse_contract_body(true);
        expect(Tok::RBrace, "'}' after contract declaration");
        return c;
    }

    std::unique_ptr<TraitDecl> parse_trait_decl(bool pub) {
        Pos p = cur().pos;
        expect_ident("trait");
        auto trait = std::make_unique<TraitDecl>();
        trait->pos = p;
        trait->pub = pub;
        trait->name = expect_decl_ident("trait name");

        if (match(Tok::LBracket)) {
            while (!at(Tok::RBracket)) {
                if (at(Tok::End))
                    throw Error(cur().pos, "unterminated trait type parameter list");
                std::string param = expect_decl_ident("type parameter name");
                for (auto& existing : trait->type_params)
                    if (existing == param)
                        throw Error(cur().pos, "duplicate type parameter '" + param + "'");
                trait->type_params.push_back(param);
                while (!at(Tok::Comma) && !at(Tok::RBracket) && !at(Tok::End))
                    advance();
                match(Tok::Comma);
            }
            expect(Tok::RBracket, "']' after trait type parameters");
        }

        auto saved_type_params = type_params_;
        type_params_.clear();
        type_params_.insert("Self");
        for (auto& param : trait->type_params)
            type_params_.insert(param);

        while (match(Tok::Colon)) {
            do {
                TraitBase base;
                base.pos = cur().pos;
                base.name = expect_ident("base trait name");
                if (match(Tok::LBracket)) {
                    while (!at(Tok::RBracket)) {
                        if (at(Tok::End))
                            throw Error(cur().pos, "unterminated base trait arguments");
                        base.args.push_back(parse_type());
                        if (!match(Tok::Comma))
                            break;
                    }
                    expect(Tok::RBracket, "']' after base trait arguments");
                }
                trait->bases.push_back(std::move(base));
            } while (match(Tok::Comma));
        }

        expect(Tok::LBrace, "'{' in trait declaration");
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated trait declaration");
            bool method_pub = false;
            bool method_pure = false;
            for (;;) {
                if (is_ident("pub")) {
                    method_pub = true;
                    advance();
                } else if (is_ident("pure")) {
                    method_pure = true;
                    advance();
                } else {
                    break;
                }
            }
            if (!is_ident("fn"))
                throw Error(cur().pos, "expected 'fn' in trait declaration");
            TraitMethod method;
            method.pos = cur().pos;
            method.pub = method_pub;
            method.pure = method_pure;
            advance();
            method.name = expect_decl_ident("trait method name");
            method.params = parse_method_params();
            bool has_return = !at(Tok::Arrow) && !at(Tok::LBrace) && !at(Tok::Colon) &&
                              !at(Tok::RBrace) && !at(Tok::End) && !is_ident("pub") &&
                              !is_ident("pure") && !is_ident("fn");
            method.ret = has_return ? parse_type() : t_void();
            parse_function_contracts(method.contracts, method.pos);
            if (match(Tok::Arrow))
                method.arrow = parse_expr();
            else if (at(Tok::LBrace))
                method.body = parse_block();
            trait->methods.push_back(std::move(method));
        }
        expect(Tok::RBrace, "'}' after trait declaration");
        type_params_ = std::move(saved_type_params);
        return trait;
    }

    std::unique_ptr<ImplDecl> parse_impl_decl() {
        Pos p = cur().pos;
        expect_ident("impl");
        auto impl = std::make_unique<ImplDecl>();
        impl->pos = p;
        impl->target = parse_type();
        if (!is_ident("of"))
            throw Error(cur().pos, "expected 'of' in impl declaration");
        advance();
        impl->trait_name = expect_ident("trait name");
        if (match(Tok::LBracket)) {
            while (!at(Tok::RBracket)) {
                impl->trait_args.push_back(parse_type());
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RBracket, "']' after trait type arguments");
        }

        auto saved_type_params = type_params_;
        type_params_.clear();
        type_params_.insert("Self");

        expect(Tok::LBrace, "'{' in impl declaration");
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated impl declaration");
            bool method_pub = false;
            bool method_pure = false;
            for (;;) {
                if (is_ident("pub")) {
                    method_pub = true;
                    advance();
                } else if (is_ident("pure")) {
                    method_pure = true;
                    advance();
                } else {
                    break;
                }
            }
            if (!is_ident("fn"))
                throw Error(cur().pos, "expected 'fn' in impl declaration");
            auto fn = parse_fn(method_pure, method_pub, true);
            if (!fn->type_params.empty())
                throw Error(fn->pos, "impl methods cannot declare type parameters");
            impl->methods.push_back(std::move(fn));
        }
        expect(Tok::RBrace, "'}' after impl declaration");
        type_params_ = std::move(saved_type_params);
        return impl;
    }

    ExprPtr make_block_expr(BlockPtr b, Pos p) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Block;
        e->pos = p;
        e->block = std::move(b);
        return e;
    }

    BlockPtr parse_block() {
        Pos p = cur().pos;
        expect(Tok::LBrace, "'{'");
        auto b = std::make_unique<Block>();
        b->pos = p;
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated block");
            parse_stmt_into(b->stmts);
        }
        expect(Tok::RBrace, "'}'");
        if (i_ > 0)
            b->end = tokens_[i_ - 1].end;
        return b;
    }

    static bool continues_expression(Tok k) {
        switch (k) {
        case Tok::Plus:
        case Tok::Minus:
        case Tok::Star:
        case Tok::Slash:
        case Tok::Percent:
        case Tok::EqEq:
        case Tok::NotEq:
        case Tok::Le:
        case Tok::Ge:
        case Tok::AndAnd:
        case Tok::OrOr:
        case Tok::Lt:
        case Tok::Gt:
        case Tok::Assign:
        case Tok::PlusEq:
        case Tok::MinusEq:
        case Tok::StarEq:
        case Tok::SlashEq:
        case Tok::PercentEq:
        case Tok::Comma:
        case Tok::Dot:
        case Tok::LParen:
        case Tok::LBracket:
            return true;
        default:
            return false;
        }
    }

    size_t find_indented_body(Pos indent) const {
        for (size_t k = i_; k + 1 < tokens_.size(); k++) {
            const Token& t = tokens_[k];
            if (t.kind == Tok::End || t.kind == Tok::LBrace || t.kind == Tok::RBrace)
                break;
            if (t.pos.line <= indent.line || t.pos.col <= indent.col)
                continue;
            const Token& prev = tokens_[k - 1];
            if (prev.pos.line < t.pos.line && !continues_expression(prev.kind))
                return k;
        }
        return kNoLimit;
    }

    size_t find_block_start() const {
        int depth = 0;
        for (size_t k = i_; k + 1 < tokens_.size(); k++) {
            const Token& t = tokens_[k];
            if (t.kind == Tok::End)
                break;
            if (t.kind == Tok::LParen || t.kind == Tok::LBracket)
                depth++;
            else if (t.kind == Tok::RParen || t.kind == Tok::RBracket)
                depth--;
            else if (t.kind == Tok::LBrace && depth == 0)
                return k;
            else if (t.kind == Tok::RBrace && depth == 0)
                break;
        }
        return kNoLimit;
    }

    size_t matching_rbrace(size_t open) const {
        int depth = 0;
        for (size_t k = open; k < tokens_.size(); k++) {
            const Token& t = tokens_[k];
            if (t.kind == Tok::End)
                break;
            if (t.kind == Tok::LBrace)
                depth++;
            else if (t.kind == Tok::RBrace) {
                depth--;
                if (depth == 0)
                    return k;
            }
        }
        return kNoLimit;
    }

    bool starts_record_literal(size_t brace) const {
        if (brace == 0 || tokens_[brace].kind != Tok::LBrace)
            return false;
        const Token& prev = tokens_[brace - 1];
        if (prev.kind != Tok::Ident)
            return false;
        bool uppercase = !prev.text.empty()
            && std::isupper(static_cast<unsigned char>(prev.text[0]));
        auto known = named_types_.find(prev.text);
        bool record_like = known != named_types_.end()
            && (known->second->kind == Type::Kind::Record
                || known->second->kind == Type::Kind::ExternRecord);
        if (!uppercase && !record_like && !imported_names_.count(prev.text))
            return false;
        if (brace + 2 >= tokens_.size())
            return false;
        return tokens_[brace + 1].kind == Tok::Ident
            && tokens_[brace + 2].kind == Tok::Assign;
    }

    bool continues_after_record(size_t k) const {
        if (k >= tokens_.size())
            return false;
        switch (tokens_[k].kind) {
        case Tok::Dot:
        case Tok::LParen:
        case Tok::LBracket:
        case Tok::Question:
        case Tok::Plus:
        case Tok::Minus:
        case Tok::Star:
        case Tok::Slash:
        case Tok::Percent:
        case Tok::Amp:
        case Tok::Pipe:
        case Tok::Caret:
        case Tok::Shl:
        case Tok::Shr:
        case Tok::EqEq:
        case Tok::NotEq:
        case Tok::Lt:
        case Tok::Le:
        case Tok::Gt:
        case Tok::Ge:
        case Tok::AndAnd:
        case Tok::OrOr:
        case Tok::Comma:
        case Tok::RParen:
        case Tok::RBracket:
            return true;
        default:
            return false;
        }
    }

    size_t find_control_body_start() const {
        int depth = 0;
        for (size_t k = i_; k + 1 < tokens_.size(); k++) {
            const Token& t = tokens_[k];
            if (t.kind == Tok::End)
                break;
            if (t.kind == Tok::LParen || t.kind == Tok::LBracket) {
                depth++;
            } else if (t.kind == Tok::RParen || t.kind == Tok::RBracket) {
                depth--;
            } else if (t.kind == Tok::LBrace && depth == 0) {
                if (starts_record_literal(k)) {
                    size_t close = matching_rbrace(k);
                    if (close != kNoLimit && continues_after_record(close + 1)) {
                        k = close;
                        continue;
                    }
                }
                return k;
            } else if (t.kind == Tok::RBrace && depth == 0) {
                break;
            }
        }
        return kNoLimit;
    }

    size_t find_function_body_start() const {
        int depth = 0;
        for (size_t k = i_; k + 1 < tokens_.size(); k++) {
            const Token& t = tokens_[k];
            if (t.kind == Tok::End)
                break;
            if (t.kind == Tok::LParen || t.kind == Tok::LBracket) {
                depth++;
            } else if (t.kind == Tok::RParen || t.kind == Tok::RBracket) {
                depth--;
            } else if (depth == 0 && t.kind == Tok::Arrow) {
                return kNoLimit;
            } else if (depth == 0 && t.kind == Tok::LBrace) {
                const Token& prev = tokens_[k - 1];
                if (prev.kind == Tok::Ident
                    && (prev.text == "pre" || prev.text == "post")) {
                    size_t close = matching_rbrace(k);
                    if (close == kNoLimit)
                        return kNoLimit;
                    k = close;
                    continue;
                }
                if (starts_record_literal(k)) {
                    size_t close = matching_rbrace(k);
                    if (close != kNoLimit && continues_after_record(close + 1)) {
                        k = close;
                        continue;
                    }
                }
                return k;
            } else if (depth == 0 && t.kind == Tok::RBrace) {
                break;
            }
        }
        return kNoLimit;
    }

    BlockPtr parse_control_body(Pos indent) {
        if (at(Tok::LBrace))
            return parse_block();
        if (cur().pos.line > indent.line && cur().pos.col > indent.col) {
            auto b = std::make_unique<Block>();
            b->pos = cur().pos;
            parse_stmt_into(b->stmts);
            b->end = b->stmts.empty() ? b->pos : b->stmts.back()->end;
            return b;
        }
        throw Error(cur().pos, "expected '{' or an indented body");
    }

    bool at_decl_group(bool& is_const) const {
        if (!is_ident("var") && !is_ident("const"))
            return false;
        if (at(1).kind != Tok::LParen)
            return false;
        is_const = is_ident("const");
        return true;
    }

    void parse_decl_group(std::vector<StmtPtr>& out, bool is_const) {
        expect_ident(is_const ? "const" : "var");
        expect(Tok::LParen, "'(' after declaration keyword");
        while (!at(Tok::RParen)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated declaration group");
            if (match(Tok::Comma))
                continue;
            if (is_ident("pub"))
                throw Error(cur().pos, "'pub' is not allowed inside a declaration group");
            if (is_ident("pure"))
                throw Error(cur().pos, "'pure' is not allowed inside a declaration group");
            auto s = std::make_unique<Stmt>();
            s->kind = is_const ? Stmt::Kind::Let : Stmt::Kind::Var;
            s->pos = cur().pos;
            s->name = expect_decl_ident("variable name");
            if (at(Tok::Colon))
                throw Error(cur().pos, "type annotations use a space, not ':'");
            if (!at(Tok::Assign))
                s->decl_type = parse_type();
            expect(Tok::Assign, "'=' in variable declaration");
            s->expr = parse_expr();
            reject_bulk_try(*s->expr);
            out.push_back(std::move(s));
        }
        expect(Tok::RParen, "')' after declaration group");
    }

    void parse_stmt_into(std::vector<StmtPtr>& out) {
        bool is_const = false;
        if (at_decl_group(is_const)) {
            parse_decl_group(out, is_const);
            return;
        }
        out.push_back(parse_stmt());
    }

    StmtPtr parse_stmt() {
        Pos p = cur().pos;

        if (at(Tok::At)) {
            ExprPtr cfg = parse_cfg_attribute();
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Block;
            s->pos = p;
            s->block = parse_block();
            if (!eval_cfg_condition(*cfg))
                s->block->stmts.clear();
            return s;
        }

        if (is_ident("static") && at(1).kind == Tok::Ident && at(1).text == "if") {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Expr;
            s->pos = p;
            s->expr = parse_static_if_expr();
            return s;
        }

        if (is_ident("static") && at(1).kind == Tok::Ident && at(1).text == "assert") {
            advance();
            advance();
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Assert;
            s->compile_time = true;
            s->pos = p;
            s->expr = parse_expr();
            return s;
        }

        if (match_ident("assert")) {
            if (test_depth_ == 0)
                throw Error(p, "'assert' is only allowed inside test blocks");
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Assert;
            s->pos = p;
            s->expr = parse_expr();
            return s;
        }

        if (match_ident("const") || match_ident("var")) {
            bool is_const = tokens_[i_ - 1].text == "const";
            auto s = std::make_unique<Stmt>();
            s->kind = is_const ? Stmt::Kind::Let : Stmt::Kind::Var;
            s->pos = p;
            s->name = expect_decl_ident("variable name");
            if (at(Tok::Colon))
                throw Error(cur().pos, "type annotations use a space, not ':'");
            if (!at(Tok::Assign))
                s->decl_type = parse_type();
            expect(Tok::Assign, "'=' in variable declaration");
            s->expr = parse_expr();
            return s;
        }

        if (match_ident("return")) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Return;
            s->pos = p;
            if (!at(Tok::RBrace) && !at(Tok::End))
                s->expr = parse_expr();
            return s;
        }

        if (match_ident("defer")) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Defer;
            s->pos = p;
            if (at(Tok::LBrace)) {
                s->block = parse_block();
            } else {
                s->expr = parse_expr();
                if (s->expr->kind != Expr::Kind::Call)
                    throw Error(p, "defer requires a call or a block");
            }
            return s;
        }

        if (match_ident("for")) {
            auto s = std::make_unique<Stmt>();
            s->pos = p;
            size_t boundary = find_indented_body(p);
            size_t saved_limit = limit_;
            if (boundary != kNoLimit)
                limit_ = boundary;
            size_t body_start = find_control_body_start();
            size_t saved_stop = record_lit_stop_;
            if (body_start != kNoLimit)
                record_lit_stop_ = body_start;
            bool bare = at(Tok::LBrace) || at(Tok::Colon) || cur().pos.line > p.line;
            if (!bare && cur().kind == Tok::Ident && at(1).kind == Tok::Ident &&
                at(1).text == "in") {
                s->name = cur().text;
                advance();
                advance();
                ExprPtr first = parse_expr();
                if (match(Tok::DotDot)) {
                    s->kind = Stmt::Kind::ForRange;
                    s->lo = std::move(first);
                    s->hi = parse_expr();
                } else {
                    s->kind = Stmt::Kind::ForIn;
                    s->expr = std::move(first);
                }
            } else if (bare) {
                s->kind = Stmt::Kind::ForCond;
                auto forever = std::make_unique<Expr>();
                forever->kind = Expr::Kind::Bool;
                forever->pos = p;
                forever->bval = true;
                s->cond = std::move(forever);
            } else {
                s->kind = Stmt::Kind::ForCond;
                s->cond = parse_expr();
            }
            limit_ = saved_limit;
            while (match(Tok::Colon)) {
                bool runtime = match_ident("runtime");
                if (!match_ident("invariant"))
                    throw Error(cur().pos, "expected 'invariant' after ':'");
                size_t block = find_block_start();
                size_t invariant_limit = limit_;
                if (block != kNoLimit)
                    limit_ = block;
                s->invariants.push_back(parse_expr());
                s->invariants_runtime.push_back(runtime);
                limit_ = invariant_limit;
            }
            record_lit_stop_ = saved_stop;
            s->block = parse_control_body(p);
            return s;
        }

        if (match_ident("break")) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Break;
            s->pos = p;
            return s;
        }
        if (match_ident("continue")) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Continue;
            s->pos = p;
            return s;
        }

        if (at(Tok::LBrace)) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Block;
            s->pos = p;
            s->block = parse_block();
            return s;
        }

        ExprPtr lhs = parse_expr();
        if (at(Tok::Assign) || at(Tok::PlusEq) || at(Tok::MinusEq) || at(Tok::StarEq) ||
            at(Tok::SlashEq) || at(Tok::PercentEq)) {
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Assign;
            s->pos = p;
            switch (cur().kind) {
            case Tok::Assign:
                s->op = "=";
                break;
            case Tok::PlusEq:
                s->op = "+=";
                break;
            case Tok::MinusEq:
                s->op = "-=";
                break;
            case Tok::StarEq:
                s->op = "*=";
                break;
            case Tok::SlashEq:
                s->op = "/=";
                break;
            default:
                s->op = "%=";
                break;
            }
            advance();
            s->expr = std::move(lhs);
            s->rhs = parse_expr();
            return s;
        }
        if (at(Tok::PlusPlus) || at(Tok::MinusMinus)) {
            bool inc = at(Tok::PlusPlus);
            advance();
            auto one = std::make_unique<Expr>();
            one->kind = Expr::Kind::Int;
            one->pos = p;
            one->ival = 1;
            one->ty = t_i32();
            auto s = std::make_unique<Stmt>();
            s->kind = Stmt::Kind::Assign;
            s->pos = p;
            s->op = inc ? "+=" : "-=";
            s->expr = std::move(lhs);
            s->rhs = std::move(one);
            return s;
        }

        auto s = std::make_unique<Stmt>();
        s->kind = Stmt::Kind::Expr;
        s->pos = p;
        s->expr = std::move(lhs);
        return s;
    }

    std::unique_ptr<Function> parse_extern(bool pub) {
        Pos p = cur().pos;
        expect_ident("extern");
        expect(Tok::LParen, "'(' after extern");
        std::string convention = expect_ident("calling convention");
        if (convention != "C")
            throw Error(p, "only extern (C) is supported");
        expect(Tok::RParen, "')' after extern (C)");
        auto fn = std::make_unique<Function>();
        fn->pos = p;
        fn->pub = pub;
        fn->is_extern = true;
        fn->name = expect_decl_ident("extern function name");
        fn->params = parse_params();
        fn->ret = (at(Tok::Assign) || at(Tok::Arrow) || at(Tok::LBrace)) ? t_void()
                                                                        : parse_type();
        if (match(Tok::Assign)) {
            if (!at(Tok::Str))
                throw Error(cur().pos, "expected extern symbol string");
            fn->extern_symbol = cur().text;
            advance();
            return fn;
        }
        fn->is_extern = false;
        fn->c_abi = true;
        if (match(Tok::Arrow)) {
            fn->arrow = parse_expr();
        } else if (at(Tok::LBrace)) {
            fn->body = parse_block();
        } else {
            throw Error(cur().pos, "expected '=' before extern symbol or a C function body");
        }
        return fn;
    }

    std::unique_ptr<Function> parse_fn(bool pure, bool pub, bool method = false) {
        Pos p = cur().pos;
        expect_ident("fn");
        auto fn = std::make_unique<Function>();
        fn->pos = p;
        fn->pure = pure;
        fn->pub = pub;
        fn->name = expect_decl_ident("function name");

        std::vector<std::string> type_params;
        std::unordered_map<std::string, std::vector<TraitBound>> type_bounds;
        if (match(Tok::LBracket)) {
            while (!at(Tok::RBracket)) {
                if (at(Tok::End))
                    throw Error(cur().pos, "unterminated generic parameter list");
                std::string param = expect_decl_ident("type parameter name");
                type_params.push_back(param);
                if (at(Tok::Ident) && !is_ident("pub") && !is_ident("pure") && !is_ident("fn")) {
                    TraitBound bound;
                    bound.pos = cur().pos;
                    bound.name = expect_ident("trait bound");
                    if (match(Tok::LBracket)) {
                        while (!at(Tok::RBracket)) {
                            if (at(Tok::End))
                                throw Error(cur().pos, "unterminated trait bound arguments");
                            bound.args.push_back(parse_type());
                            if (!match(Tok::Comma))
                                break;
                        }
                        expect(Tok::RBracket, "']' after trait bound arguments");
                    }
                    type_bounds[param].push_back(std::move(bound));
                }
                if (!at(Tok::Comma) && !at(Tok::RBracket))
                    throw Error(cur().pos, "expected ',' or ']' after type parameter");
                match(Tok::Comma);
            }
            expect(Tok::RBracket, "']' after type parameters");
        }
        fn->type_params = type_params;
        fn->type_bounds = std::move(type_bounds);
        auto saved_type_params = type_params_;
        bool has_self = type_params_.count("Self") != 0;
        type_params_.clear();
        if (has_self)
            type_params_.insert("Self");
        for (auto& name : type_params)
            type_params_.insert(name);

        expect(Tok::LParen, "'(' after function name");
        while (!at(Tok::RParen)) {
            Param param;
            param.pos = cur().pos;
            param.name = expect_decl_ident("parameter name");
            if (method && fn->params.empty() && (at(Tok::Comma) || at(Tok::RParen)))
                param.type = t_param("Self");
            else
                param.type = parse_type();
            fn->params.push_back(std::move(param));
            if (!match(Tok::Comma))
                break;
        }
        expect(Tok::RParen, "')' after parameters");

        if (!at(Tok::Arrow) && !at(Tok::LBrace) && !at(Tok::Colon))
            fn->ret = parse_type();
        else
            fn->ret = t_void();

        size_t body_start = find_function_body_start();
        size_t saved_stop = record_lit_stop_;
        if (body_start != kNoLimit)
            record_lit_stop_ = body_start;
        parse_function_contracts(fn->contracts, p);
        record_lit_stop_ = saved_stop;

        if (match(Tok::Arrow)) {
            fn->arrow = parse_expr();
        } else {
            fn->body = parse_block();
        }
        type_params_ = std::move(saved_type_params);
        return fn;
    }

    std::vector<ExprPtr> parse_args() {
        std::vector<ExprPtr> args;
        expect(Tok::LParen, "'('");
        while (!at(Tok::RParen)) {
            args.push_back(parse_expr());
            if (!match(Tok::Comma))
                break;
        }
        expect(Tok::RParen, "')' after arguments");
        return args;
    }

    ExprPtr parse_static_if_expr() {
        Pos p = cur().pos;
        advance();
        ExprPtr e = parse_if_expr();
        e->static_if = true;
        e->pos = p;
        return e;
    }

    ExprPtr parse_if_expr() {
        Pos p = cur().pos;
        Pos indent = p;
        if (i_ > 0) {
            const Token& prev = tokens_[i_ - 1];
            if (prev.kind == Tok::Ident && prev.text == "else" && prev.pos.line == p.line)
                indent = prev.pos;
        }
        expect_ident("if");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::If;
        e->pos = p;
        size_t boundary = find_indented_body(indent);
        size_t saved_limit = limit_;
        if (boundary != kNoLimit)
            limit_ = boundary;
        size_t body_start = find_control_body_start();
        size_t saved_stop = record_lit_stop_;
        if (body_start != kNoLimit)
            record_lit_stop_ = body_start;
        e->cond = parse_expr();
        limit_ = saved_limit;
        record_lit_stop_ = saved_stop;
        e->then_e = make_block_expr(parse_control_body(indent), p);
        if (match_ident("else")) {
            if (is_ident("if")) {
                e->else_e = parse_if_expr();
            } else {
                e->else_e = make_block_expr(parse_control_body(indent), p);
            }
        }
        return e;
    }

    Pattern parse_pattern() {
        Pattern pat;
        pat.pos = cur().pos;
        if (is_ident("_")) {
            pat.wildcard = true;
            advance();
            return pat;
        }
        pat.ctor = expect_ident("pattern constructor");
        while (match(Tok::Dot))
            pat.ctor += "." + expect_ident("variant name after '.'");
        if (match(Tok::LParen)) {
            while (!at(Tok::RParen)) {
                PatternLiteral literal;
                if (at(Tok::Str)) {
                    literal.kind = 3;
                    literal.string = cur().text;
                    advance();
                    pat.binders.push_back("_");
                } else if (at(Tok::Float)) {
                    literal.kind = 4;
                    literal.floating = cur().fval;
                    advance();
                    pat.binders.push_back("_");
                } else if (at(Tok::Int) || (at(Tok::Minus) && at(1).kind == Tok::Int)) {
                    bool negative = false;
                    if (at(Tok::Minus)) {
                        negative = true;
                        advance();
                    }
                    literal.kind = 1;
                    literal.integer = negative ? -cur().ival : cur().ival;
                    advance();
                    pat.binders.push_back("_");
                } else if (is_ident("true") || is_ident("false")) {
                    literal.kind = 2;
                    literal.boolean = is_ident("true");
                    advance();
                    pat.binders.push_back("_");
                } else {
                    pat.binders.push_back(expect_decl_ident("pattern binding"));
                }
                pat.literals.push_back(std::move(literal));
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RParen, "')' after pattern bindings");
        }
        return pat;
    }

    ExprPtr parse_match_expr() {
        Pos p = cur().pos;
        expect_ident("match");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Match;
        e->pos = p;
        e->lhs = parse_expr();
        expect(Tok::LBrace, "'{' after match value");
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated match");
            MatchArm arm;
            arm.pat = parse_pattern();
            expect(Tok::Arrow, "'=>' in match arm");
            if (test_depth_ > 0 && is_ident("assert")) {
                auto body = std::make_unique<Block>();
                body->pos = cur().pos;
                body->stmts.push_back(parse_stmt());
                body->end = body->stmts.back()->end;
                arm.body = make_block_expr(std::move(body), arm.pat.pos);
            } else {
                arm.body = parse_expr();
            }
            e->arms.push_back(std::move(arm));
        }
        expect(Tok::RBrace, "'}' after match arms");
        return e;
    }

    ExprPtr parse_record_lit() {
        Pos p = cur().pos;
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::RecordLit;
        e->pos = p;
        e->text = expect_ident("type name");
        if (match(Tok::LBracket)) {
            std::vector<TypePtr> args;
            while (!at(Tok::RBracket)) {
                args.push_back(parse_type());
                if (!match(Tok::Comma))
                    break;
            }
            expect(Tok::RBracket, "']' after type arguments");
            auto ref = t_generic_ref(e->text, std::move(args));
            auto known = named_types_.find(e->text);
            if (known != named_types_.end())
                ref->base = known->second;
            e->lit_type = std::move(ref);
        }
        expect(Tok::LBrace, "'{' in record literal");
        auto known = named_types_.find(e->text);
        if (known != named_types_.end() && known->second->refinement) {
            if (!at(Tok::RBrace))
                e->args.push_back(parse_expr());
            expect(Tok::RBrace, "'}' after refinement value");
            return e;
        }
        while (!at(Tok::RBrace)) {
            if (at(Tok::End))
                throw Error(cur().pos, "unterminated record literal");
            e->names.push_back(expect_ident("field name"));
            expect(Tok::Assign, "'=' after field name");
            e->args.push_back(parse_expr());
            match(Tok::Comma);
        }
        expect(Tok::RBrace, "'}' after record fields");
        return e;
    }

    ExprPtr parse_lambda() {
        Pos p = cur().pos;
        expect_ident("fn");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Lambda;
        e->pos = p;
        expect(Tok::LParen, "'(' after 'fn'");
        while (!at(Tok::RParen)) {
            Param param;
            param.pos = cur().pos;
            param.name = expect_decl_ident("parameter name");
            if (!at(Tok::Comma) && !at(Tok::RParen))
                param.type = parse_type();
            e->params.push_back(std::move(param));
            if (!match(Tok::Comma))
                break;
        }
        expect(Tok::RParen, "')' after lambda parameters");
        if (!at(Tok::Arrow) && !at(Tok::LBrace))
            e->lambda_ret = parse_type();
        if (match(Tok::Arrow))
            e->arrow = parse_expr();
        else if (at(Tok::LBrace))
            e->block = parse_block();
        else
            throw Error(cur().pos, "expected '=>' or '{' after lambda parameters");
        return e;
    }

    static std::string interp_unescape(const std::string& raw) {
        std::string out;
        for (size_t i = 0; i < raw.size(); i++) {
            char c = raw[i];
            if (c != '\\' || i + 1 >= raw.size()) {
                out.push_back(c);
                continue;
            }
            char e = raw[++i];
            switch (e) {
            case 'n':
                out.push_back('\n');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case '0':
                out.push_back('\0');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '"':
                out.push_back('"');
                break;
            case 'x': {
                int value = 0;
                int digits = 0;
                while (digits < 2 && i + 1 < raw.size() &&
                       std::isxdigit(static_cast<unsigned char>(raw[i + 1]))) {
                    char h = raw[++i];
                    value *= 16;
                    value += std::isdigit(static_cast<unsigned char>(h))
                                 ? h - '0'
                                 : std::tolower(static_cast<unsigned char>(h)) - 'a' + 10;
                    digits++;
                }
                if (digits != 2)
                    throw Error(Pos{}, "invalid \\x escape in interpolated string");
                out.push_back(static_cast<char>(value));
                break;
            }
            default:
                out.push_back(e);
                break;
            }
        }
        return out;
    }

    static size_t find_interp_close(const std::string& raw, size_t start) {
        int depth = 1;
        bool in_string = false;
        for (size_t i = start; i < raw.size(); i++) {
            char c = raw[i];
            if (in_string) {
                if (c == '\\' && i + 1 < raw.size()) {
                    i++;
                    continue;
                }
                if (c == '"')
                    in_string = false;
                continue;
            }
            if (c == '"') {
                in_string = true;
                continue;
            }
            if (c == '{') {
                depth++;
                continue;
            }
            if (c == '}') {
                depth--;
                if (depth == 0)
                    return i;
            }
        }
        return std::string::npos;
    }

    static size_t find_interp_spec(const std::string& content) {
        int depth = 0;
        bool in_string = false;
        for (size_t i = 0; i < content.size(); i++) {
            char c = content[i];
            if (in_string) {
                if (c == '\\' && i + 1 < content.size()) {
                    i++;
                    continue;
                }
                if (c == '"')
                    in_string = false;
                continue;
            }
            if (c == '"') {
                in_string = true;
                continue;
            }
            if (c == '{' || c == '(' || c == '[') {
                depth++;
                continue;
            }
            if (c == '}' || c == ')' || c == ']') {
                depth--;
                continue;
            }
            if (c == ':' && depth == 0) {
                bool prev_colon = i > 0 && content[i - 1] == ':';
                bool next_colon = i + 1 < content.size() && content[i + 1] == ':';
                if (!prev_colon && !next_colon)
                    return i;
            }
        }
        return std::string::npos;
    }

    static std::string trim_copy(const std::string& value) {
        size_t a = value.find_first_not_of(" \t\r\n");
        if (a == std::string::npos)
            return "";
        size_t b = value.find_last_not_of(" \t\r\n");
        return value.substr(a, b - a + 1);
    }

    ExprPtr parse_interp() {
        Pos p = cur().pos;
        std::string raw = cur().text;
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Interp;
        e->pos = p;
        std::string literal;
        auto flush = [&]() {
            if (literal.empty())
                return;
            InterpPart part;
            part.text = interp_unescape(literal);
            e->interp.push_back(std::move(part));
            literal.clear();
        };

        for (size_t i = 0; i < raw.size();) {
            if (raw[i] == '{' && i + 1 < raw.size() && raw[i + 1] == '{') {
                literal.push_back('{');
                i += 2;
                continue;
            }
            if (raw[i] == '}' && i + 1 < raw.size() && raw[i + 1] == '}') {
                literal.push_back('}');
                i += 2;
                continue;
            }
            if (raw[i] == '{') {
                size_t close = find_interp_close(raw, i + 1);
                if (close == std::string::npos)
                    throw Error(p, "unterminated interpolation expression");
                flush();
                std::string content = raw.substr(i + 1, close - i - 1);
                size_t spec_at = find_interp_spec(content);
                std::string expr_text =
                    spec_at == std::string::npos ? content : content.substr(0, spec_at);
                InterpPart part;
                part.spec =
                    spec_at == std::string::npos ? "" : trim_copy(content.substr(spec_at + 1));
                expr_text = trim_copy(expr_text);
                if (expr_text.empty())
                    throw Error(p, "empty interpolation expression");
                Parser sub(lex(expr_text));
                part.expr = sub.expression();
                e->interp.push_back(std::move(part));
                i = close + 1;
                continue;
            }
            if (raw[i] == '\\' && i + 1 < raw.size()) {
                literal.push_back(raw[i]);
                literal.push_back(raw[i + 1]);
                i += 2;
                continue;
            }
            literal.push_back(raw[i]);
            i++;
        }
        flush();
        return e;
    }

    ExprPtr parse_cast() {
        Pos p = cur().pos;
        std::string keyword = cur().text;
        advance();
        expect(Tok::LBracket, "'[' after cast keyword");
        TypePtr target = parse_type();
        expect(Tok::RBracket, "']' after cast target type");
        expect(Tok::LParen, "'(' after cast target type");
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Cast;
        e->pos = p;
        e->op = keyword == "cast" ? "cast" : "trunc";
        e->ty = target;
        e->lhs = parse_expr();
        expect(Tok::RParen, "')' after cast value");
        return e;
    }

    ExprPtr parse_embed() {
        Pos p = cur().pos;
        advance();
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Embed;
        e->pos = p;
        if (match(Tok::LBracket)) {
            e->ty = parse_type();
            expect(Tok::RBracket, "']' after embed target type");
        }
        expect(Tok::LParen, "'(' after embed");
        if (!at(Tok::Str))
            throw Error(cur().pos, "embed requires a string literal path");
        e->text = cur().text;
        advance();
        expect(Tok::RParen, "')' after embed path");
        return e;
    }

    bool record_lit_ahead() const {
        if (cur().kind != Tok::Ident)
            return false;
        if (at(1).kind == Tok::LBrace) {
            if (record_lit_stop_ != kNoLimit && i_ + 1 == record_lit_stop_)
                return false;
            return true;
        }
        if (at(1).kind != Tok::LBracket)
            return false;
        int depth = 0;
        for (size_t k = 1;; k++) {
            Tok kind = at(k).kind;
            if (kind == Tok::End)
                return false;
            if (kind == Tok::LBracket)
                depth++;
            else if (kind == Tok::RBracket) {
                depth--;
                if (depth == 0) {
                    if (at(k + 1).kind != Tok::LBrace)
                        return false;
                    if (record_lit_stop_ != kNoLimit && i_ + k + 1 == record_lit_stop_)
                        return false;
                    return true;
                }
            }
        }
    }

    ExprPtr parse_primary() {
        Pos p = cur().pos;
        if (at(Tok::At))
            return parse_cfg_value();
        if (at(Tok::Dot) && at(1).kind == Tok::Ident) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Var;
            e->pos = p;
            e->variant_literal = true;
            advance();
            e->text = expect_ident("variant name after '.'");
            return e;
        }
        if (at(Tok::Int)) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Int;
            e->pos = p;
            e->ival = cur().ival;
            e->uval = cur().uval;
            e->unsigned_literal = cur().uval > static_cast<unsigned long long>(LLONG_MAX);
            advance();
            return e;
        }
        if (at(Tok::Str)) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::String;
            e->pos = p;
            e->text = cur().text;
            advance();
            return e;
        }
        if (at(Tok::Float)) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Float;
            e->pos = p;
            e->fval = cur().fval;
            advance();
            return e;
        }
        if (at(Tok::InterpStr))
            return parse_interp();
        if (at(Tok::Ident)) {
            if ((is_ident("cast") || is_ident("trunc") || is_ident("truncate")) &&
                at(1).kind == Tok::LBracket)
                return parse_cast();
            if (is_ident("embed") && (at(1).kind == Tok::LParen || at(1).kind == Tok::LBracket))
                return parse_embed();
            if (is_ident("true") || is_ident("false")) {
                auto e = std::make_unique<Expr>();
                e->kind = Expr::Kind::Bool;
                e->pos = p;
                e->bval = is_ident("true");
                advance();
                return e;
            }
            if (is_ident("static") && at(1).kind == Tok::Ident && at(1).text == "if")
                return parse_static_if_expr();
            if (is_ident("if"))
                return parse_if_expr();
            if (is_ident("match"))
                return parse_match_expr();
            if (is_ident("fn"))
                return parse_lambda();
            if (record_lit_ahead()) {
                auto rt = named_types_.find(cur().text);
                bool uppercase =
                    !cur().text.empty() && std::isupper(static_cast<unsigned char>(cur().text[0]));
                bool known = rt != named_types_.end();
                bool record_like = known && (rt->second->kind == Type::Kind::Record ||
                                             rt->second->kind == Type::Kind::ExternRecord);
                bool generic_like = known && !rt->second->type_params.empty();
                if (record_like || generic_like || uppercase || imported_names_.count(cur().text))
                    return parse_record_lit();
            }
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Var;
            e->pos = p;
            e->text = cur().text;
            advance();
            return e;
        }
        if (match(Tok::LParen)) {
            ExprPtr e = parse_expr();
            expect(Tok::RParen, "')'");
            return e;
        }
        if (at(Tok::LBrace)) {
            return make_block_expr(parse_block(), p);
        }
        if (match(Tok::LBracket)) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::List;
            e->pos = p;
            if (match(Tok::RBracket))
                return e;
            if (match(Tok::Colon)) {
                e->map_literal = true;
                expect(Tok::RBracket, "']' after empty map literal");
                return e;
            }
            ExprPtr first = parse_expr();
            if (match(Tok::Colon)) {
                e->map_literal = true;
                e->args.push_back(std::move(first));
                e->args.push_back(parse_expr());
                while (match(Tok::Comma)) {
                    if (at(Tok::RBracket))
                        break;
                    e->args.push_back(parse_expr());
                    expect(Tok::Colon, "':' after map key");
                    e->args.push_back(parse_expr());
                }
            } else {
                e->args.push_back(std::move(first));
                while (match(Tok::Comma)) {
                    if (at(Tok::RBracket))
                        break;
                    e->args.push_back(parse_expr());
                }
            }
            expect(Tok::RBracket, "']' after list literal");
            return e;
        }
        throw Error(cur().pos, "expected an expression");
    }

    ExprPtr parse_postfix() {
        ExprPtr e = parse_primary();
        for (;;) {
            if (match(Tok::ColonColon)) {
                if (e->kind != Expr::Kind::Var)
                    throw Error(cur().pos, "qualified name must start with a module");
                e->text += "::" + expect_ident("name after '::'");
                continue;
            }
            if (at(Tok::LParen)) {
                auto call = std::make_unique<Expr>();
                call->kind = Expr::Kind::Call;
                call->pos = e->pos;
                if (e->kind == Expr::Kind::Field) {
                    auto is_pascal = [](const std::string& s) {
                        return !s.empty() &&
                               std::isupper(static_cast<unsigned char>(s[0]));
                    };
                    bool qualified_type =
                        e->lhs && e->lhs->kind == Expr::Kind::Var &&
                        (is_pascal(e->lhs->text) || named_types_.count(e->lhs->text) ||
                         imported_names_.count(e->lhs->text)) &&
                        is_pascal(e->text);
                    if (!qualified_type) {
                        auto recv = std::move(e->lhs);
                        auto callee = std::make_unique<Expr>();
                        callee->kind = Expr::Kind::Var;
                        callee->pos = e->pos;
                        callee->text = e->text;
                        call->lhs = std::move(callee);
                        call->method_call = true;
                        call->args = parse_args();
                        call->args.insert(call->args.begin(), std::move(recv));
                    } else {
                        call->lhs = std::move(e);
                        call->args = parse_args();
                    }
                } else {
                    call->lhs = std::move(e);
                    call->args = parse_args();
                }
                e = std::move(call);
                continue;
            }
            if (match(Tok::Dot)) {
                auto field = std::make_unique<Expr>();
                field->kind = Expr::Kind::Field;
                field->pos = e->pos;
                field->text = expect_ident("field name");
                field->lhs = std::move(e);
                e = std::move(field);
                continue;
            }
            if (match(Tok::LBracket)) {
                auto index = std::make_unique<Expr>();
                index->kind = Expr::Kind::Index;
                index->pos = e->pos;
                index->lhs = std::move(e);
                index->rhs = parse_expr();
                expect(Tok::RBracket, "']' after index");
                e = std::move(index);
                continue;
            }
            if (match(Tok::Question)) {
                auto attempt = std::make_unique<Expr>();
                attempt->kind = Expr::Kind::Try;
                attempt->pos = e->pos;
                attempt->lhs = std::move(e);
                e = std::move(attempt);
                continue;
            }
            break;
        }
        return e;
    }

    ExprPtr parse_unary() {
        if (at(Tok::Minus) || at(Tok::Bang) || at(Tok::Tilde)) {
            Pos p = cur().pos;
            std::string op = at(Tok::Minus) ? "-" : (at(Tok::Bang) ? "!" : "~");
            advance();
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Unary;
            e->pos = p;
            e->op = op;
            e->lhs = parse_unary();
            return e;
        }
        return parse_postfix();
    }

    ExprPtr make_binary(std::string op, ExprPtr l, ExprPtr r, Pos p) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Binary;
        e->pos = l ? l->pos : p;
        e->op = std::move(op);
        e->lhs = std::move(l);
        e->rhs = std::move(r);
        return e;
    }

    ExprPtr parse_multiplicative() {
        ExprPtr l = parse_unary();
        while (at(Tok::Star) || at(Tok::Slash) || at(Tok::Percent)) {
            Pos p = cur().pos;
            std::string op = at(Tok::Star) ? "*" : (at(Tok::Slash) ? "/" : "%");
            advance();
            l = make_binary(op, std::move(l), parse_unary(), p);
        }
        return l;
    }

    ExprPtr parse_additive() {
        ExprPtr l = parse_multiplicative();
        while (at(Tok::Plus) || at(Tok::Minus)) {
            Pos p = cur().pos;
            std::string op = at(Tok::Plus) ? "+" : "-";
            advance();
            l = make_binary(op, std::move(l), parse_multiplicative(), p);
        }
        return l;
    }

    ExprPtr parse_shift() {
        ExprPtr l = parse_additive();
        while (at(Tok::Shl) || at(Tok::Shr)) {
            Pos p = cur().pos;
            std::string op = at(Tok::Shl) ? "<<" : ">>";
            advance();
            l = make_binary(op, std::move(l), parse_additive(), p);
        }
        return l;
    }

    ExprPtr parse_comparison() {
        ExprPtr l = parse_shift();
        while (at(Tok::Lt) || at(Tok::Le) || at(Tok::Gt) || at(Tok::Ge)) {
            Pos p = cur().pos;
            std::string op;
            switch (cur().kind) {
            case Tok::Lt:
                op = "<";
                break;
            case Tok::Le:
                op = "<=";
                break;
            case Tok::Gt:
                op = ">";
                break;
            default:
                op = ">=";
                break;
            }
            advance();
            l = make_binary(op, std::move(l), parse_shift(), p);
        }
        return l;
    }

    ExprPtr parse_is() {
        ExprPtr l = parse_comparison();
        if (match_ident("is")) {
            auto e = std::make_unique<Expr>();
            e->kind = Expr::Kind::Is;
            e->pos = l->pos;
            e->lhs = std::move(l);
            e->pattern = parse_pattern();
            return e;
        }
        return l;
    }

    ExprPtr parse_equality() {
        ExprPtr l = parse_is();
        while (at(Tok::EqEq) || at(Tok::NotEq)) {
            Pos p = cur().pos;
            std::string op = at(Tok::EqEq) ? "==" : "!=";
            advance();
            l = make_binary(op, std::move(l), parse_is(), p);
        }
        return l;
    }

    ExprPtr parse_bitand() {
        ExprPtr l = parse_equality();
        while (at(Tok::Amp)) {
            Pos p = cur().pos;
            advance();
            l = make_binary("&", std::move(l), parse_equality(), p);
        }
        return l;
    }

    ExprPtr parse_bitxor() {
        ExprPtr l = parse_bitand();
        while (at(Tok::Caret)) {
            Pos p = cur().pos;
            advance();
            l = make_binary("^", std::move(l), parse_bitand(), p);
        }
        return l;
    }

    ExprPtr parse_bitor() {
        ExprPtr l = parse_bitxor();
        while (at(Tok::Pipe)) {
            Pos p = cur().pos;
            advance();
            l = make_binary("|", std::move(l), parse_bitxor(), p);
        }
        return l;
    }

    ExprPtr parse_and() {
        ExprPtr l = parse_bitor();
        while (at(Tok::AndAnd)) {
            Pos p = cur().pos;
            advance();
            l = make_binary("&&", std::move(l), parse_bitor(), p);
        }
        return l;
    }

    ExprPtr parse_or() {
        ExprPtr l = parse_and();
        while (at(Tok::OrOr)) {
            Pos p = cur().pos;
            advance();
            l = make_binary("||", std::move(l), parse_and(), p);
        }
        return l;
    }

    ExprPtr parse_expr() {
        ExprPtr e = parse_or();
        if (e && i_ > 0)
            e->end = tokens_[i_ - 1].end;
        return e;
    }
};

} // namespace

Program parse_program(const std::string& src) {
    Parser p(lex(src));
    return p.program();
}

} // namespace haze
