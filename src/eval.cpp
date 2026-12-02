#include "haze.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace haze {

namespace {

struct ConstValue {
    enum class Kind { Int, UInt, Float, Bool, String };
    Kind kind = Kind::Int;
    long long integer = 0;
    unsigned long long uinteger = 0;
    double floating = 0.0;
    bool boolean = false;
    std::string string;

    static ConstValue from_int(long long v) {
        ConstValue c;
        c.kind = Kind::Int;
        c.integer = v;
        return c;
    }
    static ConstValue from_uint(unsigned long long v) {
        ConstValue c;
        c.kind = Kind::UInt;
        c.uinteger = v;
        return c;
    }
    static ConstValue from_float(double v) {
        ConstValue c;
        c.kind = Kind::Float;
        c.floating = v;
        return c;
    }
    static ConstValue from_bool(bool v) {
        ConstValue c;
        c.kind = Kind::Bool;
        c.boolean = v;
        return c;
    }
    static ConstValue from_string(std::string v) {
        ConstValue c;
        c.kind = Kind::String;
        c.string = std::move(v);
        return c;
    }
};

using Env = std::unordered_map<std::string, ConstValue>;

struct Flow {
    std::optional<ConstValue> value;
    bool known = true;
    bool returned = false;
    bool broke = false;
    bool continued = false;
};

class Evaluator {
public:
    explicit Evaluator(Program& program) : program_(program) {
        for (auto& fn : program_.functions)
            functions_[fn->name] = fn.get();
    }

    void run() {
        bool progress = true;
        while (progress) {
            progress = false;
            for (auto& g : program_.globals) {
                if (globals_.count(g.name))
                    continue;
                Env env = globals_;
                fold_expr(*g.expr, env);
                if (auto v = eval_expr(*g.expr, env)) {
                    globals_[g.name] = *v;
                    set_const(*g.expr, *v);
                    progress = true;
                }
            }
        }

        for (auto& fn : program_.functions) {
            if (!fn->type_params.empty())
                continue;
            check_definition_contracts(*fn);
            Env env = globals_;
            for (auto& p : fn->params)
                env.erase(p.name);
            if (fn->arrow)
                fold_expr(*fn->arrow, env);
            if (fn->body)
                fold_block(*fn->body, env);
        }
    }

private:
    static constexpr int kMaxDepth = 512;
    static constexpr long long kMaxIterations = 100000;

    Program& program_;
    std::unordered_map<std::string, Function*> functions_;
    Env globals_;

    static bool is_int(const ConstValue& v) {
        return v.kind == ConstValue::Kind::Int || v.kind == ConstValue::Kind::UInt;
    }
    static bool is_bool(const ConstValue& v) {
        return v.kind == ConstValue::Kind::Bool;
    }

    static void set_const(Expr& e, const ConstValue& v) {
        e.lhs.reset();
        e.rhs.reset();
        e.cond.reset();
        e.then_e.reset();
        e.else_e.reset();
        e.arrow.reset();
        e.args.clear();
        e.names.clear();
        e.arms.clear();
        e.params.clear();
        e.block.reset();
        switch (v.kind) {
        case ConstValue::Kind::Int:
            e.kind = Expr::Kind::Int;
            e.ival = v.integer;
            e.uval = static_cast<unsigned long long>(v.integer);
            e.unsigned_literal = false;
            break;
        case ConstValue::Kind::UInt:
            e.kind = Expr::Kind::Int;
            e.uval = v.uinteger;
            e.ival = static_cast<long long>(v.uinteger);
            e.unsigned_literal = v.uinteger > static_cast<unsigned long long>(LLONG_MAX);
            break;
        case ConstValue::Kind::Float:
            e.kind = Expr::Kind::Float;
            e.fval = v.floating;
            break;
        case ConstValue::Kind::Bool:
            e.kind = Expr::Kind::Bool;
            e.bval = v.boolean;
            break;
        case ConstValue::Kind::String:
            e.kind = Expr::Kind::String;
            e.text = v.string;
            break;
        }
    }

    std::optional<ConstValue> eval_expr(const Expr& e, const Env& env, int depth = 0) {
        if (depth > kMaxDepth)
            return std::nullopt;
        switch (e.kind) {
        case Expr::Kind::Int:
            if (e.unsigned_literal)
                return ConstValue::from_uint(e.uval);
            return ConstValue::from_int(e.ival);
        case Expr::Kind::Float:
            return ConstValue::from_float(e.fval);
        case Expr::Kind::Bool:
            return ConstValue::from_bool(e.bval);
        case Expr::Kind::String:
            return ConstValue::from_string(e.text);
        case Expr::Kind::Var: {
            auto it = env.find(e.text);
            if (it == env.end())
                return std::nullopt;
            return it->second;
        }
        case Expr::Kind::Unary: {
            auto a = eval_expr(*e.lhs, env, depth + 1);
            if (!a)
                return std::nullopt;
            if (e.op == "-") {
                if (a->kind == ConstValue::Kind::Int)
                    return ConstValue::from_int(-a->integer);
                if (a->kind == ConstValue::Kind::Float)
                    return ConstValue::from_float(-a->floating);
                return std::nullopt;
            }
            if (!is_bool(*a))
                return std::nullopt;
            return ConstValue::from_bool(!a->boolean);
        }
        case Expr::Kind::Cast: {
            auto a = eval_expr(*e.lhs, env, depth + 1);
            if (!a || !e.ty)
                return std::nullopt;
            if (e.ty->kind == Type::Kind::F64) {
                if (a->kind == ConstValue::Kind::Float)
                    return *a;
                if (is_int(*a)) {
                    double v = a->kind == ConstValue::Kind::UInt
                                   ? static_cast<double>(a->uinteger)
                                   : static_cast<double>(a->integer);
                    return ConstValue::from_float(v);
                }
                return std::nullopt;
            }
            if (a->kind == ConstValue::Kind::Float) {
                if (!haze::is_int(e.ty))
                    return std::nullopt;
                long long v = static_cast<long long>(a->floating);
                return ConstValue::from_int(truncate_int(v, e.ty));
            }
            if (!is_int(*a) || !haze::is_int(e.ty))
                return std::nullopt;
            bool target_unsigned = e.ty->kind == Type::Kind::U8 ||
                                   e.ty->kind == Type::Kind::U16 ||
                                   e.ty->kind == Type::Kind::U32 ||
                                   e.ty->kind == Type::Kind::U64;
            unsigned long long raw = a->kind == ConstValue::Kind::UInt
                                         ? a->uinteger
                                         : static_cast<unsigned long long>(a->integer);
            if (target_unsigned) {
                if (e.ty->kind == Type::Kind::U8)
                    raw = static_cast<unsigned char>(raw);
                else if (e.ty->kind == Type::Kind::U16)
                    raw = static_cast<unsigned short>(raw);
                else if (e.ty->kind == Type::Kind::U32)
                    raw = static_cast<unsigned int>(raw);
                return ConstValue::from_uint(raw);
            }
            return ConstValue::from_int(truncate_int(static_cast<long long>(raw), e.ty));
        }
        case Expr::Kind::Binary:
            return eval_binary(e, env, depth + 1);
        case Expr::Kind::Call:
            return eval_call(e, env, depth + 1);
        case Expr::Kind::If: {
            auto c = eval_expr(*e.cond, env, depth + 1);
            if (!c || !is_bool(*c))
                return std::nullopt;
            if (c->boolean) {
                if (e.then_e->kind == Expr::Kind::Block) {
                    Env inner = env;
                    Flow f = eval_block(*e.then_e->block, inner, depth + 1);
                    if (!f.known || f.returned || f.broke || f.continued)
                        return std::nullopt;
                    return f.value;
                }
                return eval_expr(*e.then_e, env, depth + 1);
            }
            if (!e.else_e)
                return std::nullopt;
            if (e.else_e->kind == Expr::Kind::Block) {
                Env inner = env;
                Flow f = eval_block(*e.else_e->block, inner, depth + 1);
                if (!f.known || f.returned || f.broke || f.continued)
                    return std::nullopt;
                return f.value;
            }
            return eval_expr(*e.else_e, env, depth + 1);
        }
        case Expr::Kind::Block: {
            Env inner = env;
            Flow f = eval_block(*e.block, inner, depth + 1);
            if (!f.known || f.returned || f.broke || f.continued)
                return std::nullopt;
            return f.value;
        }
        default:
            return std::nullopt;
        }
    }

    Flow eval_expr_flow(const Expr& e, Env& env, int depth) {
        if (e.kind == Expr::Kind::Block)
            return eval_block(*e.block, env, depth + 1);
        if (e.kind == Expr::Kind::If) {
            auto c = eval_expr(*e.cond, env, depth + 1);
            if (!c || !is_bool(*c)) {
                Flow flow;
                flow.known = false;
                return flow;
            }
            const Expr* branch = nullptr;
            if (c->boolean)
                branch = e.then_e.get();
            else
                branch = e.else_e.get();
            if (!branch) {
                Flow flow;
                flow.known = true;
                return flow;
            }
            if (branch->kind == Expr::Kind::Block)
                return eval_block(*branch->block, env, depth + 1);
            Flow flow;
            flow.value = eval_expr(*branch, env, depth + 1);
            return flow;
        }
        Flow flow;
        flow.value = eval_expr(e, env, depth + 1);
        return flow;
    }

    std::optional<ConstValue> eval_binary(const Expr& e, const Env& env, int depth) {
        if (e.op == "&&" || e.op == "||") {
            auto a = eval_expr(*e.lhs, env, depth + 1);
            if (!a || !is_bool(*a))
                return std::nullopt;
            if (e.op == "&&" && !a->boolean)
                return ConstValue::from_bool(false);
            if (e.op == "||" && a->boolean)
                return ConstValue::from_bool(true);
            auto b = eval_expr(*e.rhs, env, depth + 1);
            if (!b || !is_bool(*b))
                return std::nullopt;
            return ConstValue::from_bool(b->boolean);
        }

        auto a = eval_expr(*e.lhs, env, depth + 1);
        auto b = eval_expr(*e.rhs, env, depth + 1);
        if (!a || !b)
            return std::nullopt;

        if (e.op == "==" || e.op == "!=") {
            bool eq = false;
            if (is_int(*a) && is_int(*b)) {
                if (a->kind == ConstValue::Kind::UInt || b->kind == ConstValue::Kind::UInt) {
                    unsigned long long x = a->kind == ConstValue::Kind::UInt
                                               ? a->uinteger
                                               : static_cast<unsigned long long>(a->integer);
                    unsigned long long y = b->kind == ConstValue::Kind::UInt
                                               ? b->uinteger
                                               : static_cast<unsigned long long>(b->integer);
                    eq = x == y;
                } else {
                    eq = a->integer == b->integer;
                }
            } else if ((is_int(*a) || a->kind == ConstValue::Kind::Float) &&
                       (is_int(*b) || b->kind == ConstValue::Kind::Float)) {
                double x = a->kind == ConstValue::Kind::Float
                               ? a->floating
                               : (a->kind == ConstValue::Kind::UInt
                                      ? static_cast<double>(a->uinteger)
                                      : static_cast<double>(a->integer));
                double y = b->kind == ConstValue::Kind::Float
                               ? b->floating
                               : (b->kind == ConstValue::Kind::UInt
                                      ? static_cast<double>(b->uinteger)
                                      : static_cast<double>(b->integer));
                eq = x == y;
            } else if (is_bool(*a) && is_bool(*b))
                eq = a->boolean == b->boolean;
            else if (a->kind == ConstValue::Kind::String &&
                     b->kind == ConstValue::Kind::String)
                eq = a->string == b->string;
            else
                return std::nullopt;
            return ConstValue::from_bool(e.op == "==" ? eq : !eq);
        }

        if ((a->kind == ConstValue::Kind::Float || b->kind == ConstValue::Kind::Float) &&
            (is_int(*a) || a->kind == ConstValue::Kind::Float) &&
            (is_int(*b) || b->kind == ConstValue::Kind::Float)) {
            double x = a->kind == ConstValue::Kind::Float
                           ? a->floating
                           : (a->kind == ConstValue::Kind::UInt
                                  ? static_cast<double>(a->uinteger)
                                  : static_cast<double>(a->integer));
            double y = b->kind == ConstValue::Kind::Float
                           ? b->floating
                           : (b->kind == ConstValue::Kind::UInt
                                  ? static_cast<double>(b->uinteger)
                                  : static_cast<double>(b->integer));
            if (e.op == "+")
                return ConstValue::from_float(x + y);
            if (e.op == "-")
                return ConstValue::from_float(x - y);
            if (e.op == "*")
                return ConstValue::from_float(x * y);
            if (e.op == "/")
                return ConstValue::from_float(x / y);
            if (e.op == "<")
                return ConstValue::from_bool(x < y);
            if (e.op == "<=")
                return ConstValue::from_bool(x <= y);
            if (e.op == ">")
                return ConstValue::from_bool(x > y);
            if (e.op == ">=")
                return ConstValue::from_bool(x >= y);
            return std::nullopt;
        }

        if (!is_int(*a) || !is_int(*b))
            return std::nullopt;

        if (a->kind == ConstValue::Kind::UInt || b->kind == ConstValue::Kind::UInt) {
            unsigned long long x = a->kind == ConstValue::Kind::UInt
                                       ? a->uinteger
                                       : static_cast<unsigned long long>(a->integer);
            unsigned long long y = b->kind == ConstValue::Kind::UInt
                                       ? b->uinteger
                                       : static_cast<unsigned long long>(b->integer);
            if (e.op == "+")
                return ConstValue::from_uint(x + y);
            if (e.op == "-")
                return ConstValue::from_uint(x - y);
            if (e.op == "*")
                return ConstValue::from_uint(x * y);
            if (e.op == "/") {
                if (y == 0)
                    throw Error(e.pos, "division by zero");
                return ConstValue::from_uint(x / y);
            }
            if (e.op == "%") {
                if (y == 0)
                    throw Error(e.pos, "remainder by zero");
                return ConstValue::from_uint(x % y);
            }
            if (e.op == "<")
                return ConstValue::from_bool(x < y);
            if (e.op == "<=")
                return ConstValue::from_bool(x <= y);
            if (e.op == ">")
                return ConstValue::from_bool(x > y);
            if (e.op == ">=")
                return ConstValue::from_bool(x >= y);
            return std::nullopt;
        }

        long long x = a->integer;
        long long y = b->integer;
        if (e.op == "+")
            return ConstValue::from_int(x + y);
        if (e.op == "-")
            return ConstValue::from_int(x - y);
        if (e.op == "*")
            return ConstValue::from_int(x * y);
        if (e.op == "/") {
            if (y == 0)
                throw Error(e.pos, "division by zero");
            return ConstValue::from_int(x / y);
        }
        if (e.op == "%") {
            if (y == 0)
                throw Error(e.pos, "remainder by zero");
            return ConstValue::from_int(x % y);
        }
        if (e.op == "<")
            return ConstValue::from_bool(x < y);
        if (e.op == "<=")
            return ConstValue::from_bool(x <= y);
        if (e.op == ">")
            return ConstValue::from_bool(x > y);
        if (e.op == ">=")
            return ConstValue::from_bool(x >= y);
        return std::nullopt;
    }

    std::optional<ConstValue> eval_call(const Expr& e, const Env& env, int depth) {
        if (e.lhs->kind != Expr::Kind::Var)
            return std::nullopt;
        auto it = functions_.find(e.lhs->text);
        if (it == functions_.end())
            return std::nullopt;
        Function& fn = *it->second;
        if (!fn.type_params.empty())
            return std::nullopt;

        std::vector<ConstValue> args;
        for (auto& arg : e.args) {
            auto v = eval_expr(*arg, env, depth + 1);
            if (!v)
                return std::nullopt;
            args.push_back(*v);
        }
        if (args.size() != fn.params.size())
            return std::nullopt;

        Env call_env = globals_;
        for (size_t i = 0; i < args.size(); i++)
            call_env[fn.params[i].name] = args[i];

        if (!check_contracts(fn, Contract::Kind::Pre, call_env, std::nullopt, depth + 1))
            return std::nullopt;

        if (!fn.pure)
            return std::nullopt;

        return eval_pure_function(fn, call_env, depth + 1);
    }

    std::optional<ConstValue> eval_pure_function(Function& fn, Env& env, int depth) {
        if (depth > kMaxDepth)
            return std::nullopt;

        std::optional<ConstValue> result;
        if (fn.arrow) {
            result = eval_expr(*fn.arrow, env, depth + 1);
        } else if (fn.body) {
            Flow flow = eval_block(*fn.body, env, depth + 1);
            if (!flow.known)
                return std::nullopt;
            result = flow.value;
        } else {
            return std::nullopt;
        }
        if (!result)
            return std::nullopt;

        Env post_env = env;
        for (auto& c : fn.contracts) {
            if (c.kind == Contract::Kind::Post && !c.result_name.empty())
                post_env[c.result_name] = *result;
        }
        if (!check_contracts(fn, Contract::Kind::Post, post_env, result, depth + 1))
            return std::nullopt;
        return result;
    }

    bool check_contracts(const Function& fn, Contract::Kind kind, Env& env,
                         const std::optional<ConstValue>& result, int depth) {
        for (auto& c : fn.contracts) {
            if (c.kind != kind)
                continue;
            Env clause_env = env;
            if (kind == Contract::Kind::Post && !c.result_name.empty() && result)
                clause_env[c.result_name] = *result;
            auto v = eval_expr(*c.expr, clause_env, depth + 1);
            if (!v || !is_bool(*v))
                return false;
            if (!v->boolean) {
                std::string message = kind == Contract::Kind::Pre
                                          ? "precondition failed at compile time"
                                          : "postcondition failed at compile time";
                throw Error(c.expr->pos, message);
            }
        }
        return true;
    }

    void check_definition_contracts(Function& fn) {
        Env env = globals_;
        for (auto& p : fn.params)
            env.erase(p.name);
        std::vector<Contract> kept;
        for (auto& c : fn.contracts) {
            Env clause_env = env;
            if (!c.result_name.empty())
                clause_env.erase(c.result_name);
            fold_expr(*c.expr, clause_env);
            auto v = eval_expr(*c.expr, clause_env);
            if (v && is_bool(*v)) {
                if (!v->boolean) {
                    std::string message = c.kind == Contract::Kind::Pre
                                              ? "precondition failed at compile time"
                                              : "postcondition failed at compile time";
                    throw Error(c.expr->pos, message);
                }
                continue;
            }
            kept.push_back(std::move(c));
        }
        fn.contracts = std::move(kept);
    }

    void check_invariants(Stmt& s, const Env& env) {
        std::vector<ExprPtr> kept;
        for (auto& inv : s.invariants) {
            Env local = env;
            fold_expr(*inv, local);
            auto v = eval_expr(*inv, local);
            if (v && is_bool(*v)) {
                if (!v->boolean)
                    throw Error(inv->pos, "loop invariant failed at compile time");
                continue;
            }
            kept.push_back(std::move(inv));
        }
        s.invariants = std::move(kept);
    }

    void fold_block(Block& b, Env& env) {
        for (auto& s : b.stmts)
            fold_stmt(*s, env);
    }

    void fold_stmt(Stmt& s, Env& env) {
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var:
            fold_expr(*s.expr, env);
            if (s.kind == Stmt::Kind::Let) {
                if (auto v = eval_expr(*s.expr, env))
                    env[s.name] = *v;
                else
                    env.erase(s.name);
            } else {
                env.erase(s.name);
            }
            break;
        case Stmt::Kind::Assign:
            fold_expr(*s.rhs, env);
            break;
        case Stmt::Kind::Return:
            if (s.expr)
                fold_expr(*s.expr, env);
            break;
        case Stmt::Kind::Assert:
            fold_expr(*s.expr, env);
            break;
        case Stmt::Kind::ForRange:
            fold_expr(*s.lo, env);
            fold_expr(*s.hi, env);
            {
                Env inner = env;
                inner.erase(s.name);
                check_invariants(s, inner);
                fold_block(*s.block, inner);
            }
            break;
        case Stmt::Kind::ForIn:
            fold_expr(*s.expr, env);
            {
                Env inner = env;
                inner.erase(s.name);
                check_invariants(s, inner);
                fold_block(*s.block, inner);
            }
            break;
        case Stmt::Kind::ForCond:
            fold_expr(*s.cond, env);
            check_invariants(s, env);
            {
                Env inner = env;
                fold_block(*s.block, inner);
            }
            break;
        case Stmt::Kind::Block: {
            Env inner = env;
            fold_block(*s.block, inner);
            break;
        }
        case Stmt::Kind::Expr:
            fold_expr(*s.expr, env);
            break;
        case Stmt::Kind::Break:
        case Stmt::Kind::Continue:
            break;
        }
    }

    void fold_expr(Expr& e, Env& env) {
        switch (e.kind) {
        case Expr::Kind::Unary:
            fold_expr(*e.lhs, env);
            break;
        case Expr::Kind::Binary:
            fold_expr(*e.lhs, env);
            if (e.op == "&&" || e.op == "||") {
                auto lhs = eval_expr(*e.lhs, env);
                bool needs_rhs = true;
                if (lhs && is_bool(*lhs))
                    needs_rhs = e.op == "&&" ? lhs->boolean : !lhs->boolean;
                if (needs_rhs)
                    fold_expr(*e.rhs, env);
            } else {
                fold_expr(*e.rhs, env);
            }
            break;
        case Expr::Kind::Call:
            for (auto& a : e.args)
                fold_expr(*a, env);
            break;
        case Expr::Kind::If: {
            fold_expr(*e.cond, env);
            auto cond = eval_expr(*e.cond, env);
            if (cond && is_bool(*cond)) {
                if (cond->boolean)
                    fold_expr(*e.then_e, env);
                else if (e.else_e)
                    fold_expr(*e.else_e, env);
            } else {
                fold_expr(*e.then_e, env);
                if (e.else_e)
                    fold_expr(*e.else_e, env);
            }
            break;
        }
        case Expr::Kind::Match:
            fold_expr(*e.lhs, env);
            for (auto& arm : e.arms) {
                Env arm_env = env;
                for (auto& binder : arm.pat.binders)
                    if (binder != "_")
                        arm_env.erase(binder);
                if (arm.body)
                    fold_expr(*arm.body, arm_env);
            }
            break;
        case Expr::Kind::Block: {
            Env inner = env;
            fold_block(*e.block, inner);
            break;
        }
        case Expr::Kind::List:
            for (auto& a : e.args)
                fold_expr(*a, env);
            break;
        case Expr::Kind::RecordLit:
            for (auto& a : e.args)
                fold_expr(*a, env);
            break;
        case Expr::Kind::Field:
            fold_expr(*e.lhs, env);
            break;
        case Expr::Kind::Index:
            fold_expr(*e.lhs, env);
            fold_expr(*e.rhs, env);
            break;
        case Expr::Kind::Lambda:
            break;
        default:
            break;
        }

        if (auto v = eval_expr(e, env))
            set_const(e, *v);
    }

    Flow eval_block(const Block& b, Env& env, int depth) {
        struct Saved {
            std::string name;
            bool present = false;
            ConstValue value;
        };
        std::vector<Saved> saved;
        for (auto& s : b.stmts) {
            if (s->kind != Stmt::Kind::Let && s->kind != Stmt::Kind::Var)
                continue;
            Saved entry;
            entry.name = s->name;
            auto it = env.find(s->name);
            if (it != env.end()) {
                entry.present = true;
                entry.value = it->second;
            }
            saved.push_back(std::move(entry));
        }

        Flow flow;
        for (auto& s : b.stmts) {
            Flow stmt = eval_stmt(*s, env, depth + 1);
            if (!stmt.known) {
                flow.known = false;
                break;
            }
            if (stmt.value)
                flow.value = stmt.value;
            if (stmt.returned || stmt.broke || stmt.continued) {
                flow.returned = stmt.returned;
                flow.broke = stmt.broke;
                flow.continued = stmt.continued;
                break;
            }
        }

        for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
            if (it->present)
                env[it->name] = it->value;
            else
                env.erase(it->name);
        }
        return flow;
    }

    Flow eval_stmt(const Stmt& s, Env& env, int depth) {
        Flow flow;
        if (depth > kMaxDepth) {
            flow.known = false;
            return flow;
        }
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var: {
            auto v = eval_expr(*s.expr, env, depth + 1);
            if (v) {
                env[s.name] = *v;
                flow.value = v;
            } else {
                env.erase(s.name);
                flow.value.reset();
            }
            break;
        }
        case Stmt::Kind::Assign: {
            auto v = eval_expr(*s.rhs, env, depth + 1);
            if (s.expr->kind != Expr::Kind::Var) {
                flow.known = false;
                break;
            }
            if (!v) {
                env.erase(s.expr->text);
                break;
            }
            auto old = env.find(s.expr->text);
            if (s.op == "=") {
                env[s.expr->text] = *v;
            } else if (old != env.end() && is_int(old->second) && is_int(*v)) {
                long long a = old->second.integer;
                long long b = v->integer;
                if (s.op == "+=")
                    old->second.integer = a + b;
                else if (s.op == "-=")
                    old->second.integer = a - b;
                else if (s.op == "*=")
                    old->second.integer = a * b;
                else if (s.op == "/=" && b != 0)
                    old->second.integer = a / b;
                else if (s.op == "%=" && b != 0)
                    old->second.integer = a % b;
                else
                    env.erase(s.expr->text);
                if (env.count(s.expr->text))
                    flow.value = env[s.expr->text];
            } else {
                env.erase(s.expr->text);
            }
            break;
        }
        case Stmt::Kind::Return:
            if (s.expr)
                flow.value = eval_expr(*s.expr, env, depth + 1);
            flow.returned = true;
            break;
        case Stmt::Kind::Assert:
            eval_expr(*s.expr, env, depth + 1);
            break;
        case Stmt::Kind::Expr:
            flow = eval_expr_flow(*s.expr, env, depth + 1);
            break;
        case Stmt::Kind::Block: {
            Flow inner = eval_block(*s.block, env, depth + 1);
            flow = inner;
            break;
        }
        case Stmt::Kind::ForRange: {
            auto lo = eval_expr(*s.lo, env, depth + 1);
            auto hi = eval_expr(*s.hi, env, depth + 1);
            if (!lo || !hi || !is_int(*lo) || !is_int(*hi)) {
                flow.known = false;
                return flow;
            }
            if (hi->integer - lo->integer > kMaxIterations) {
                flow.known = false;
                return flow;
            }
            std::optional<ConstValue> previous;
            auto previous_it = env.find(s.name);
            if (previous_it != env.end())
                previous = previous_it->second;
            bool exited = false;
            for (long long i = lo->integer; i < hi->integer; i++) {
                env[s.name] = ConstValue::from_int(i);
                for (auto& inv : s.invariants) {
                    auto v = eval_expr(*inv, env, depth + 1);
                    if (!v || !is_bool(*v)) {
                        flow.known = false;
                        return flow;
                    }
                    if (!v->boolean)
                        throw Error(inv->pos, "loop invariant failed at compile time");
                }
                Flow inner = eval_block(*s.block, env, depth + 1);
                if (!inner.known) {
                    flow.known = false;
                    return flow;
                }
                if (inner.returned) {
                    flow = inner;
                    return flow;
                }
                if (inner.broke) {
                    exited = true;
                    break;
                }
                if (inner.continued)
                    continue;
            }
            if (!exited) {
                for (auto& inv : s.invariants) {
                    env[s.name] = ConstValue::from_int(hi->integer);
                    auto v = eval_expr(*inv, env, depth + 1);
                    if (!v || !is_bool(*v)) {
                        flow.known = false;
                        return flow;
                    }
                    if (!v->boolean)
                        throw Error(inv->pos, "loop invariant failed at compile time");
                }
            }
            if (previous)
                env[s.name] = *previous;
            else
                env.erase(s.name);
            break;
        }
        case Stmt::Kind::ForIn:
            flow.known = false;
            break;
        case Stmt::Kind::ForCond: {
            long long iterations = 0;
            for (;;) {
                auto c = eval_expr(*s.cond, env, depth + 1);
                if (!c || !is_bool(*c)) {
                    flow.known = false;
                    return flow;
                }
                for (auto& inv : s.invariants) {
                    auto v = eval_expr(*inv, env, depth + 1);
                    if (!v || !is_bool(*v)) {
                        flow.known = false;
                        return flow;
                    }
                    if (!v->boolean)
                        throw Error(inv->pos, "loop invariant failed at compile time");
                }
                if (!c->boolean)
                    break;
                if (++iterations > kMaxIterations) {
                    flow.known = false;
                    return flow;
                }
                Flow inner = eval_block(*s.block, env, depth + 1);
                if (!inner.known) {
                    flow.known = false;
                    return flow;
                }
                if (inner.returned) {
                    flow = inner;
                    return flow;
                }
                if (inner.broke)
                    break;
            }
            break;
        }
        case Stmt::Kind::Break:
            flow.broke = true;
            break;
        case Stmt::Kind::Continue:
            flow.continued = true;
            break;
        }
        return flow;
    }
};

} // namespace

void fold_program(Program& program) {
    Evaluator evaluator(program);
    evaluator.run();
}

} // namespace haze
