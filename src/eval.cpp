#include "haze.h"

#include <climits>
#include <cmath>
#include <functional>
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
                if (g.type && g.type->refinement)
                    check_refined_value(g.type, *g.expr, env, g.pos, false);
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
            current_fn_ = fn.get();
            Env env = globals_;
            for (auto& p : fn->params)
                env.erase(p.name);
            if (fn->arrow) {
                fold_expr(*fn->arrow, env);
                check_refined_value(fn->ret, *fn->arrow, env, fn->arrow->pos, false);
                check_postconditions(*fn, env, eval_expr(*fn->arrow, env));
            }
            if (fn->body) {
                Env definition_env = env;
                fold_block(*fn->body, env);
                check_definition_postconditions(*fn, definition_env);
            }
            current_fn_ = nullptr;
        }
    }

private:
    static constexpr int kMaxDepth = 512;
    static constexpr long long kMaxIterations = 100000;

    Program& program_;
    Function* current_fn_ = nullptr;
    int invariant_depth_ = 0;
    std::unordered_map<std::string, Function*> functions_;
    Env globals_;
    std::vector<std::vector<const Stmt*>> defer_scopes_;

    static bool is_int(const ConstValue& v) {
        return v.kind == ConstValue::Kind::Int || v.kind == ConstValue::Kind::UInt;
    }
    static bool is_bool(const ConstValue& v) {
        return v.kind == ConstValue::Kind::Bool;
    }
    static int int_width(const TypePtr& t) {
        if (!t)
            return 64;
        switch (t->kind) {
        case Type::Kind::I8:
        case Type::Kind::U8:
            return 8;
        case Type::Kind::I16:
        case Type::Kind::U16:
            return 16;
        case Type::Kind::I32:
        case Type::Kind::U32:
            return 32;
        default:
            return 64;
        }
    }
    static unsigned long long mask_bits(unsigned long long v, int bits) {
        if (bits >= 64)
            return v;
        return v & ((1ULL << bits) - 1);
    }
    static long long sign_extend_bits(unsigned long long v, int bits) {
        if (bits >= 64)
            return static_cast<long long>(v);
        unsigned long long mask = (1ULL << bits) - 1;
        v &= mask;
        if (v & (1ULL << (bits - 1)))
            v |= ~mask;
        return static_cast<long long>(v);
    }
    static unsigned long long value_bits(const ConstValue& v, const TypePtr& t) {
        unsigned long long raw = v.kind == ConstValue::Kind::UInt
                                     ? v.uinteger
                                     : static_cast<unsigned long long>(v.integer);
        return mask_bits(raw, int_width(t));
    }
    static ConstValue value_from_bits(unsigned long long raw, const TypePtr& t) {
        int bits = int_width(t);
        raw = mask_bits(raw, bits);
        if (t && is_unsigned_int(t))
            return ConstValue::from_uint(raw);
        return ConstValue::from_int(sign_extend_bits(raw, bits));
    }
    static ConstValue normalize_value(const ConstValue& v, const TypePtr& t) {
        if (t && haze::is_int(t) && is_int(v))
            return value_from_bits(value_bits(v, t), t);
        return v;
    }
    static std::optional<long long> iteration_value(const ConstValue& v) {
        if (v.kind == ConstValue::Kind::Int)
            return v.integer;
        if (v.kind == ConstValue::Kind::UInt &&
            v.uinteger <= static_cast<unsigned long long>(LLONG_MAX))
            return static_cast<long long>(v.uinteger);
        return std::nullopt;
    }
    static TypePtr result_int_type(const Expr& e) {
        if (e.operand_type && haze::is_int(e.operand_type))
            return e.operand_type;
        if (e.ty && haze::is_int(e.ty))
            return e.ty;
        return nullptr;
    }
    static std::string value_text(const ConstValue& v) {
        switch (v.kind) {
        case ConstValue::Kind::Int:
            return std::to_string(v.integer);
        case ConstValue::Kind::UInt:
            return std::to_string(v.uinteger);
        case ConstValue::Kind::Float: {
            std::string s = std::to_string(v.floating);
            while (s.size() > 1 && s.back() == '0')
                s.pop_back();
            if (!s.empty() && s.back() == '.')
                s.pop_back();
            return s;
        }
        case ConstValue::Kind::Bool:
            return v.boolean ? "true" : "false";
        case ConstValue::Kind::String:
            return "\"" + v.string + "\"";
        }
        return "?";
    }
    static void collect_vars(const Expr& e, std::vector<std::string>& out) {
        switch (e.kind) {
        case Expr::Kind::Var:
            out.push_back(e.text);
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Field:
        case Expr::Kind::Cast:
        case Expr::Kind::Try:
            if (e.lhs)
                collect_vars(*e.lhs, out);
            break;
        case Expr::Kind::Embed:
            break;
        case Expr::Kind::Is:
            if (e.lhs)
                collect_vars(*e.lhs, out);
            break;
        case Expr::Kind::Binary:
        case Expr::Kind::Index:
        case Expr::Kind::Assign:
            if (e.lhs)
                collect_vars(*e.lhs, out);
            if (e.rhs)
                collect_vars(*e.rhs, out);
            break;
        case Expr::Kind::Call:
            if (e.lhs)
                collect_vars(*e.lhs, out);
            for (auto& arg : e.args)
                if (arg)
                    collect_vars(*arg, out);
            break;
        default:
            break;
        }
    }
    static void collect_conjuncts(const Expr& e, std::vector<const Expr*>& out) {
        if (e.kind == Expr::Kind::Binary && e.op == "&&" && e.lhs && e.rhs) {
            collect_conjuncts(*e.lhs, out);
            collect_conjuncts(*e.rhs, out);
        } else {
            out.push_back(&e);
        }
    }
    static std::string unknown_text(const std::vector<const Expr*>& unknown) {
        std::string all;
        for (auto* inv : unknown) {
            std::vector<const Expr*> leaves;
            collect_conjuncts(*inv, leaves);
            for (auto* leaf : leaves) {
                if (!all.empty())
                    all += " or ";
                all += "`" + expr_to_string(*leaf) + "`";
            }
        }
        return all;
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
                if (a->kind == ConstValue::Kind::Int) {
                    if (e.ty && haze::is_int(e.ty))
                        return value_from_bits(0 - value_bits(*a, e.ty), e.ty);
                    return ConstValue::from_int(
                        static_cast<long long>(0ULL - static_cast<unsigned long long>(a->integer)));
                }
                if (a->kind == ConstValue::Kind::Float)
                    return ConstValue::from_float(-a->floating);
                return std::nullopt;
            }
            if (e.op == "~") {
                if (!is_int(*a) || !e.ty || !haze::is_int(e.ty))
                    return std::nullopt;
                return value_from_bits(~value_bits(*a, e.ty), e.ty);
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
                    double v = a->kind == ConstValue::Kind::UInt ? static_cast<double>(a->uinteger)
                                                                 : static_cast<double>(a->integer);
                    return ConstValue::from_float(v);
                }
                return std::nullopt;
            }
            if (a->kind == ConstValue::Kind::Float) {
                if (!haze::is_int(e.ty))
                    return std::nullopt;
                if (!std::isfinite(a->floating))
                    return std::nullopt;
                if (a->floating < -9223372036854775808.0 || a->floating >= 9223372036854775808.0)
                    return std::nullopt;
                long long v = static_cast<long long>(a->floating);
                return value_from_bits(static_cast<unsigned long long>(v), e.ty);
            }
            if (!is_int(*a) || !haze::is_int(e.ty))
                return std::nullopt;
            bool target_unsigned = e.ty->kind == Type::Kind::U8 || e.ty->kind == Type::Kind::U16 ||
                                   e.ty->kind == Type::Kind::U32 || e.ty->kind == Type::Kind::U64;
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
                TypePtr it = result_int_type(e);
                if (it) {
                    eq = value_bits(*a, it) == value_bits(*b, it);
                } else if (a->kind == ConstValue::Kind::UInt || b->kind == ConstValue::Kind::UInt) {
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
                double x =
                    a->kind == ConstValue::Kind::Float
                        ? a->floating
                        : (a->kind == ConstValue::Kind::UInt ? static_cast<double>(a->uinteger)
                                                             : static_cast<double>(a->integer));
                double y =
                    b->kind == ConstValue::Kind::Float
                        ? b->floating
                        : (b->kind == ConstValue::Kind::UInt ? static_cast<double>(b->uinteger)
                                                             : static_cast<double>(b->integer));
                eq = x == y;
            } else if (is_bool(*a) && is_bool(*b))
                eq = a->boolean == b->boolean;
            else if (a->kind == ConstValue::Kind::String && b->kind == ConstValue::Kind::String)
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
                           : (a->kind == ConstValue::Kind::UInt ? static_cast<double>(a->uinteger)
                                                                : static_cast<double>(a->integer));
            double y = b->kind == ConstValue::Kind::Float
                           ? b->floating
                           : (b->kind == ConstValue::Kind::UInt ? static_cast<double>(b->uinteger)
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

        TypePtr ty = result_int_type(e);
        if (!ty)
            return std::nullopt;
        int bits = int_width(ty);
        bool uns = is_unsigned_int(ty);
        unsigned long long x = value_bits(*a, ty);
        unsigned long long y = value_bits(*b, ty);

        if (e.op == "<" || e.op == "<=" || e.op == ">" || e.op == ">=") {
            bool result = false;
            if (uns) {
                if (e.op == "<")
                    result = x < y;
                else if (e.op == "<=")
                    result = x <= y;
                else if (e.op == ">")
                    result = x > y;
                else
                    result = x >= y;
            } else {
                long long sx = sign_extend_bits(x, bits);
                long long sy = sign_extend_bits(y, bits);
                if (e.op == "<")
                    result = sx < sy;
                else if (e.op == "<=")
                    result = sx <= sy;
                else if (e.op == ">")
                    result = sx > sy;
                else
                    result = sx >= sy;
            }
            return ConstValue::from_bool(result);
        }

        if (e.op == "&" || e.op == "|" || e.op == "^") {
            unsigned long long r = e.op == "&" ? (x & y) : (e.op == "|" ? (x | y) : (x ^ y));
            return value_from_bits(r, ty);
        }

        if (e.op == "<<" || e.op == ">>") {
            unsigned long long count = y & static_cast<unsigned long long>(bits - 1);
            unsigned long long r = 0;
            if (e.op == "<<") {
                r = x << count;
            } else if (uns || count == 0) {
                r = x >> count;
            } else {
                r = x >> count;
                if ((x >> (bits - 1)) & 1ULL)
                    r |= ~0ULL << (bits - count);
            }
            return value_from_bits(r, ty);
        }

        if (e.op == "+")
            return value_from_bits(x + y, ty);
        if (e.op == "-")
            return value_from_bits(x - y, ty);
        if (e.op == "*")
            return value_from_bits(x * y, ty);

        if (e.op == "/" || e.op == "%") {
            if (y == 0) {
                if (e.op == "/")
                    throw Error(e.pos, "division by zero").at(e.end);
                throw Error(e.pos, "remainder by zero").at(e.end);
            }
            unsigned long long r = 0;
            if (uns) {
                r = e.op == "/" ? x / y : x % y;
            } else {
                long long sx = sign_extend_bits(x, bits);
                long long sy = sign_extend_bits(y, bits);
                long long min_value = bits >= 64 ? LLONG_MIN : -(1LL << (bits - 1));
                if (sx == min_value && sy == -1) {
                    if (e.op == "/")
                        throw Error(e.pos, "integer division overflow").at(e.end);
                    r = 0;
                } else {
                    r = static_cast<unsigned long long>(e.op == "/" ? sx / sy : sx % sy);
                }
            }
            return value_from_bits(r, ty);
        }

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
        bool all_known = true;
        for (auto& arg : e.args) {
            auto v = eval_expr(*arg, env, depth + 1);
            if (!v) {
                all_known = false;
                continue;
            }
            args.push_back(*v);
        }
        if (!all_known) {
            if (invariant_depth_ > 0)
                return std::nullopt;
            for (size_t i = 0; i < e.args.size() && i < fn.params.size(); i++) {
                const TypePtr& pt = fn.params[i].type;
                if (pt && pt->refinement && !(e.args[i]->ty && same_type(pt, e.args[i]->ty)))
                    throw Error(e.args[i]->pos, "normal construction of '" + type_name(pt) +
                                                    "' requires a compile-time "
                                                    "constant; use checked "
                                                    "construction '?'");
            }
            return std::nullopt;
        }
        if (args.size() != fn.params.size())
            return std::nullopt;

        Env call_env = globals_;
        for (size_t i = 0; i < args.size(); i++)
            call_env[fn.params[i].name] = args[i];

        for (size_t i = 0; i < args.size(); i++) {
            const TypePtr& pt = fn.params[i].type;
            if (!pt || !pt->refinement || pt->invariants.empty())
                continue;
            Env inv_env = call_env;
            inv_env["self"] = args[i];
            auto check = eval_type_invariants_detail(pt, inv_env);
            if (check.result && !*check.result) {
                const Expr* leaf = check.failed.empty()
                                       ? nullptr
                                       : first_false_leaf(*check.failed.front(), inv_env);
                Error err("invariant not satisfied", e.args[i]->pos);
                err.at(e.args[i]->end);
                for (auto* inv : check.failed)
                    err.label(inv->pos, inv->end, "required by this invariant");
                err.primary_message =
                    leaf ? explain_false(*leaf, inv_env)
                         : "argument violates the invariant of '" + type_name(pt) + "'";
                throw err;
            }
            if (!check.result && !(e.args[i]->ty && same_type(pt, e.args[i]->ty))) {
                Error err("cannot establish invariant", e.args[i]->pos);
                err.at(e.args[i]->end);
                std::string all = unknown_text(check.unknown);
                for (auto* inv : check.unknown)
                    err.label(inv->pos, inv->end, "required by this invariant");
                err.primary_message = "cannot prove invariant for parameter '" + fn.params[i].name +
                                      "`" + (all.empty() ? "" : " (" + all + ")");
                for (auto& note : type_notes(pt, nullptr))
                    err.note(note);
                throw err;
            }
        }

        if (!check_contracts(fn, Contract::Kind::Pre, call_env, std::nullopt, depth + 1))
            return std::nullopt;

        if (!fn.pure)
            return std::nullopt;

        return eval_pure_function(fn, call_env, depth + 1);
    }

    std::optional<ConstValue> eval_pure_function(Function& fn, Env& env, int depth) {
        if (depth > kMaxDepth)
            return std::nullopt;

        struct FnGuard {
            Function** slot;
            Function* saved;
            ~FnGuard() {
                *slot = saved;
            }
        } guard{&current_fn_, current_fn_};
        current_fn_ = &fn;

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
            if (c.runtime || c.kind != kind)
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
                const Expr* leaf = first_false_leaf(*c.expr, clause_env);
                throw Error(c.expr->pos, message)
                    .at(c.expr->end)
                    .primary(leaf ? explain_false(*leaf, clause_env)
                                  : "this contract does not hold");
            }
        }
        return true;
    }

    void check_postconditions(Function& fn, Env env, const std::optional<ConstValue>& result) {
        for (auto& c : fn.contracts)
            if (c.kind == Contract::Kind::Post && !c.runtime) {
                check_contracts(fn, Contract::Kind::Post, env, result, 0);
                return;
            }
    }

    void check_definition_postconditions(Function& fn, Env env) {
        bool has_post = false;
        for (auto& c : fn.contracts)
            if (c.kind == Contract::Kind::Post && !c.runtime)
                has_post = true;
        if (!has_post || !fn.body)
            return;

        Flow flow = eval_block(*fn.body, env, 0);
        if (!flow.known)
            return;

        std::optional<ConstValue> result;
        if (fn.ret && fn.ret->kind != Type::Kind::Void)
            result = flow.value;
        check_postconditions(fn, env, result);
    }

    void check_definition_contracts(Function& fn) {
        Env env = globals_;
        for (auto& p : fn.params)
            env.erase(p.name);
        std::vector<Contract> kept;
        for (auto& c : fn.contracts) {
            if (c.runtime) {
                // Checked when the program runs; keep for codegen.
                kept.push_back(std::move(c));
                continue;
            }
            Env clause_env = env;
            if (!c.result_name.empty())
                clause_env.erase(c.result_name);
            auto v = eval_expr(*c.expr, clause_env);
            if (!v || !is_bool(*v)) {
                fold_expr(*c.expr, clause_env);
                v = eval_expr(*c.expr, clause_env);
            }
            if (v && is_bool(*v)) {
                if (!v->boolean) {
                    std::string message = c.kind == Contract::Kind::Pre
                                              ? "precondition failed at compile time"
                                              : "postcondition failed at compile time";
                    const Expr* leaf = first_false_leaf(*c.expr, clause_env);
                    throw Error(c.expr->pos, message)
                        .at(c.expr->end)
                        .primary(leaf ? explain_false(*leaf, clause_env)
                                      : "this contract does not hold");
                }
                continue;
            }
            kept.push_back(std::move(c));
        }
        fn.contracts = std::move(kept);
    }

    void check_invariants(Stmt& s, const Env& env) {
        std::vector<ExprPtr> kept;
        std::vector<bool> kept_runtime;
        for (size_t i = 0; i < s.invariants.size(); i++) {
            ExprPtr& inv = s.invariants[i];
            bool runtime = i < s.invariants_runtime.size() && s.invariants_runtime[i];
            if (runtime) {
                // A `runtime` invariant is checked when the loop runs; it is
                // neither folded away nor rejected here.
                kept.push_back(std::move(inv));
                kept_runtime.push_back(true);
                continue;
            }
            Env local = env;
            auto v = eval_expr(*inv, local);
            if (!v || !is_bool(*v)) {
                fold_expr(*inv, local);
                v = eval_expr(*inv, local);
            }
            if (v && is_bool(*v)) {
                if (!v->boolean) {
                    const Expr* leaf = first_false_leaf(*inv, local);
                    throw Error(inv->pos, "loop invariant failed at compile time")
                        .at(inv->end)
                        .primary(leaf ? explain_false(*leaf, local)
                                      : "the loop invariant does not hold");
                }
                continue;
            }
            kept.push_back(std::move(inv));
            kept_runtime.push_back(false);
        }
        s.invariants = std::move(kept);
        s.invariants_runtime = std::move(kept_runtime);
    }

    void warn(Pos p, const std::string& message) {
        for (auto& w : program_.warnings)
            if (w.pos.line == p.line && w.pos.col == p.col && w.message == message)
                return;
        program_.warnings.push_back(Warning{p, message});
    }

    struct InvariantCheck {
        std::optional<bool> result;
        std::vector<const Expr*> failed;
        std::vector<const Expr*> unknown;
    };

    InvariantCheck eval_type_invariants_detail(const TypePtr& type, const Env& env) {
        struct DepthGuard {
            int& depth;
            explicit DepthGuard(int& d) : depth(d) {
                ++depth;
            }
            ~DepthGuard() {
                --depth;
            }
        } guard(invariant_depth_);
        InvariantCheck check;
        for (auto& inv : type->invariants) {
            auto v = eval_expr(*inv, env);
            if (!v || !is_bool(*v)) {
                check.unknown.push_back(inv.get());
                continue;
            }
            if (!v->boolean)
                check.failed.push_back(inv.get());
        }
        if (!check.failed.empty())
            check.result = false;
        else if (!check.unknown.empty())
            check.result = std::nullopt;
        else
            check.result = true;
        return check;
    }

    std::optional<bool> eval_type_invariants(const TypePtr& type, const Env& env) {
        return eval_type_invariants_detail(type, env).result;
    }

    const Expr* first_false_leaf(const Expr& e, const Env& env, int depth = 0) {
        if (depth > 64)
            return &e;
        if (e.kind == Expr::Kind::Binary && e.op == "&&") {
            if (e.lhs) {
                auto l = eval_expr(*e.lhs, env);
                if (l && is_bool(*l) && !l->boolean)
                    return first_false_leaf(*e.lhs, env, depth + 1);
            }
            if (e.rhs) {
                auto r = eval_expr(*e.rhs, env);
                if (r && is_bool(*r) && !r->boolean)
                    return first_false_leaf(*e.rhs, env, depth + 1);
            }
        }
        return &e;
    }

    std::string explain_false(const Expr& e, const Env& env) {
        if (e.kind == Expr::Kind::Binary && (e.op == ">" || e.op == ">=" || e.op == "<" ||
                                             e.op == "<=" || e.op == "==" || e.op == "!=")) {
            auto l = e.lhs ? eval_expr(*e.lhs, env) : std::nullopt;
            auto r = e.rhs ? eval_expr(*e.rhs, env) : std::nullopt;
            bool rhs_literal =
                e.rhs && (e.rhs->kind == Expr::Kind::Int || e.rhs->kind == Expr::Kind::Float ||
                          e.rhs->kind == Expr::Kind::Bool || e.rhs->kind == Expr::Kind::String);
            if (l && r && !rhs_literal)
                return "`" + expr_to_string(*e.lhs) + "` is " + value_text(*l) + " and `" +
                       expr_to_string(*e.rhs) + "` is " + value_text(*r) + ", but `" +
                       expr_to_string(e) + "` must hold";
            if (l)
                return "`" + expr_to_string(*e.lhs) + "` is " + value_text(*l) + ", but `" +
                       expr_to_string(e) + "` must hold";
            if (r)
                return "`" + expr_to_string(*e.rhs) + "` is " + value_text(*r) + ", but `" +
                       expr_to_string(e) + "` must hold";
        }
        if (e.kind == Expr::Kind::Call)
            return "`" + expr_to_string(e) + "` is false";
        return "`" + expr_to_string(e) + "` does not hold";
    }

    std::vector<std::string> type_notes(const TypePtr& type, const Expr* record) {
        std::vector<std::string> notes;
        std::unordered_map<std::string, std::vector<std::string>> groups;
        if (record && record->ty && record->ty->kind == Type::Kind::Record) {
            for (auto& field : record->ty->fields) {
                if (!field.type || !field.type->has_invariants())
                    continue;
                bool present = record->names.empty();
                for (auto& name : record->names)
                    if (name == field.name)
                        present = true;
                if (!present)
                    continue;
                groups[type_name(field.type)].push_back("`" + field.name + "`");
            }
        } else if (type && type->has_invariants()) {
            groups[type_name(type)].push_back("the value");
        }
        for (auto& entry : groups) {
            std::string names;
            for (size_t i = 0; i < entry.second.size(); i++) {
                if (i)
                    names += i + 1 == entry.second.size() ? " and " : ", ";
                names += entry.second[i];
            }
            const TypePtr* found = nullptr;
            if (record && record->ty) {
                for (auto& field : record->ty->fields)
                    if (field.type && type_name(field.type) == entry.first) {
                        found = &field.type;
                        break;
                    }
            }
            if (!found && type && type_name(type) == entry.first)
                found = &type;
            std::string guarantees;
            if (found && *found) {
                for (auto& inv : (*found)->invariants) {
                    if (!guarantees.empty())
                        guarantees += " and ";
                    guarantees += "`" + expr_to_string(*inv) + "`";
                }
            }
            if (guarantees.empty())
                notes.push_back(names + " are `" + entry.first + "`");
            else
                notes.push_back(names + " are `" + entry.first + "`, which only guarantees " +
                                guarantees);
        }
        return notes;
    }

    void check_refined_value(const TypePtr& type, const Expr& value, const Env& env, Pos p,
                             bool checked) {
        (void)p;
        if (!type || !type->refinement || type->invariants.empty())
            return;
        auto v = eval_expr(value, env);
        if (!v) {
            if (checked)
                return;
            if (value.ty && same_type(type, value.ty))
                return;
            throw Error(value.pos, "normal construction of '" + type_name(type) +
                                       "' requires a compile-time constant; use checked "
                                       "construction '?'")
                .at(value.end);
        }
        Env inv_env = env;
        inv_env["self"] = *v;
        auto check = eval_type_invariants_detail(type, inv_env);
        if (check.result && !*check.result) {
            const Expr* leaf =
                check.failed.empty() ? nullptr : first_false_leaf(*check.failed.front(), inv_env);
            Error err("invariant not satisfied", value.pos);
            err.at(value.end);
            for (auto* inv : check.failed)
                err.label(inv->pos, inv->end, "required by this invariant");
            if (leaf)
                err.primary_message = explain_false(*leaf, inv_env);
            else
                err.primary_message = "invariant for '" + type_name(type) + "' does not hold";
            throw err;
        }
        if (!check.result && !checked && !(value.ty && same_type(type, value.ty))) {
            Error err("cannot establish invariant", value.pos);
            err.at(value.end);
            std::string all = unknown_text(check.unknown);
            for (auto* inv : check.unknown)
                err.label(inv->pos, inv->end, "required by this invariant");
            err.primary_message = "cannot prove " + (all.empty() ? "the invariant" : all);
            for (auto& note : type_notes(type, &value))
                err.note(note);
            if (value.kind == Expr::Kind::RecordLit)
                err.hint("use checked construction: `" + expr_to_string(value) + "?`");
            throw err;
        }
    }

    void check_record_literal(Expr& e, const Env& env) {
        if (!e.ty)
            return;
        std::unordered_map<std::string, ConstValue> field_values;
        bool all_known = true;
        for (size_t i = 0; i < e.args.size(); i++) {
            auto v = eval_expr(*e.args[i], env);
            if (v && i < e.names.size())
                field_values[e.names[i]] = *v;
            if (!v)
                all_known = false;
        }

        if (e.ty->refinement) {
            auto v = e.args.size() == 1 ? eval_expr(*e.args[0], env) : std::nullopt;
            if (v) {
                Env inv_env = env;
                inv_env["self"] = *v;
                auto check = eval_type_invariants_detail(e.ty, inv_env);
                if (check.result && !*check.result) {
                    const Expr* leaf = check.failed.empty()
                                           ? nullptr
                                           : first_false_leaf(*check.failed.front(), inv_env);
                    const Expr& primary = e.args.size() == 1 ? *e.args[0] : e;
                    Error err("invariant not satisfied", primary.pos);
                    err.at(primary.end);
                    for (auto* inv : check.failed)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message =
                        leaf ? explain_false(*leaf, inv_env)
                             : "invariant for '" + type_name(e.ty) + "' does not hold";
                    throw err;
                }
                if (check.result)
                    e.const_verified = true;
                else if (!e.checked_construction) {
                    const Expr& primary = e.args.size() == 1 ? *e.args[0] : e;
                    Error err("cannot establish invariant", primary.pos);
                    err.at(primary.end);
                    std::string all = unknown_text(check.unknown);
                    for (auto* inv : check.unknown)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message = "cannot prove " + (all.empty() ? "the invariant" : all);
                    for (auto& note : type_notes(e.ty, &e))
                        err.note(note);
                    err.hint("use checked construction: `" + expr_to_string(e) + "?`");
                    throw err;
                }
            } else if (!e.checked_construction) {
                if (!(e.args.size() == 1 && e.args[0]->ty && same_type(e.ty, e.args[0]->ty))) {
                    const Expr& primary = e.args.size() == 1 ? *e.args[0] : e;
                    throw Error(primary.pos, "normal construction of '" + type_name(e.ty) +
                                                 "' requires a compile-time constant; use checked "
                                                 "construction '?'")
                        .at(primary.end);
                }
                e.const_verified = true;
            } else if (e.args.size() == 1 && e.args[0]->ty && same_type(e.ty, e.args[0]->ty)) {
                e.const_verified = true;
            }
            if (e.checked_construction && e.const_verified)
                warn(e.pos, "redundant '?' check: construction can be verified at "
                            "compile time");
            return;
        }

        if (e.ty->kind != Type::Kind::Record)
            return;

        bool field_check_pending = false;
        for (size_t i = 0; i < e.args.size(); i++) {
            const Field* field = nullptr;
            if (i < e.names.size())
                for (auto& f : e.ty->fields)
                    if (f.name == e.names[i])
                        field = &f;
            if (!field || !field->type->has_invariants())
                continue;
            bool already = e.args[i]->ty && same_type(field->type, e.args[i]->ty);
            auto it = field_values.find(field->name);
            if (it != field_values.end()) {
                Env inv_env = env;
                inv_env["self"] = it->second;
                auto check = eval_type_invariants_detail(field->type, inv_env);
                if (check.result && !*check.result) {
                    const Expr* leaf = check.failed.empty()
                                           ? nullptr
                                           : first_false_leaf(*check.failed.front(), inv_env);
                    Error err("invariant not satisfied", e.args[i]->pos);
                    err.at(e.args[i]->end);
                    for (auto* inv : check.failed)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message =
                        leaf ? explain_false(*leaf, inv_env)
                             : "invariant for field '" + field->name + "' does not hold";
                    throw err;
                }
                if (!check.result && !e.checked_construction && !already) {
                    Error err("cannot establish invariant", e.args[i]->pos);
                    err.at(e.args[i]->end);
                    std::string all = unknown_text(check.unknown);
                    for (auto* inv : check.unknown)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message = "cannot prove invariant for field `" + field->name + "`" +
                                          (all.empty() ? "" : " (" + all + ")");
                    for (auto& note : type_notes(field->type, nullptr))
                        err.note(note);
                    if (e.args[i]->kind == Expr::Kind::RecordLit)
                        err.hint("use checked construction: `" + expr_to_string(*e.args[i]) + "?`");
                    throw err;
                }
                if (!check.result && e.checked_construction && !already)
                    field_check_pending = true;
            } else if (!already && !e.checked_construction) {
                throw Error(e.args[i]->pos, "normal construction requires a "
                                            "compile-time constant for field '" +
                                                field->name + "'; use checked construction '?'")
                    .at(e.args[i]->end);
            } else if (!already) {
                field_check_pending = true;
            }
        }

        if (e.ty->has_invariants()) {
            if (!all_known) {
                if (!e.checked_construction) {
                    Error err("cannot establish invariant", e.pos);
                    err.at(e.end);
                    std::vector<const Expr*> unknown;
                    for (auto& inv : e.ty->invariants) {
                        unknown.push_back(inv.get());
                        err.label(inv->pos, inv->end, "required by this invariant");
                    }
                    std::string all = unknown_text(unknown);
                    err.primary_message = "cannot prove " + (all.empty() ? "the invariant" : all);
                    for (auto& note : type_notes(e.ty, &e))
                        err.note(note);
                    err.hint("use checked construction: `" + expr_to_string(e) + "?`");
                    throw err;
                }
            } else {
                Env inv_env = env;
                for (auto& entry : field_values)
                    inv_env[entry.first] = entry.second;
                auto check = eval_type_invariants_detail(e.ty, inv_env);
                if (check.result && !*check.result) {
                    const Expr* leaf = check.failed.empty()
                                           ? nullptr
                                           : first_false_leaf(*check.failed.front(), inv_env);
                    const Expr* primary = &e;
                    if (leaf) {
                        std::vector<std::string> vars;
                        collect_vars(*leaf, vars);
                        for (auto& var : vars) {
                            bool done = false;
                            for (size_t i = 0; i < e.names.size() && i < e.args.size(); i++) {
                                if (e.names[i] == var) {
                                    primary = e.args[i].get();
                                    done = true;
                                    break;
                                }
                            }
                            if (done)
                                break;
                        }
                    }
                    Error err("invariant not satisfied", primary->pos);
                    err.at(primary->end);
                    for (auto* inv : check.failed)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message =
                        leaf ? explain_false(*leaf, inv_env)
                             : "invariant for '" + type_name(e.ty) + "' does not hold";
                    throw err;
                }
                if (check.result) {
                    e.const_verified = true;
                } else if (!e.checked_construction) {
                    Error err("cannot establish invariant", e.pos);
                    err.at(e.end);
                    std::string all = unknown_text(check.unknown);
                    for (auto* inv : check.unknown)
                        err.label(inv->pos, inv->end, "required by this invariant");
                    err.primary_message = "cannot prove " + (all.empty() ? "the invariant" : all);
                    for (auto& note : type_notes(e.ty, &e))
                        err.note(note);
                    err.hint("use checked construction: `" + expr_to_string(e) + "?`");
                    throw err;
                }
            }
        } else if (!field_check_pending) {
            e.const_verified = true;
        }

        bool has_checks = e.ty->has_invariants();
        for (auto& f : e.ty->fields)
            if (f.type->has_invariants())
                has_checks = true;
        if (e.checked_construction && has_checks && !e.const_verified && !e.needs_runtime_check)
            throw Error(e.pos, "cannot verify invariant at compile time; move the "
                               "checked construction into a Result-returning "
                               "function so it can run at runtime");

        if (e.checked_construction && e.const_verified)
            warn(e.pos, "redundant '?' check: construction can be verified at "
                        "compile time");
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
            if (s.decl_type && s.decl_type->refinement)
                check_refined_value(s.decl_type, *s.expr, env, s.pos, false);
            if (s.kind == Stmt::Kind::Let) {
                if (auto v = eval_expr(*s.expr, env))
                    env[s.name] = normalize_value(*v, s.expr->ty);
                else
                    env.erase(s.name);
            } else {
                env.erase(s.name);
            }
            break;
        case Stmt::Kind::Assign:
            fold_expr(*s.rhs, env);
            if (s.expr->ty && s.expr->ty->refinement)
                check_refined_value(s.expr->ty, *s.rhs, env, s.pos, false);
            break;
        case Stmt::Kind::Return:
            if (s.expr) {
                fold_expr(*s.expr, env);
                if (current_fn_) {
                    check_refined_value(current_fn_->ret, *s.expr, env, s.pos, false);
                    check_postconditions(*current_fn_, env, eval_expr(*s.expr, env));
                }
            }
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
        case Stmt::Kind::Defer:
            if (s.expr)
                fold_expr(*s.expr, env);
            if (s.block) {
                Env inner = env;
                fold_block(*s.block, inner);
            }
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
        case Expr::Kind::Cast:
        case Expr::Kind::Try:
        case Expr::Kind::Is:
            if (e.lhs)
                fold_expr(*e.lhs, env);
            break;
        case Expr::Kind::Embed:
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    fold_expr(*part.expr, env);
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
            check_record_literal(e, env);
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

        if (auto v = eval_expr(e, env)) {
            if (!(v->kind == ConstValue::Kind::Float && !std::isfinite(v->floating)))
                set_const(e, *v);
        }
    }

    Flow eval_block(const Block& b, Env& env, int depth) {
        defer_scopes_.emplace_back();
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
                if (stmt.returned && !stmt.value)
                    flow.value.reset();
                flow.returned = stmt.returned;
                flow.broke = stmt.broke;
                flow.continued = stmt.continued;
                break;
            }
        }

        std::vector<const Stmt*> defers = std::move(defer_scopes_.back());
        defer_scopes_.pop_back();
        if (flow.known) {
            for (auto it = defers.rbegin(); it != defers.rend(); ++it) {
                const Stmt& d = **it;
                if (d.expr)
                    eval_expr(*d.expr, env, depth + 1);
                else if (d.block)
                    eval_block(*d.block, env, depth + 1);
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
                ConstValue normalized = normalize_value(*v, s.expr->ty);
                env[s.name] = normalized;
                flow.value = normalized;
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
                env[s.expr->text] = normalize_value(*v, s.expr->ty);
            } else if (old != env.end() && is_int(old->second) && is_int(*v) && s.expr->ty &&
                       haze::is_int(s.expr->ty)) {
                TypePtr ty = s.expr->ty;
                int bits = int_width(ty);
                bool uns = is_unsigned_int(ty);
                unsigned long long a = value_bits(old->second, ty);
                unsigned long long b = value_bits(*v, ty);
                bool ok = true;
                unsigned long long r = 0;
                if (s.op == "+=")
                    r = a + b;
                else if (s.op == "-=")
                    r = a - b;
                else if (s.op == "*=")
                    r = a * b;
                else if (s.op == "/=" || s.op == "%=") {
                    if (b == 0) {
                        ok = false;
                    } else if (uns) {
                        r = s.op == "/=" ? a / b : a % b;
                    } else {
                        long long sa = sign_extend_bits(a, bits);
                        long long sb = sign_extend_bits(b, bits);
                        long long min_value = bits >= 64 ? LLONG_MIN : -(1LL << (bits - 1));
                        if (sa == min_value && sb == -1) {
                            if (s.op == "/=")
                                ok = false;
                            else
                                r = 0;
                        } else {
                            r = static_cast<unsigned long long>(s.op == "/=" ? sa / sb : sa % sb);
                        }
                    }
                } else {
                    ok = false;
                }
                if (ok)
                    env[s.expr->text] = value_from_bits(r, ty);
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
            auto lo_value = iteration_value(*lo);
            auto hi_value = iteration_value(*hi);
            if (!lo_value || !hi_value) {
                flow.known = false;
                return flow;
            }
            unsigned long long span = static_cast<unsigned long long>(*hi_value) -
                                      static_cast<unsigned long long>(*lo_value);
            if (*hi_value <= *lo_value || span > static_cast<unsigned long long>(kMaxIterations)) {
                flow.known = false;
                return flow;
            }
            std::optional<ConstValue> previous;
            auto previous_it = env.find(s.name);
            if (previous_it != env.end())
                previous = previous_it->second;
            bool exited = false;
            for (long long i = *lo_value; i < *hi_value; i++) {
                env[s.name] = ConstValue::from_int(i);
                for (auto& inv : s.invariants) {
                    auto v = eval_expr(*inv, env, depth + 1);
                    if (!v || !is_bool(*v)) {
                        flow.known = false;
                        return flow;
                    }
                    if (!v->boolean) {
                        const Expr* leaf = first_false_leaf(*inv, env);
                        throw Error(inv->pos, "loop invariant failed at compile time")
                            .at(inv->end)
                            .primary(leaf ? explain_false(*leaf, env)
                                          : "the loop invariant does not hold");
                    }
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
                    env[s.name] = ConstValue::from_int(*hi_value);
                    auto v = eval_expr(*inv, env, depth + 1);
                    if (!v || !is_bool(*v)) {
                        flow.known = false;
                        return flow;
                    }
                    if (!v->boolean) {
                        const Expr* leaf = first_false_leaf(*inv, env);
                        throw Error(inv->pos, "loop invariant failed at compile time")
                            .at(inv->end)
                            .primary(leaf ? explain_false(*leaf, env)
                                          : "the loop invariant does not hold");
                    }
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
                    if (!v->boolean) {
                        const Expr* leaf = first_false_leaf(*inv, env);
                        throw Error(inv->pos, "loop invariant failed at compile time")
                            .at(inv->end)
                            .primary(leaf ? explain_false(*leaf, env)
                                          : "the loop invariant does not hold");
                    }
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
        case Stmt::Kind::Defer:
            if (!defer_scopes_.empty())
                defer_scopes_.back().push_back(&s);
            break;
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
