// Yices-backed proof search for obligations the interval/linear fast path
// cannot decide. Values are encoded as machine-width bitvectors so proofs
// follow Haze's wrapping integer semantics.

#include "smt.h"

#include <yices.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <sys/time.h>
#endif

namespace haze {

namespace {

#if !defined(_WIN32)
context_t* active_timeout_context = nullptr;

void stop_on_timeout(int) {
    if (active_timeout_context)
        yices_stop_search(active_timeout_context);
}

class SmtTimeout {
public:
    explicit SmtTimeout(context_t* ctx) : ctx_(ctx) {
        const char* setting = std::getenv("HAZE_SMT_TIMEOUT_MS");
        long long millis = setting ? std::strtoll(setting, nullptr, 10) : 1000;
        if (millis <= 0)
            return;
        struct sigaction action {};
        action.sa_handler = stop_on_timeout;
        sigemptyset(&action.sa_mask);
        sigaction(SIGALRM, &action, &previous_);
        handler_installed_ = true;
        struct itimerval timer {};
        timer.it_value.tv_sec = static_cast<time_t>(millis / 1000);
        timer.it_value.tv_usec = static_cast<suseconds_t>((millis % 1000) * 1000);
        active_timeout_context = ctx_;
        armed_ = setitimer(ITIMER_REAL, &timer, nullptr) == 0;
    }

    ~SmtTimeout() {
        if (armed_) {
            struct itimerval timer {};
            setitimer(ITIMER_REAL, &timer, nullptr);
        }
        if (handler_installed_) {
            active_timeout_context = nullptr;
            sigaction(SIGALRM, &previous_, nullptr);
        }
    }

private:
    context_t* ctx_ = nullptr;
    bool armed_ = false;
    bool handler_installed_ = false;
    struct sigaction previous_ {};
};
#else
class SmtTimeout {
public:
    explicit SmtTimeout(context_t*) {}
};
#endif

struct YicesRuntime {
    YicesRuntime() {
        yices_init();
    }
    ~YicesRuntime() {
        yices_exit();
    }
};

YicesRuntime& yices_runtime() {
    static YicesRuntime runtime;
    return runtime;
}

TypePtr smt_base(const TypePtr& ty) {
    TypePtr base = unrefined(ty);
    return base ? base : ty;
}

bool smt_int_type(const TypePtr& ty) {
    TypePtr base = smt_base(ty);
    return base && (is_int(base) || is_rune(base));
}

bool smt_bool_type(const TypePtr& ty) {
    TypePtr base = smt_base(ty);
    return base && base->kind == Type::Kind::Bool;
}

int smt_width(const TypePtr& ty) {
    TypePtr base = smt_base(ty);
    if (!base)
        return 64;
    switch (base->kind) {
    case Type::Kind::I8:
    case Type::Kind::U8:
        return 8;
    case Type::Kind::I16:
    case Type::Kind::U16:
        return 16;
    case Type::Kind::I32:
    case Type::Kind::U32:
    case Type::Kind::Rune:
        return 32;
    default:
        return 64;
    }
}

bool smt_signed(const TypePtr& ty) {
    TypePtr base = smt_base(ty);
    return base && is_signed_int(base);
}

bool smt_container_type(const TypePtr& ty) {
    TypePtr base = smt_base(ty);
    if (!base)
        return false;
    return base->kind == Type::Kind::List || base->kind == Type::Kind::Str ||
           base->kind == Type::Kind::Bytes || base->kind == Type::Kind::Map;
}

std::string path_of_expr(const Expr& e) {
    switch (e.kind) {
    case Expr::Kind::Var:
        if (e.text.empty() || e.text == "_")
            return "";
        return e.text;
    case Expr::Kind::Field: {
        if (!e.lhs || e.text.empty() || e.text == "len" || e.text == "capacity")
            return "";
        std::string base = path_of_expr(*e.lhs);
        if (base.empty())
            return "";
        return base + "." + e.text;
    }
    default:
        return "";
    }
}

bool parse_literal_key(const std::string& key, long long& value) {
    if (key.rfind("i:", 0) != 0)
        return false;
    const char* begin = key.c_str() + 2;
    char* end = nullptr;
    value = std::strtoll(begin, &end, 10);
    return end && *end == '\0';
}

} // namespace

struct SmtProver::Impl {
    struct Var {
        term_t term = NULL_TERM;
        int bits = 64;
        bool is_signed = true;
        bool is_bool = false;
        bool is_arith = false;
    };

    struct Enc {
        term_t term = NULL_TERM;
        TypePtr ty;
    };

    context_t* ctx = nullptr;
    bool ok = true;
    Mode mode = Mode::Bitvector;
    std::unordered_map<std::string, Var> vars;
    std::function<const Function*(const std::string&)> lookup;
    std::unordered_set<std::string> inline_stack;
    int depth = 0;

    explicit Impl(Mode selected) : mode(selected) {
        (void)yices_runtime();
        ctx_config_t* config = yices_new_config();
        if (config) {
            yices_set_config(config, "mode", "interactive");
            ctx = yices_new_context(config);
            yices_free_config(config);
        }
        if (!ctx)
            ok = false;
    }

    ~Impl() {
        if (ctx)
            yices_free_context(ctx);
    }

    bool good(term_t t) const {
        return ok && t != NULL_TERM;
    }

    bool assume(term_t t) {
        if (!good(t)) {
            ok = false;
            return false;
        }
        if (yices_assert_formula(ctx, t) < 0) {
            ok = false;
            return false;
        }
        return true;
    }

    term_t const_signed(long long value, int bits) {
        if (mode == Mode::Integer)
            return yices_int64(value);
        return yices_bvconst_int64(static_cast<uint32_t>(bits), value);
    }

    term_t const_unsigned(unsigned long long value, int bits) {
        if (mode == Mode::Integer) {
            if (value > static_cast<unsigned long long>(LLONG_MAX))
                return NULL_TERM;
            return yices_int64(static_cast<long long>(value));
        }
        return yices_bvconst_uint64(static_cast<uint32_t>(bits), value);
    }

    term_t coerce(term_t term, int from_bits, bool from_signed, int to_bits) {
        if (!good(term))
            return NULL_TERM;
        if (mode == Mode::Integer)
            return term;
        if (from_bits == to_bits)
            return term;
        if (to_bits > from_bits) {
            uint32_t extra = static_cast<uint32_t>(to_bits - from_bits);
            return from_signed ? yices_sign_extend(term, extra) : yices_zero_extend(term, extra);
        }
        return yices_bvextract(term, 0, static_cast<uint32_t>(to_bits - 1));
    }

    term_t coerce_enc(const Enc& value, const TypePtr& target) {
        if (!value.ty || smt_bool_type(value.ty))
            return NULL_TERM;
        if (mode == Mode::Integer)
            return smt_int_type(value.ty) ? value.term : NULL_TERM;
        int to_bits = smt_width(target);
        return coerce(value.term, smt_width(value.ty), smt_signed(value.ty), to_bits);
    }

    Var declare(const std::string& key, int bits, bool is_signed, bool is_bool) {
        auto it = vars.find(key);
        if (it != vars.end())
            return it->second;
        term_t term = NULL_TERM;
        if (is_bool) {
            term = yices_new_uninterpreted_term(yices_bool_type());
        } else if (mode == Mode::Integer) {
            term = yices_new_uninterpreted_term(yices_int_type());
        } else {
            term = yices_new_uninterpreted_term(yices_bv_type(static_cast<uint32_t>(bits)));
        }
        if (!good(term)) {
            ok = false;
            return Var{};
        }
        Var var;
        var.term = term;
        var.bits = mode == Mode::Integer ? 0 : bits;
        var.is_signed = is_signed;
        var.is_bool = is_bool;
        var.is_arith = mode == Mode::Integer && !is_bool;
        vars.insert_or_assign(key, var);
        return var;
    }

    std::optional<Var> var_for(const std::string& key, int bits, bool is_signed) {
        auto it = vars.find(key);
        if (it != vars.end()) {
            if (it->second.is_bool)
                return std::nullopt;
            if (it->second.is_arith || it->second.bits == bits)
                return it->second;
            term_t term = coerce(it->second.term, it->second.bits, it->second.is_signed, bits);
            if (!good(term))
                return std::nullopt;
            return Var{term, bits, is_signed, false, false};
        }
        return declare(key, bits, is_signed, false);
    }

    std::optional<Var> bool_var_for(const std::string& key) {
        auto it = vars.find(key);
        if (it != vars.end()) {
            if (!it->second.is_bool)
                return std::nullopt;
            return it->second;
        }
        return declare(key, 1, false, true);
    }

    std::optional<term_t> key_term(const std::string& key, int bits, bool is_signed) {
        if (key.rfind("l:", 0) == 0) {
            auto var = var_for(key, 64, false);
            if (!var)
                return std::nullopt;
            term_t term = coerce(var->term, var->bits, var->is_signed, bits);
            if (!good(term))
                return std::nullopt;
            return term;
        }
        auto var = var_for(key, bits, is_signed);
        if (!var)
            return std::nullopt;
        return var->term;
    }

    std::optional<term_t> affine_term(const SmtAffine& value, int bits, bool is_signed) {
        if (value.denom != 1)
            return std::nullopt;
        term_t acc = const_signed(value.offset, bits);
        if (!good(acc))
            return std::nullopt;
        for (auto& term : value.terms) {
            if (term.second == 0)
                continue;
            term_t item = NULL_TERM;
            long long literal = 0;
            if (parse_literal_key(term.first, literal)) {
                item = const_signed(literal, bits);
            } else {
                auto var = key_term(term.first, bits, is_signed);
                if (!var)
                    return std::nullopt;
                item = *var;
            }
            if (!good(item))
                return std::nullopt;
            term_t coeff = const_signed(term.second, bits);
            if (!good(coeff))
                return std::nullopt;
            term_t scaled =
                mode == Mode::Integer ? yices_mul(coeff, item) : yices_bvmul(coeff, item);
            if (!good(scaled))
                return std::nullopt;
            acc = mode == Mode::Integer ? yices_add(acc, scaled) : yices_bvadd(acc, scaled);
            if (!good(acc))
                return std::nullopt;
        }
        return acc;
    }

    void assume_bounds(const std::string& key, long long lo, bool has_lo, long long hi,
                       bool has_hi) {
        auto it = vars.find(key);
        if (it == vars.end() || it->second.is_bool)
            return;
        const Var& var = it->second;
        if (var.is_arith) {
            if (has_lo)
                assume(yices_arith_geq_atom(var.term, yices_int64(lo)));
            if (has_hi)
                assume(yices_arith_leq_atom(var.term, yices_int64(hi)));
            return;
        }
        if (has_lo) {
            if (var.is_signed) {
                assume(yices_bvsge_atom(var.term, const_signed(lo, var.bits)));
            } else if (lo > 0) {
                assume(yices_bvge_atom(
                    var.term, const_unsigned(static_cast<unsigned long long>(lo), var.bits)));
            }
        }
        if (has_hi) {
            if (var.is_signed) {
                assume(yices_bvsle_atom(var.term, const_signed(hi, var.bits)));
            } else if (hi >= 0) {
                assume(yices_bvle_atom(
                    var.term, const_unsigned(static_cast<unsigned long long>(hi), var.bits)));
            }
        }
    }

    void assume_affine(const std::string& key, const SmtAffine& value) {
        auto it = vars.find(key);
        if (it == vars.end() || it->second.is_bool)
            return;
        auto rhs = affine_term(value, it->second.bits, it->second.is_signed);
        if (!rhs)
            return;
        assume(yices_eq(it->second.term, *rhs));
    }

    void assume_le(const std::string& key, const std::string& upper_key, long long offset) {
        auto it = vars.find(key);
        if (it == vars.end() || it->second.is_bool)
            return;
        auto upper = key_term(upper_key, 64, true);
        if (!upper)
            return;
        if (mode == Mode::Integer) {
            term_t rhs = yices_add(*upper, yices_int64(offset));
            if (!good(rhs))
                return;
            assume(yices_arith_leq_atom(it->second.term, rhs));
            return;
        }
        term_t lhs = coerce(it->second.term, it->second.bits, it->second.is_signed, 64);
        if (!good(lhs))
            return;
        term_t rhs = yices_bvadd(*upper, const_signed(offset, 64));
        if (!good(rhs))
            return;
        assume(yices_bvsle_atom(lhs, rhs));
    }

    void assume_bool(const std::string& key, bool value) {
        auto var = bool_var_for(key);
        if (!var)
            return;
        assume(yices_eq(var->term, value ? yices_true() : yices_false()));
    }

    void bind_key_pair(const std::string& dst, const std::string& src, const TypePtr& ty) {
        if (smt_bool_type(ty)) {
            auto left = bool_var_for("v:" + dst);
            auto right = bool_var_for("v:" + src);
            if (left && right)
                assume(yices_eq(left->term, right->term));
            return;
        }
        if (smt_int_type(ty)) {
            TypePtr base = smt_base(ty);
            auto left = var_for("v:" + dst, smt_width(base), smt_signed(base));
            auto right = var_for("v:" + src, smt_width(base), smt_signed(base));
            if (left && right)
                assume(yices_eq(left->term, right->term));
            return;
        }
        TypePtr base = smt_base(ty);
        if (base && base->kind == Type::Kind::Record) {
            for (auto& field : base->fields)
                bind_key_pair(dst + "." + field.name, src + "." + field.name, field.type);
            return;
        }
        if (smt_container_type(ty)) {
            auto left = var_for("l:" + dst, 64, false);
            auto right = var_for("l:" + src, 64, false);
            if (left && right)
                assume(yices_eq(left->term, right->term));
        }
    }

    void bind_value(const std::string& key, const Expr& expr) {
        TypePtr ty = expr.ty;
        if (smt_bool_type(ty)) {
            auto var = bool_var_for("v:" + key);
            auto value = encode(expr, nullptr);
            if (var && value && smt_bool_type(value->ty))
                assume(yices_eq(var->term, value->term));
            return;
        }
        if (smt_int_type(ty)) {
            TypePtr base = smt_base(ty);
            auto var = var_for("v:" + key, smt_width(base), smt_signed(base));
            auto value = encode(expr, nullptr);
            if (var && value && smt_int_type(value->ty)) {
                term_t rhs =
                    coerce(value->term, smt_width(value->ty), smt_signed(value->ty), var->bits);
                if (good(rhs))
                    assume(yices_eq(var->term, rhs));
            }
            return;
        }
        TypePtr base = smt_base(ty);
        if (!base)
            return;
        if (base->kind == Type::Kind::Record) {
            if (expr.kind == Expr::Kind::RecordLit) {
                for (size_t i = 0; i < expr.args.size() && i < expr.names.size(); i++) {
                    if (expr.args[i])
                        bind_value(key + "." + expr.names[i], *expr.args[i]);
                }
                return;
            }
            std::string src = path_of_expr(expr);
            if (!src.empty()) {
                for (auto& field : base->fields)
                    bind_key_pair(key + "." + field.name, src + "." + field.name, field.type);
            }
            return;
        }
        if (!smt_container_type(ty))
            return;
        auto dst = var_for("l:" + key, 64, false);
        if (!dst)
            return;
        std::string src = path_of_expr(expr);
        if (!src.empty()) {
            auto src_len = var_for("l:" + src, 64, false);
            if (src_len)
                assume(yices_eq(dst->term, src_len->term));
            return;
        }
        auto value = encode_len(expr, t_u64(), nullptr);
        if (value) {
            term_t rhs =
                coerce(value->term, smt_width(value->ty), smt_signed(value->ty), dst->bits);
            if (good(rhs))
                assume(yices_eq(dst->term, rhs));
        }
    }

    using Env = std::unordered_map<std::string, Enc>;

    std::optional<Enc> encode(const Expr& e, const Env* env) {
        switch (e.kind) {
        case Expr::Kind::Int: {
            TypePtr ty =
                smt_int_type(e.ty) ? smt_base(e.ty) : (e.unsigned_literal ? t_u64() : t_i64());
            int bits = smt_width(ty);
            term_t term =
                e.unsigned_literal ? const_unsigned(e.uval, bits) : const_signed(e.ival, bits);
            if (!good(term))
                return std::nullopt;
            return Enc{term, ty};
        }
        case Expr::Kind::Bool:
            return Enc{e.bval ? yices_true() : yices_false(), t_bool()};
        case Expr::Kind::Var:
            return encode_var(e, env);
        case Expr::Kind::Field:
            return encode_field(e, env);
        case Expr::Kind::Index:
            return encode_index(e, env);
        case Expr::Kind::Unary:
            return encode_unary(e, env);
        case Expr::Kind::Binary:
            return encode_binary(e, env);
        case Expr::Kind::Cast:
            return encode_cast(e, env);
        case Expr::Kind::Call:
            return encode_call(e, env);
        case Expr::Kind::If:
            return encode_if(e, env);
        default:
            return std::nullopt;
        }
    }

    std::optional<Enc> encode_var(const Expr& e, const Env* env) {
        if (env) {
            auto it = env->find(e.text);
            if (it != env->end())
                return it->second;
        }
        if (e.text.empty() || e.text == "_")
            return std::nullopt;
        TypePtr ty = e.ty;
        if (smt_bool_type(ty)) {
            auto var = bool_var_for("v:" + e.text);
            if (!var)
                return std::nullopt;
            return Enc{var->term, smt_base(ty)};
        }
        if (!smt_int_type(ty))
            return std::nullopt;
        TypePtr base = smt_base(ty);
        auto var = var_for("v:" + e.text, smt_width(base), smt_signed(base));
        if (!var)
            return std::nullopt;
        return Enc{var->term, base};
    }

    std::optional<Enc> encode_field(const Expr& e, const Env* env) {
        if (!e.lhs)
            return std::nullopt;
        if (e.text == "len")
            return encode_len(*e.lhs, e.ty, env);
        TypePtr ty = e.ty;
        if (!smt_bool_type(ty) && !smt_int_type(ty))
            return std::nullopt;
        std::string path = path_of_expr(e);
        std::string key;
        if (!path.empty())
            key = "v:" + path;
        else
            key = "expr:" + expr_to_string(e);
        if (smt_bool_type(ty)) {
            auto var = bool_var_for(key);
            if (!var)
                return std::nullopt;
            return Enc{var->term, smt_base(ty)};
        }
        TypePtr base = smt_base(ty);
        auto var = var_for(key, smt_width(base), smt_signed(base));
        if (!var)
            return std::nullopt;
        return Enc{var->term, base};
    }

    std::optional<Enc> encode_index(const Expr& e, const Env* env) {
        TypePtr ty = e.ty;
        if (!smt_int_type(ty) && !smt_bool_type(ty))
            return std::nullopt;
        std::string key = "expr:" + expr_to_string(e);
        if (smt_bool_type(ty)) {
            auto var = bool_var_for(key);
            if (!var)
                return std::nullopt;
            return Enc{var->term, smt_base(ty)};
        }
        TypePtr base = smt_base(ty);
        auto var = var_for(key, smt_width(base), smt_signed(base));
        if (!var)
            return std::nullopt;
        return Enc{var->term, base};
    }

    std::optional<Enc> encode_len(const Expr& container, const TypePtr& result_ty, const Env* env) {
        (void)env;
        TypePtr ty = smt_int_type(result_ty) ? smt_base(result_ty) : t_u64();
        int bits = smt_width(ty);
        if (container.kind == Expr::Kind::List) {
            return Enc{const_unsigned(container.args.size(), bits), ty};
        }
        if (container.kind == Expr::Kind::String) {
            return Enc{const_unsigned(container.text.size(), bits), ty};
        }
        if (container.kind == Expr::Kind::Binary && container.op == "+" && container.lhs &&
            container.rhs && smt_container_type(container.lhs->ty) &&
            smt_container_type(container.rhs->ty)) {
            auto left = encode_len(*container.lhs, ty, env);
            auto right = encode_len(*container.rhs, ty, env);
            if (!left || !right)
                return std::nullopt;
            term_t sum = mode == Mode::Integer ? yices_add(left->term, right->term)
                                               : yices_bvadd(left->term, right->term);
            if (!good(sum))
                return std::nullopt;
            return Enc{sum, ty};
        }
        std::string path = path_of_expr(container);
        if (path.empty())
            return std::nullopt;
        auto var = var_for("l:" + path, 64, false);
        if (!var)
            return std::nullopt;
        term_t term = coerce(var->term, var->bits, var->is_signed, bits);
        if (!good(term))
            return std::nullopt;
        return Enc{term, ty};
    }

    std::optional<Enc> encode_unary(const Expr& e, const Env* env) {
        if (!e.lhs)
            return std::nullopt;
        auto value = encode(*e.lhs, env);
        if (!value)
            return std::nullopt;
        if (e.op == "!") {
            if (!smt_bool_type(value->ty))
                return std::nullopt;
            term_t term = yices_not(value->term);
            if (!good(term))
                return std::nullopt;
            return Enc{term, t_bool()};
        }
        if (!smt_int_type(value->ty) || !smt_int_type(e.ty))
            return std::nullopt;
        TypePtr ty = smt_base(e.ty);
        term_t operand = coerce_enc(*value, ty);
        if (!good(operand))
            return std::nullopt;
        if (mode == Mode::Integer) {
            if (e.op != "-")
                return std::nullopt;
            term_t term = yices_neg(operand);
            if (!good(term))
                return std::nullopt;
            return Enc{term, ty};
        }
        term_t term = e.op == "-" ? yices_bvneg(operand) : yices_bvnot(operand);
        if (!good(term))
            return std::nullopt;
        return Enc{term, ty};
    }

    std::optional<Enc> encode_binary(const Expr& e, const Env* env) {
        if (!e.lhs || !e.rhs)
            return std::nullopt;
        if (e.op == "&&" || e.op == "||") {
            auto left = encode(*e.lhs, env);
            auto right = encode(*e.rhs, env);
            if (!left || !right || !smt_bool_type(left->ty) || !smt_bool_type(right->ty))
                return std::nullopt;
            term_t term = e.op == "&&" ? yices_and2(left->term, right->term)
                                       : yices_or2(left->term, right->term);
            if (!good(term))
                return std::nullopt;
            return Enc{term, t_bool()};
        }

        bool comparison = e.op == "==" || e.op == "!=" || e.op == "<" || e.op == "<=" ||
                          e.op == ">" || e.op == ">=";
        TypePtr operand_ty = e.operand_type ? e.operand_type : e.ty;
        if (comparison && !smt_int_type(operand_ty) && e.lhs && e.rhs && smt_int_type(e.lhs->ty) &&
            smt_int_type(e.rhs->ty))
            operand_ty = e.lhs->ty;
        if (comparison && !smt_int_type(operand_ty)) {
            auto left = encode(*e.lhs, env);
            auto right = encode(*e.rhs, env);
            if (!left || !right)
                return std::nullopt;
            if (e.op != "==" && e.op != "!=")
                return std::nullopt;
            if (!smt_bool_type(left->ty) || !smt_bool_type(right->ty))
                return std::nullopt;
            term_t term = e.op == "==" ? yices_eq(left->term, right->term)
                                       : yices_neq(left->term, right->term);
            if (!good(term))
                return std::nullopt;
            return Enc{term, t_bool()};
        }
        if (!smt_int_type(operand_ty))
            return std::nullopt;
        TypePtr ty = smt_base(operand_ty);
        int bits = smt_width(ty);
        bool is_signed = smt_signed(ty);
        auto left = encode(*e.lhs, env);
        auto right = encode(*e.rhs, env);
        if (!left || !right)
            return std::nullopt;
        term_t lhs = coerce_enc(*left, ty);
        term_t rhs = coerce_enc(*right, ty);
        if (!good(lhs) || !good(rhs))
            return std::nullopt;

        if (comparison) {
            term_t term = NULL_TERM;
            if (e.op == "==")
                term = yices_eq(lhs, rhs);
            else if (e.op == "!=")
                term = yices_neq(lhs, rhs);
            else if (mode == Mode::Integer) {
                if (e.op == "<")
                    term = yices_arith_lt_atom(lhs, rhs);
                else if (e.op == "<=")
                    term = yices_arith_leq_atom(lhs, rhs);
                else if (e.op == ">")
                    term = yices_arith_gt_atom(lhs, rhs);
                else
                    term = yices_arith_geq_atom(lhs, rhs);
            } else if (is_signed) {
                if (e.op == "<")
                    term = yices_bvslt_atom(lhs, rhs);
                else if (e.op == "<=")
                    term = yices_bvsle_atom(lhs, rhs);
                else if (e.op == ">")
                    term = yices_bvsgt_atom(lhs, rhs);
                else
                    term = yices_bvsge_atom(lhs, rhs);
            } else {
                if (e.op == "<")
                    term = yices_bvlt_atom(lhs, rhs);
                else if (e.op == "<=")
                    term = yices_bvle_atom(lhs, rhs);
                else if (e.op == ">")
                    term = yices_bvgt_atom(lhs, rhs);
                else
                    term = yices_bvge_atom(lhs, rhs);
            }
            if (!good(term))
                return std::nullopt;
            return Enc{term, t_bool()};
        }

        if (mode == Mode::Integer) {
            term_t term = NULL_TERM;
            if (e.op == "+")
                term = yices_add(lhs, rhs);
            else if (e.op == "-")
                term = yices_sub(lhs, rhs);
            else if (e.op == "*")
                term = yices_mul(lhs, rhs);
            else
                return std::nullopt;
            if (!good(term))
                return std::nullopt;
            return Enc{term, ty};
        }

        term_t term = NULL_TERM;
        if (e.op == "+")
            term = yices_bvadd(lhs, rhs);
        else if (e.op == "-")
            term = yices_bvsub(lhs, rhs);
        else if (e.op == "*")
            term = yices_bvmul(lhs, rhs);
        else if (e.op == "/")
            term = is_signed ? yices_bvsdiv(lhs, rhs) : yices_bvdiv(lhs, rhs);
        else if (e.op == "%")
            term = is_signed ? yices_bvsrem(lhs, rhs) : yices_bvrem(lhs, rhs);
        else if (e.op == "&")
            term = yices_bvand2(lhs, rhs);
        else if (e.op == "|")
            term = yices_bvor2(lhs, rhs);
        else if (e.op == "^")
            term = yices_bvxor2(lhs, rhs);
        else if (e.op == "<<")
            term = yices_bvshl(lhs, rhs);
        else if (e.op == ">>")
            term = is_signed ? yices_bvashr(lhs, rhs) : yices_bvlshr(lhs, rhs);
        else
            return std::nullopt;
        if (!good(term))
            return std::nullopt;
        return Enc{term, ty};
    }

    std::optional<Enc> encode_cast(const Expr& e, const Env* env) {
        if (!e.lhs || !smt_int_type(e.ty))
            return std::nullopt;
        auto value = encode(*e.lhs, env);
        if (!value || !smt_int_type(value->ty))
            return std::nullopt;
        TypePtr ty = smt_base(e.ty);
        if (mode == Mode::Integer) {
            if (e.op == "trunc")
                return std::nullopt;
            bool src_signed = smt_signed(value->ty);
            bool dst_signed = smt_signed(ty);
            if (src_signed != dst_signed || smt_width(ty) < smt_width(value->ty))
                return std::nullopt;
            return Enc{value->term, ty};
        }
        term_t term = coerce_enc(*value, ty);
        if (!good(term))
            return std::nullopt;
        return Enc{term, ty};
    }

    std::optional<Enc> encode_if(const Expr& e, const Env* env) {
        if (!e.cond || !e.then_e || !e.else_e)
            return std::nullopt;
        auto cond = encode(*e.cond, env);
        auto left = encode(*e.then_e, env);
        auto right = encode(*e.else_e, env);
        if (!cond || !left || !right || !smt_bool_type(cond->ty))
            return std::nullopt;
        if (smt_bool_type(e.ty)) {
            if (!smt_bool_type(left->ty) || !smt_bool_type(right->ty))
                return std::nullopt;
            term_t term = yices_ite(cond->term, left->term, right->term);
            if (!good(term))
                return std::nullopt;
            return Enc{term, t_bool()};
        }
        if (!smt_int_type(e.ty) || !smt_int_type(left->ty) || !smt_int_type(right->ty))
            return std::nullopt;
        TypePtr ty = smt_base(e.ty);
        term_t a = coerce_enc(*left, ty);
        term_t b = coerce_enc(*right, ty);
        if (!good(a) || !good(b))
            return std::nullopt;
        term_t term = yices_ite(cond->term, a, b);
        if (!good(term))
            return std::nullopt;
        return Enc{term, ty};
    }

    std::optional<Enc> encode_call(const Expr& e, const Env* env) {
        if (!e.lhs || e.lhs->kind != Expr::Kind::Var || e.ctor_type)
            return std::nullopt;
        const std::string& name = e.lhs->text;
        std::string target = !e.method_import.empty() ? e.method_import : name;
        if (e.method_call && !e.args.empty() && !e.method_import.empty())
            target = e.method_import;
        const Function* fn = lookup ? lookup(target) : nullptr;
        if (!fn && e.method_call && !e.args.empty() && e.args[0] && e.args[0]->ty) {
            TypePtr recv = e.args[0]->ty;
            for (auto& candidate : {name, type_name(recv) + "." + name, "seq::" + name}) {
                fn = lookup ? lookup(candidate) : nullptr;
                if (fn)
                    break;
            }
        }
        if (!fn || !fn->pure || !fn->type_params.empty())
            return std::nullopt;
        if (!fn->arrow) {
            std::string key = "v:@bodycall:" + fn->name;
            for (auto& arg : e.args)
                if (arg)
                    key += "|" + expr_to_string(*arg);
            if (smt_bool_type(e.ty)) {
                auto var = bool_var_for(key);
                if (!var)
                    return std::nullopt;
                return Enc{var->term, smt_base(e.ty)};
            }
            if (!smt_int_type(e.ty))
                return std::nullopt;
            TypePtr base = smt_base(e.ty);
            auto var = var_for(key, smt_width(base), smt_signed(base));
            if (!var)
                return std::nullopt;
            return Enc{var->term, base};
        }
        if (depth >= 16 || inline_stack.count(target))
            return std::nullopt;
        std::unordered_map<std::string, const Expr*> subs;
        for (size_t i = 0; i < fn->params.size() && i < e.args.size(); i++)
            if (e.args[i])
                subs[fn->params[i].name] = e.args[i].get();
        ExprPtr body = substitute_expr(*fn->arrow, subs);
        if (!body)
            return std::nullopt;
        depth++;
        inline_stack.insert(target);
        auto result = encode(*body, env);
        inline_stack.erase(target);
        depth--;
        return result;
    }
};

SmtProver::SmtProver(Mode mode) : impl_(new Impl(mode)) {}

SmtProver::~SmtProver() {
    delete impl_;
}

void SmtProver::declare_int(const std::string& key, int bits, bool is_signed) {
    impl_->declare(key, bits, is_signed, false);
}

void SmtProver::declare_bool(const std::string& key) {
    impl_->declare(key, 1, false, true);
}

void SmtProver::assume_bounds(const std::string& key, long long lo, bool has_lo, long long hi,
                              bool has_hi) {
    impl_->assume_bounds(key, lo, has_lo, hi, has_hi);
}

void SmtProver::assume_affine(const std::string& key, const SmtAffine& value) {
    impl_->assume_affine(key, value);
}

void SmtProver::assume_le(const std::string& key, const std::string& upper_key, long long offset) {
    impl_->assume_le(key, upper_key, offset);
}

void SmtProver::assume_bool(const std::string& key, bool value) {
    impl_->assume_bool(key, value);
}

SmtProver::Result SmtProver::prove(const Expr& clause,
                                   const std::function<const Function*(const std::string&)>& lookup,
                                   const std::string& result_name, const Expr* result_expr,
                                   const std::vector<std::pair<std::string, const Expr*>>* bindings,
                                   const std::vector<std::pair<const Expr*, bool>>* assumptions) {
    impl_->lookup = lookup;
    auto finish = [&](Result result) {
        if (std::getenv("HAZE_SMT_DEBUG")) {
            const char* text = result == Result::Unsat     ? "proved"
                               : result == Result::Refuted ? "refuted"
                                                           : "unknown";
            std::fprintf(stderr, "[smt] %d:%d %s\n", clause.pos.line, clause.pos.col, text);
        }
        return result;
    };
    if (!impl_->ok || !impl_->ctx)
        return finish(Result::Unknown);
    if (bindings) {
        for (auto& binding : *bindings) {
            if (binding.second)
                impl_->bind_value(binding.first, *binding.second);
        }
    }
    if (!result_name.empty() && result_expr)
        impl_->bind_value(result_name, *result_expr);
    if (assumptions) {
        for (auto& assumption : *assumptions) {
            if (!assumption.first)
                continue;
            auto value = impl_->encode(*assumption.first, nullptr);
            if (!value || !smt_bool_type(value->ty))
                continue;
            term_t term = assumption.second ? value->term : yices_not(value->term);
            if (!impl_->good(term))
                continue;
            impl_->assume(term);
        }
    }
    auto encoded = impl_->encode(clause, nullptr);
    if (!encoded || !smt_bool_type(encoded->ty))
        return finish(Result::Unknown);

    auto check = [&]() {
        SmtTimeout timeout(impl_->ctx);
        return yices_check_context(impl_->ctx, nullptr);
    };

    if (yices_push(impl_->ctx) < 0)
        return finish(Result::Unknown);
    term_t negated = yices_not(encoded->term);
    if (!impl_->assume(negated))
        return finish(Result::Unknown);
    smt_status_t status = check();
    if (status == YICES_STATUS_UNSAT)
        return finish(Result::Unsat);
    if (status != YICES_STATUS_SAT && status != YICES_STATUS_UNKNOWN &&
        status != YICES_STATUS_INTERRUPTED)
        return finish(Result::Unknown);
    if (yices_pop(impl_->ctx) < 0)
        return finish(Result::Unknown);
    if (!impl_->assume(encoded->term))
        return finish(Result::Unknown);
    if (check() == YICES_STATUS_UNSAT)
        return finish(Result::Refuted);
    return finish(Result::Unknown);
}

} // namespace haze
