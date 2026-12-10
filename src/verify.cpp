// Compile-time contract verifier (interval + path-condition tier).
//
// For every contract clause and every list index the verifier decides
// whether the obligation holds in every reachable program state:
//
//   proven  - the obligation holds; codegen emits nothing
//   refuted - the obligation cannot hold; compile error at the site
//   unknown - the obligation cannot be decided; compile error at the site

#include "haze.h"
#include "smt.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace haze {

namespace {

constexpr long long kInf = 1LL << 62;

struct Interval {
    bool full = true;
    long long lo = LLONG_MIN;
    long long hi = LLONG_MAX;

    static Interval any() {
        return Interval{};
    }
    static Interval point(long long v) {
        Interval i;
        i.full = false;
        i.lo = i.hi = v;
        return i;
    }
    static Interval range(long long l, long long h) {
        Interval i;
        i.full = false;
        i.lo = l;
        i.hi = h;
        return i;
    }
    static Interval at_least(long long v) {
        Interval i;
        i.full = false;
        i.lo = v;
        i.hi = LLONG_MAX;
        return i;
    }
    static Interval at_most(long long v) {
        Interval i;
        i.full = false;
        i.lo = LLONG_MIN;
        i.hi = v;
        return i;
    }

    bool has_lower() const {
        return !full && lo > -kInf;
    }
    bool has_upper() const {
        return !full && hi < kInf;
    }

    bool points_at(long long v) const {
        return !full && lo == v && hi == v;
    }

    void meet(const Interval& o) {
        if (o.full)
            return;
        if (full) {
            *this = o;
            return;
        }
        lo = std::max(lo, o.lo);
        hi = std::min(hi, o.hi);
        if (lo > hi)
            *this = any();
    }

    static Interval join(const Interval& a, const Interval& b) {
        if (a.full || b.full)
            return any();
        Interval out;
        out.full = false;
        out.lo = std::min(a.lo, b.lo);
        out.hi = std::max(a.hi, b.hi);
        return out;
    }

    bool same(const Interval& o) const {
        if (full != o.full)
            return false;
        return full || (lo == o.lo && hi == o.hi);
    }

    std::string text() const {
        if (full)
            return "any";
        std::string l = has_lower() ? std::to_string(lo) : "-inf";
        std::string h = has_upper() ? std::to_string(hi) : "+inf";
        return "[" + l + ", " + h + "]";
    }
};

struct FloatInterval {
    bool full = true;
    double lo = -std::numeric_limits<double>::infinity();
    double hi = std::numeric_limits<double>::infinity();

    static FloatInterval any() {
        return FloatInterval{};
    }
    static FloatInterval point(double v) {
        FloatInterval i;
        i.full = false;
        i.lo = i.hi = v;
        return i;
    }
    static FloatInterval range(double l, double h) {
        FloatInterval i;
        i.full = false;
        i.lo = l;
        i.hi = h;
        return i;
    }
    static FloatInterval at_least(double v) {
        FloatInterval i;
        i.full = false;
        i.lo = v;
        i.hi = std::numeric_limits<double>::infinity();
        return i;
    }
    static FloatInterval at_most(double v) {
        FloatInterval i;
        i.full = false;
        i.lo = -std::numeric_limits<double>::infinity();
        i.hi = v;
        return i;
    }

    bool has_lower() const {
        return !full && lo > -std::numeric_limits<double>::infinity();
    }
    bool has_upper() const {
        return !full && hi < std::numeric_limits<double>::infinity();
    }

    bool points_at(double v) const {
        return !full && lo == v && hi == v;
    }

    void meet(const FloatInterval& o) {
        if (o.full)
            return;
        if (full) {
            *this = o;
            return;
        }
        lo = std::max(lo, o.lo);
        hi = std::min(hi, o.hi);
        if (lo > hi)
            *this = any();
    }

    static FloatInterval join(const FloatInterval& a, const FloatInterval& b) {
        if (a.full || b.full)
            return any();
        FloatInterval out;
        out.full = false;
        out.lo = std::min(a.lo, b.lo);
        out.hi = std::max(a.hi, b.hi);
        return out;
    }

    std::string text() const {
        if (full)
            return "any";
        std::string l = has_lower() ? std::to_string(lo) : "-inf";
        std::string h = has_upper() ? std::to_string(hi) : "+inf";
        return "[" + l + ", " + h + "]";
    }
};

int int_bits_of_type(const TypePtr& top);

bool full_range(const TypePtr& type, Interval& out) {
    if (!type || !is_int(type))
        return false;
    int bits = int_bits_of_type(type);
    out.full = false;
    if (is_unsigned_int(type) && bits >= 64) {
        out.full = true;
        return false;
    }
    out.lo = is_unsigned_int(type) ? 0 : -(1LL << (bits - 1));
    out.hi = bits >= 64 ? LLONG_MAX
                        : (is_unsigned_int(type) ? (1LL << bits) - 1 : (1LL << (bits - 1)) - 1);
    return true;
}

int int_bits_of_type(const TypePtr& top) {
    if (!top)
        return 64;
    switch (top->kind) {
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

Interval clamp_interval(const TypePtr& type, const Interval& in) {
    if (!type || !is_int(type))
        return in;
    if (in.full) {
        Interval full;
        if (full_range(type, full))
            return full;
        return in;
    }
    int bits = 64;
    switch (type->kind) {
    case Type::Kind::I8:
    case Type::Kind::U8:
        bits = 8;
        break;
    case Type::Kind::I16:
    case Type::Kind::U16:
        bits = 16;
        break;
    case Type::Kind::I32:
    case Type::Kind::U32:
        bits = 32;
        break;
    default:
        break;
    }
    bool uns = is_unsigned_int(type);
    long long smin = bits >= 64 ? LLONG_MIN : -(1LL << (bits - 1));
    long long smax = bits >= 64 ? LLONG_MAX : (1LL << (bits - 1)) - 1;
    if (uns) {
        smin = 0;
        if (bits >= 64)
            return in;
        smax = (1LL << bits) - 1;
    }
    Interval out;
    out.full = false;
    out.lo = in.has_lower() ? std::max(in.lo, smin) : smin;
    out.hi = in.has_upper() ? std::min(in.hi, smax) : smax;
    if (out.lo > out.hi)
        return Interval::any();
    return out;
}

struct Form {
    std::map<std::string, long long> terms;
    long long offset = 0;
    long long denom = 1;
    std::string div_key;
    long long div_mod = 1;
    long long div_rem = 0;

    static Form term(const std::string& key) {
        Form f;
        f.terms[key] = 1;
        return f;
    }
    static Form constant(long long v) {
        Form f;
        f.offset = v;
        return f;
    }

    void add(const Form& o) {
        Form rhs = o;
        if (rhs.denom != denom) {
            if (rhs.denom % denom == 0) {
                scale(rhs.denom / denom);
                denom = rhs.denom;
            } else if (denom % rhs.denom == 0) {
                rhs.scale(denom / rhs.denom);
                rhs.denom = denom;
            } else {
                terms.clear();
                offset = 0;
                denom = 1;
                return;
            }
        }
        for (auto& t : rhs.terms)
            terms[t.first] += t.second;
        offset += rhs.offset;
        prune();
    }

    void scale(long long coeff) {
        if (coeff == 1)
            return;
        for (auto& t : terms)
            t.second *= coeff;
        offset *= coeff;
        prune();
    }

    void multiply(long long coeff) {
        if (coeff == 0) {
            terms.clear();
            offset = 0;
            denom = 1;
            return;
        }
        scale(coeff);
        if (denom > 1 && coeff % denom == 0 && offset % 1 == 0) {
            long long d = denom;
            bool exact = (offset % d == 0);
            for (auto& t : terms)
                if (t.second % d != 0)
                    exact = false;
            if (exact) {
                for (auto& t : terms)
                    t.second /= d;
                offset /= d;
                denom = 1;
                div_mod = 1;
            }
        }
    }

    void negate() {
        scale(-1);
    }

    void prune() {
        for (auto it = terms.begin(); it != terms.end();) {
            if (it->second == 0)
                it = terms.erase(it);
            else
                ++it;
        }
    }

    bool has_terms() const {
        return !terms.empty();
    }

    bool same(const Form& o) const {
        return denom == o.denom && offset == o.offset && terms == o.terms;
    }

    std::string text() const {
        if (terms.empty())
            return std::to_string(offset);
        std::string out;
        for (auto& t : terms) {
            if (t.second == 0)
                continue;
            if (t.second > 0 && !out.empty())
                out += " + ";
            else if (t.second < 0)
                out += " - ";
            std::string name = t.first.rfind("v:", 0) == 0 || t.first.rfind("l:", 0) == 0
                                   ? t.first.substr(2)
                                   : t.first;
            out += std::to_string(std::abs(t.second)) + "*" + name;
        }
        if (offset != 0) {
            out += offset > 0 ? " + " : " - ";
            out += std::to_string(std::abs(offset));
        }
        return out;
    }
};

std::string key_of_path(const std::string& p) {
    return "v:" + p;
}

std::string key_of_len(const std::string& p) {
    return "l:" + p;
}
std::string key_of_lit(long long v) {
    return "i:" + std::to_string(v);
}

bool is_len_expr(const Expr& e) {
    return e.kind == Expr::Kind::Field && e.text == "len" && e.lhs;
}

const char* kSelfPlaceholder = "@self";

ExprPtr var_expr(const std::string& name) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Var;
    e->text = name;
    return e;
}

ExprPtr int_expr(long long value) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Int;
    e->ival = value;
    return e;
}

ExprPtr add_expr(ExprPtr left, ExprPtr right) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Binary;
    e->op = "+";
    e->lhs = std::move(left);
    e->rhs = std::move(right);
    return e;
}

ExprPtr mul_expr(ExprPtr left, ExprPtr right) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Binary;
    e->op = "*";
    e->lhs = std::move(left);
    e->rhs = std::move(right);
    return e;
}

ExprPtr expr_for_form(const Form& form) {
    if (form.denom != 1 || !form.div_key.empty())
        return nullptr;
    ExprPtr out;
    for (auto& term : form.terms) {
        if (term.second == 0)
            continue;
        ExprPtr atom;
        if (term.first.rfind("v:", 0) == 0) {
            atom = var_expr(term.first.substr(2));
        } else if (term.first.rfind("l:", 0) == 0) {
            auto field = std::make_unique<Expr>();
            field->kind = Expr::Kind::Field;
            field->text = "len";
            field->lhs = var_expr(term.first.substr(2));
            atom = std::move(field);
        } else if (term.first.rfind("i:", 0) == 0) {
            atom = int_expr(std::stoll(term.first.substr(2)));
        } else {
            return nullptr;
        }
        long long coeff = term.second;
        if (coeff != 1) {
            if (coeff == -1) {
                atom = mul_expr(int_expr(-1), std::move(atom));
            } else {
                atom = mul_expr(int_expr(coeff), std::move(atom));
            }
        }
        out = out ? add_expr(std::move(out), std::move(atom)) : std::move(atom);
    }
    if (form.offset != 0) {
        ExprPtr constant = int_expr(form.offset);
        out = out ? add_expr(std::move(out), std::move(constant)) : std::move(constant);
    }
    if (!out)
        out = int_expr(0);
    return out;
}

ExprPtr instantiate_self(const Expr& relation, const Expr& self) {
    std::unordered_map<std::string, const Expr*> subs;
    subs[kSelfPlaceholder] = &self;
    return substitute_expr(relation, subs);
}

std::string function_base_name(const std::string& name) {
    std::string out = name;
    size_t scope = out.rfind("::");
    if (scope != std::string::npos)
        out = out.substr(scope + 2);
    size_t instance = out.find('$');
    if (instance != std::string::npos)
        out = out.substr(0, instance);
    return out;
}

using PushBounds = std::map<std::string, std::pair<long long, long long>>;

void add_push_bounds(PushBounds& out, const PushBounds& in) {
    for (auto& entry : in) {
        auto& bounds = out[entry.first];
        bounds.first += entry.second.first;
        bounds.second += entry.second.second;
    }
}

PushBounds push_bounds_block(const Block& b, bool& safe) {
    PushBounds out;
    for (auto& s : b.stmts) {
        if (s->kind == Stmt::Kind::Assign && s->op == "+=" && s->expr &&
            s->expr->kind == Expr::Kind::Var && s->rhs && s->rhs->kind == Expr::Kind::List &&
            s->expr->ty && s->expr->ty->kind == Type::Kind::List) {
            auto& bounds = out[s->expr->text];
            bounds.first += 1;
            bounds.second += 1;
            continue;
        }
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            const Expr& cond = *s->expr;
            PushBounds then_bounds;
            PushBounds else_bounds;
            if (cond.then_e && cond.then_e->kind == Expr::Kind::Block && cond.then_e->block)
                then_bounds = push_bounds_block(*cond.then_e->block, safe);
            if (cond.else_e && cond.else_e->kind == Expr::Kind::Block && cond.else_e->block)
                else_bounds = push_bounds_block(*cond.else_e->block, safe);
            std::set<std::string> names;
            for (auto& entry : then_bounds)
                names.insert(entry.first);
            for (auto& entry : else_bounds)
                names.insert(entry.first);
            for (auto& name : names) {
                long long lo = std::numeric_limits<long long>::max();
                long long hi = 0;
                auto then_it = then_bounds.find(name);
                auto else_it = else_bounds.find(name);
                if (then_it != then_bounds.end()) {
                    lo = std::min(lo, then_it->second.first);
                    hi = std::max(hi, then_it->second.second);
                } else {
                    lo = std::min(lo, 0LL);
                }
                if (else_it != else_bounds.end()) {
                    lo = std::min(lo, else_it->second.first);
                    hi = std::max(hi, else_it->second.second);
                } else {
                    lo = std::min(lo, 0LL);
                }
                auto& bounds = out[name];
                bounds.first += lo;
                bounds.second += hi;
            }
            continue;
        }
        if (s->block) {
            PushBounds inner = push_bounds_block(*s->block, safe);
            add_push_bounds(out, inner);
            continue;
        }
        if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForCond ||
            s->kind == Stmt::Kind::ForIn) {
            safe = false;
            continue;
        }
        if (s->expr && s->expr->kind == Expr::Kind::Match) {
            safe = false;
            continue;
        }
    }
    return out;
}

struct Info {
    enum class K { Unknown, Int, Float, Bool, Str, Bytes, List, Map, Other };
    K kind = K::Unknown;
    TypePtr ty;
    bool set = false;

    Interval iv;
    bool has_iv = false;

    FloatInterval fiv;
    bool has_fiv = false;

    bool has_form = false;
    Form form;

    bool has_len = false;
    Interval len_iv;
    bool has_len_form = false;
    Form len_form;
    bool len_is_relation = false;

    std::optional<bool> truth;

    bool has_variant = false;
    std::string variant;
    std::vector<Info> variant_args;
    // True when the variant was invented by narrowing an otherwise unknown
    // subject with a wildcard-only pattern. Such a value is not a concrete
    // constructor and must not drive structural recursive inlining.
    bool variant_partial = false;
    // Facts about the fields of a record value, keyed by field name. They are
    // carried with the value so a call result keeps the guarantees stated by
    // the callee's record-field postconditions.
    std::unordered_map<std::string, Info> fields;
    std::shared_ptr<Expr> atom_expr;
    // Boolean relations that are true of this value. Expressions use the
    // placeholder variable `@self` for the value itself, so the facts survive
    // assignments, field projections, and returns.
    std::vector<std::shared_ptr<Expr>> guarantees;

    struct UB {
        std::string key;
        long long off = 0;
        bool strict = false;
    };
    std::vector<UB> ubs;

    std::vector<std::string> deps;

    std::string id_key;

    long long mod = 1;
    long long mod_rem = 0;

    bool known() const {
        return set && kind != K::Unknown;
    }

    bool has_lower() const {
        return has_iv && iv.has_lower();
    }
    bool has_upper() const {
        return has_iv && iv.has_upper();
    }

    std::string iv_text_of(const Interval& in) const {
        return in.text();
    }
    std::string iv_text() const {
        return iv.text();
    }

    void mark_dep(const std::string& p) {
        for (auto& d : deps)
            if (d == p)
                return;
        deps.push_back(p);
    }

    void invalidate() {
        ty = nullptr;
        set = false;
        kind = K::Unknown;
        has_iv = false;
        iv = Interval::any();
        has_fiv = false;
        fiv = FloatInterval::any();
        has_form = false;
        form = Form{};
        has_len = false;
        has_len_form = false;
        len_is_relation = false;
        len_iv = Interval::any();
        truth = std::nullopt;
        has_variant = false;
        variant.clear();
        variant_args.clear();
        variant_partial = false;
        fields.clear();
        atom_expr.reset();
        guarantees.clear();
        ubs.clear();
        deps.clear();
        id_key.clear();
        mod = 1;
        mod_rem = 0;
    }
};

using FactsMap = std::unordered_map<std::string, Info>;

Info bool_known(const TypePtr& ty, bool v);
bool e_is_constant(const Info& i);
Info join_infos(const Info& a, const Info& b);
void apply_summary(Info& result, const Info& summary);
void collect_fn_refs_expr(const Expr& e, std::unordered_set<std::string>& out);
void collect_fn_refs_block(const Block& b, std::unordered_set<std::string>& out);
void collect_call_names_expr(const Expr& e, std::unordered_set<std::string>& out);
void collect_call_names_block(const Block& b, std::unordered_set<std::string>& out);

Info::K kind_of_type(const TypePtr& ty) {
    if (!ty)
        return Info::K::Unknown;
    switch (ty->kind) {
    case Type::Kind::I8:
    case Type::Kind::I16:
    case Type::Kind::I32:
    case Type::Kind::I64:
    case Type::Kind::U8:
    case Type::Kind::U16:
    case Type::Kind::U32:
    case Type::Kind::U64:
    case Type::Kind::Rune:
        return Info::K::Int;
    case Type::Kind::F64:
        return Info::K::Float;
    case Type::Kind::Bool:
        return Info::K::Bool;
    case Type::Kind::Str:
        return Info::K::Str;
    case Type::Kind::Bytes:
        return Info::K::Bytes;
    case Type::Kind::List:
        return Info::K::List;
    case Type::Kind::Map:
        return Info::K::Map;
    default:
        return Info::K::Other;
    }
}

Info unknown_with_type(const TypePtr& ty) {
    Info f;
    f.set = true;
    f.ty = ty;
    f.kind = kind_of_type(ty);
    if (f.kind == Info::K::Float) {
        f.has_fiv = true;
        f.fiv = FloatInterval::any();
    }
    return f;
}

bool float_constant_of(const Info& info, double& out) {
    if (!info.has_fiv || info.fiv.full || !info.fiv.has_lower() || !info.fiv.has_upper() ||
        info.fiv.lo != info.fiv.hi)
        return false;
    if (std::isnan(info.fiv.lo))
        return false;
    out = info.fiv.lo;
    return true;
}

bool numeric_constant_of(const Info& info, double& out) {
    if (info.kind == Info::K::Float)
        return float_constant_of(info, out);
    if (info.kind != Info::K::Int)
        return false;
    if (info.has_form && !info.form.has_terms() && info.form.denom == 1) {
        out = static_cast<double>(info.form.offset);
        return true;
    }
    if (info.has_iv && info.iv.has_lower() && info.iv.has_upper() && info.iv.lo == info.iv.hi) {
        out = static_cast<double>(info.iv.lo);
        return true;
    }
    return false;
}

bool is_int_kind(Info::K k) {
    return k == Info::K::Int;
}
bool is_container_kind(Info::K k) {
    return k == Info::K::List || k == Info::K::Str || k == Info::K::Bytes || k == Info::K::Map;
}

enum class Tri { Unknown, False, True };

std::string predicate_key(const Expr& e) {
    return "@pred:" + expr_to_string(e);
}

std::string pattern_variant_name(const Pattern& pat) {
    if (pat.wildcard)
        return "";
    std::string name = pat.ctor;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos)
        name = name.substr(dot + 1);
    size_t sep = name.rfind("::");
    if (sep != std::string::npos)
        name = name.substr(sep + 2);
    return name;
}

std::vector<std::string> variant_names_of(const TypePtr& ty) {
    std::vector<std::string> out;
    auto collect = [&](const TypePtr& type) {
        if (!type)
            return;
        if (type->kind == Type::Kind::Option) {
            out = {"Some", "None"};
        } else if (type->kind == Type::Kind::Result) {
            out = {"Success", "Error"};
        } else if (type->kind == Type::Kind::Sum || type->kind == Type::Kind::Enum) {
            out.clear();
            for (auto& variant : type->variants)
                out.push_back(variant.name);
        }
    };
    collect(unrefined(ty));
    if (out.empty())
        collect(ty);
    return out;
}

Tri pattern_matches_values(const Pattern& pat, const std::vector<Info>& args) {
    bool all_known = true;
    for (size_t i = 0; i < pat.literals.size(); i++) {
        const PatternLiteral& literal = pat.literals[i];
        if (literal.kind == 0)
            continue;
        if (i >= args.size() || !args[i].known()) {
            all_known = false;
            continue;
        }
        const Info& value = args[i];
        bool equal = false;
        bool known = false;
        if (literal.kind == 1) {
            double number = 0.0;
            if (numeric_constant_of(value, number)) {
                equal = number == static_cast<double>(literal.integer);
                known = true;
            }
        } else if (literal.kind == 2) {
            if (value.kind == Info::K::Bool && value.truth) {
                equal = *value.truth == literal.boolean;
                known = true;
            }
        } else if (literal.kind == 3) {
            if (value.kind == Info::K::Str && !value.id_key.empty()) {
                equal = value.id_key == "s:" + literal.string;
                known = true;
            }
        } else if (literal.kind == 4) {
            double number = 0.0;
            if (float_constant_of(value, number)) {
                equal = number == literal.floating;
                known = true;
            }
        }
        if (known && !equal)
            return Tri::False;
        if (!known)
            all_known = false;
    }
    return all_known ? Tri::True : Tri::Unknown;
}

Tri negate_tri(Tri t) {
    if (t == Tri::Unknown)
        return Tri::Unknown;
    return t == Tri::True ? Tri::False : Tri::True;
}

Tri join_tri(Tri a, Tri b) {
    if (a == Tri::Unknown || b == Tri::Unknown)
        return Tri::Unknown;
    return a == b ? a : Tri::Unknown;
}

Info combine_equal_info(const Info& current, Info exact) {
    if (current.has_iv) {
        if (exact.has_iv)
            exact.iv.meet(current.iv);
        else {
            exact.has_iv = true;
            exact.iv = current.iv;
        }
    }
    if (!exact.has_form && current.has_form) {
        exact.has_form = true;
        exact.form = current.form;
    }
    if (exact.id_key.empty())
        exact.id_key = current.id_key;
    return exact;
}

class Engine {
public:
    explicit Engine(Program& program);

    void run();

private:
    struct Flow {
        bool returned = false;
        bool broke = false;
        bool continued = false;
    };

    struct Frame {
        FactsMap facts;
        bool dead = false;
        Flow flow;
    };

    Program& program_;
    std::unordered_map<std::string, TypePtr> types_;
    std::unordered_map<std::string, Function*> functions_;
    std::unordered_map<std::string, ContractDecl*> contracts_;
    std::unordered_map<std::string, Global*> globals_;
    std::unordered_set<std::string> global_eval_stack_;
    std::unordered_map<const Function*, bool> effect_free_cache_;
    std::unordered_set<const Function*> effect_free_stack_;

    Function* fn_ = nullptr;
    const Function* summarizing_fn_ = nullptr;
    std::unordered_map<const Function*, Info> summaries_;
    std::unordered_set<const Function*> summary_stack_;
    std::unordered_set<const Function*> inline_stack_;
    int structural_inline_depth_ = 0;
    std::vector<Info> summary_returns_;
    std::unordered_map<std::string, Info> summary_aliases_;
    std::unordered_map<std::string, Info> symbolic_values_;
    unsigned long long symbolic_counter_ = 0;
    unsigned long long binder_counter_ = 0;
    std::vector<std::string> equality_call_stack_;
    const Function* goal_fn_ = nullptr;
    std::shared_ptr<Expr> goal_relation_;
    bool goal_failed_ = false;
    std::vector<std::pair<const Expr*, bool>> path_assumptions_;
    bool summarizing_ = false;
    bool probing_predicate_ = false;
    int loop_depth_ = 0;
    std::unordered_set<const Expr*> reported_static_ifs_;

    void warn(Pos p, const std::string& message);
    void warn_critic(Pos p, const std::string& message, std::vector<std::string> notes);
    void report_error(Error err);
    void report_unproven(Error err);
    std::string state_hint(const FactsMap& facts, const Expr& clause) const;
    Error cannot_prove(Pos p, const Expr& clause, const std::string& kind, const FactsMap& facts,
                       const std::string& detail);

    std::string path_of(const Expr& e) const;
    std::vector<std::string> deps_of(const Expr& e, const FactsMap& facts) const;
    const Info* find_info(const FactsMap& facts, const std::string& path) const;
    void put(FactsMap& facts, const std::string& path, Info info);
    void invalidate_sweep(FactsMap& facts, const std::string& path);
    void invalidate_contents(FactsMap& facts, const std::string& path);

    void apply_result_len_summaries(const Function& callee, const Expr& call, FactsMap& facts,
                                    Info& result) const;
    void apply_result_field_postconditions(const Function& callee, const Expr& call, FactsMap& facts,
                                           Info& result);
    void apply_result_guarantees(const Function& callee, const Expr& call, FactsMap& facts,
                                 Info& result);
    std::vector<ExprPtr> return_guarantees(const Expr& value, const Info& info,
                                           const FactsMap& facts) const;
    bool guarantee_equality_value(const Expr& expr, const Expr& owner_expr, const Info& owner,
                                  FactsMap& facts, Info& out);
    bool guarantee_truth_value(const Expr& expr, const Expr& owner_expr, const Info& owner,
                               bool& out);
    bool prove_function_relation(Function& fn, const Expr& relation);
    void walk_goal_expr(const Expr& e, FactsMap& facts);
    void walk_goal_block(const Block& b, FactsMap& facts);

    Info eval(const Expr& e, FactsMap& facts);
    Info eval_int(const Expr& e);
    Info eval_unary(const Expr& e, FactsMap& facts);
    Info eval_arith(const Expr& e, const Info& a, const Info& b, const std::string& op);
    Info eval_concat(const Expr& e, const Info& a, const Info& b);
    Info eval_binary(const Expr& e, FactsMap& facts);
    Info eval_cast(const Expr& e, FactsMap& facts);
    Info eval_field(const Expr& e, FactsMap& facts);
    bool container_len_of(const Expr& e, const FactsMap& facts, Info& out) const;
    Info eval_index(const Expr& e, FactsMap& facts);
    Info eval_list_lit(const Expr& e, FactsMap& facts);
    Info eval_record_lit(const Expr& e, FactsMap& facts);
    Info eval_call(const Expr& e, FactsMap& facts);
    Info function_summary(Function& fn);
    Info inline_function_body(Function& fn, const std::vector<Info>& args);
    Info eval_slice(const Expr& e, FactsMap& facts);
    Info try_fold_pure(const Function& fn, const Expr& call, FactsMap& facts);
    Info eval_if(const Expr& e, FactsMap& facts);
    Info eval_match(const Expr& e, FactsMap& facts);
    Info eval_block_expr(const Expr& e, FactsMap& facts);
    Info eval_try(const Expr& e, FactsMap& facts);
    Info eval_is(const Expr& e, FactsMap& facts);

    Tri compare(const Info& a, const Info& b, const std::string& op) const;
    bool value_form_of(const Expr& e, const FactsMap& facts, Form& out) const;
    std::optional<long long> form_difference(const Form& a, const Form& b) const;

    Tri judge(const Expr& clause, FactsMap& facts, const std::optional<Info>& result,
              std::vector<std::pair<std::string, Info>>& result_names, bool* refuted,
              const Expr* result_expr = nullptr,
              const std::vector<std::pair<std::string, const Expr*>>* bindings = nullptr);
    void check_clause(const Function& callee, const Contract& clause, const Expr& call,
                      FactsMap& facts, bool definition);
    void check_call_contracts(Function& callee, const Expr& call, FactsMap& facts);

    void check_construction(const Expr& e, const TypePtr& type, FactsMap& facts);
    void check_decl_invariant(const TypePtr& type, const Info& value, Pos pos, FactsMap& facts);
    void check_bounds(const Expr& index_expr, const Expr& base_expr, FactsMap& facts);
    void check_bounds_detail(const Expr& index_expr, const std::string& base_path, FactsMap& facts,
                             bool len_known, long long upper_bound, const Info& index);

    void narrow(const Expr& cond, FactsMap& facts, bool wanted, bool* dead);
    void narrow_atom(const Expr& cond, FactsMap& facts, bool wanted, bool* dead);
    void narrow_is(const Expr& cond, FactsMap& facts, bool wanted, bool* dead);
    void assume_pattern(const Expr& subject_expr, const Pattern& pat, const Info& subject,
                        FactsMap& facts, bool* dead);
    void narrow_int_literal(FactsMap& facts, const Expr& path_expr, const std::string& op,
                            long long literal, bool* dead);
    void narrow_float_literal(FactsMap& facts, const Expr& path_expr, const std::string& op,
                              double literal, bool* dead);
    void narrow_len_literal(FactsMap& facts, const Expr& len_expr, const std::string& op,
                            long long literal, bool* dead);

    void walk_block(const Block& b, Frame& fr);
    void walk_stmt(const Stmt& s, Frame& fr);
    void walk_assign(const Stmt& s, Frame& fr);
    void check_static_if(const Expr& e, Tri t);
    void walk_if(const Expr& e, Frame& fr);
    void walk_match_stmt(const Expr& e, Frame& fr);
    void walk_for_range(const Stmt& s, Frame& fr);
    void walk_for_in(const Stmt& s, Frame& fr);
    void walk_for_cond(const Stmt& s, Frame& fr);
    void check_loop_invariants(const Stmt& s, const FactsMap& facts);
    void check_loop_invariant_step(const Stmt& s, const FactsMap& facts,
                                   const std::unordered_set<std::string>& mutated,
                                   const std::vector<bool>& assumed, const std::string& loop_var,
                                   const std::string& phase, bool skip_stale);
    void assume_loop_invariants(const Stmt& s, FactsMap& facts,
                                std::vector<bool>* assumed = nullptr);
    bool invariant_touches_assigned(const Expr& inv, const std::unordered_set<std::string>& mutated,
                                    const std::string& loop_var) const;
    bool body_has_early_exit(const Block& body);
    void derive_invariants(const Stmt& s, FactsMap& out, const Frame& body);
    void check_postconditions(Frame& fr, const Expr* result_expr, const Info& result);
    void check_postconditions_expr(Frame& fr, const Expr& expr);
    void collect_result_guarantees(const Expr& expr, FactsMap& facts,
                                   std::vector<ExprPtr>& out);
    void reset_loop_facts(FactsMap& facts, const FactsMap& original,
                          const std::unordered_set<std::string>& mutated);
    void apply_halving_bounds(const Stmt& s, const FactsMap& before, FactsMap& after);

    struct LoopPush {
        std::string container;
        bool conditionally = false;
    };
    void collect_pushes(const Block& body, std::vector<LoopPush>& out, bool conditional);
    void collect_assigned(const Block& b, std::unordered_set<std::string>& out);
    void collect_length_assigned(const Block& b, std::unordered_set<std::string>& out);
    bool body_has_break(const Block& body);
    bool body_has_nested_loop(const Block& body);
    bool body_assigns(const Block& body, const std::string& path);

    Function* function_named(const std::string& name) const;
    TypePtr type_named(const std::string& name) const;
    bool function_is_effect_free(Function& fn);
    bool is_constructor_name(const std::string& name) const;

    void verify_function(Function& fn);
    void analyze_function(Function& fn, bool check_post);
    void ensure_requirements(Function& fn);
    void remember_inferred_pre(const Function& fn, const Expr& clause);
    bool can_infer_precondition(const Function& fn, const Expr& clause) const;

    std::unordered_map<const Function*, std::vector<Contract>> inferred_pres_;
    std::unordered_set<const Function*> requirements_ready_;
    std::unordered_set<const Function*> requirements_in_flight_;
    std::unordered_set<std::string> called_names_;
    bool suppress_reports_ = false;
    bool analyzing_requirements_ = false;
};

Engine::Engine(Program& program) : program_(program) {
    for (auto& t : program.types)
        if (!t->name.empty())
            types_.insert_or_assign(t->name, t);
    for (auto& f : program.functions)
        if (!f->name.empty())
            functions_.insert_or_assign(f->name, f.get());
    for (auto& c : program.contracts)
        if (!c->name.empty())
            contracts_.insert_or_assign(c->name, c.get());
    for (auto& g : program.globals)
        if (!g.name.empty())
            globals_.insert_or_assign(g.name, &g);
}

void Engine::run() {
    // Discover which functions are actually called. Precondition inference is
    // only sound for a wrapper whose obligations are re-checked at its call
    // sites, so an uncalled private function keeps reporting them directly.
    std::unordered_set<std::string> called_raw;
    for (auto& fn : program_.functions) {
        if (!fn)
            continue;
        if (fn->arrow)
            collect_call_names_expr(*fn->arrow, called_raw);
        if (fn->body)
            collect_call_names_block(*fn->body, called_raw);
    }
    for (auto& test : program_.tests) {
        if (test && test->body)
            collect_call_names_block(*test->body, called_raw);
    }
    for (auto& global : program_.globals) {
        if (global.expr)
            collect_call_names_expr(*global.expr, called_raw);
    }
    for (auto& name : called_raw)
        called_names_.insert(function_base_name(name));

    std::unordered_set<Function*> reachable;
    std::vector<Function*> work;
    auto add = [&](Function* fn) {
        if (fn && reachable.insert(fn).second)
            work.push_back(fn);
    };
    auto add_refs = [&](const std::unordered_set<std::string>& refs) {
        for (auto& name : refs)
            add(function_named(name));
    };

    for (auto& fn : program_.functions)
        if (fn && fn->module == program_.module)
            add(fn.get());
    for (auto& test : program_.tests) {
        if (!test || test->module != program_.module || !test->body)
            continue;
        std::unordered_set<std::string> refs;
        collect_fn_refs_block(*test->body, refs);
        add_refs(refs);
    }
    for (auto& global : program_.globals) {
        if (global.module != program_.module || !global.expr)
            continue;
        std::unordered_set<std::string> refs;
        collect_fn_refs_expr(*global.expr, refs);
        add_refs(refs);
    }

    while (!work.empty()) {
        Function* fn = work.back();
        work.pop_back();
        std::unordered_set<std::string> refs;
        if (fn->arrow)
            collect_fn_refs_expr(*fn->arrow, refs);
        if (fn->body)
            collect_fn_refs_block(*fn->body, refs);
        for (auto& clause : fn->contracts) {
            if (clause.expr)
                collect_fn_refs_expr(*clause.expr, refs);
            for (auto& arg : clause.args)
                if (arg)
                    collect_fn_refs_expr(*arg, refs);
        }
        add_refs(refs);
    }

    for (auto& fn : program_.functions) {
        if (!fn || fn->is_extern || fn->is_lambda)
            continue;
        if (!fn->body && !fn->arrow)
            continue;
        if (!fn->type_params.empty())
            continue;
        if (!reachable.count(fn.get()))
            continue;
        verify_function(*fn);
    }
}

void Engine::warn(Pos p, const std::string& message) {
    for (auto& w : program_.warnings)
        if (w.pos.line == p.line && w.pos.col == p.col && w.message == message)
            return;
    program_.warnings.push_back(Warning{p, message, false, {}});
}

void Engine::warn_critic(Pos p, const std::string& message, std::vector<std::string> notes) {
    for (auto& w : program_.warnings)
        if (w.critic && w.pos.line == p.line && w.pos.col == p.col && w.message == message)
            return;
    program_.warnings.push_back(Warning{p, message, true, std::move(notes)});
}

Function* Engine::function_named(const std::string& name) const {
    auto it = functions_.find(name);
    return it == functions_.end() ? nullptr : it->second;
}

TypePtr Engine::type_named(const std::string& name) const {
    auto it = types_.find(name);
    return it == types_.end() ? nullptr : it->second;
}

bool Engine::is_constructor_name(const std::string& name) const {
    std::string n = name;
    size_t dollar = n.find('$');
    if (dollar != std::string::npos)
        n = n.substr(0, dollar);
    size_t dot = n.rfind('.');
    if (dot != std::string::npos)
        n = n.substr(dot + 1);
    size_t scope = n.rfind("::");
    if (scope != std::string::npos)
        n = n.substr(scope + 2);
    if (n == "Some" || n == "None" || n == "Success" || n == "Error")
        return true;
    for (auto& entry : types_) {
        TypePtr type = entry.second;
        if (!type)
            continue;
        if (type->kind != Type::Kind::Sum && type->kind != Type::Kind::Enum)
            continue;
        for (auto& variant : type->variants)
            if (variant.name == n)
                return true;
    }
    return false;
}

bool Engine::function_is_effect_free(Function& fn) {
    auto cached = effect_free_cache_.find(&fn);
    if (cached != effect_free_cache_.end())
        return cached->second;
    if (effect_free_stack_.count(&fn))
        return false;
    effect_free_stack_.insert(&fn);

    bool ok = true;
    std::unordered_set<std::string> params;
    for (auto& param : fn.params)
        params.insert(param.name);

    std::unordered_set<std::string> assigned;
    if (fn.body)
        collect_assigned(*fn.body, assigned);
    for (auto& path : assigned) {
        size_t cut = path.find_first_of(".[");
        std::string base = cut == std::string::npos ? path : path.substr(0, cut);
        if (params.count(base) || globals_.count(base)) {
            ok = false;
            break;
        }
    }

    if (ok) {
        std::unordered_set<std::string> refs;
        if (fn.arrow)
            collect_call_names_expr(*fn.arrow, refs);
        if (fn.body)
            collect_call_names_block(*fn.body, refs);
        static const std::unordered_set<std::string> kEffectFreeBuiltins = {
            "bytes::new", "bytes::append", "bytes::slice", "bytes::from_str",
            "str::slice"};
        std::string self = fn.name;
        size_t self_sep = self.find('$');
        if (self_sep != std::string::npos)
            self = self.substr(0, self_sep);
        for (auto& ref : refs) {
            std::string base = ref;
            size_t sep = base.find('$');
            if (sep != std::string::npos)
                base = base.substr(0, sep);
            if (ref == fn.name || base == self || kEffectFreeBuiltins.count(ref))
                continue;
            Function* callee = function_named(ref);
            if (!callee && is_constructor_name(ref))
                continue;
            if (!callee || callee->is_extern || (!callee->pure && !function_is_effect_free(*callee))) {
                ok = false;
                break;
            }
        }
    }

    effect_free_stack_.erase(&fn);
    effect_free_cache_[&fn] = ok;
    return ok;
}

std::string Engine::path_of(const Expr& e) const {
    switch (e.kind) {
    case Expr::Kind::Var:
        if (e.text.empty() || e.text == "_")
            return "";
        return e.text;
    case Expr::Kind::Field: {
        if (!e.lhs || e.text.empty() || e.text == "len" || e.text == "capacity")
            return "";
        std::string base = path_of(*e.lhs);
        if (base.empty())
            return "";
        return base + "." + e.text;
    }
    case Expr::Kind::Index:
        if (!e.lhs)
            return "";
        return "";
    default:
        return "";
    }
}

void collect_paths(const Expr& e, std::unordered_set<std::string>& out) {
    switch (e.kind) {
    case Expr::Kind::Var:
        if (!e.text.empty() && e.text != "_")
            out.insert(e.text);
        return;
    case Expr::Kind::Field:
        if (e.lhs)
            collect_paths(*e.lhs, out);
        return;
    case Expr::Kind::Unary:
    case Expr::Kind::Cast:
    case Expr::Kind::Is:
    case Expr::Kind::Try:
        if (e.lhs)
            collect_paths(*e.lhs, out);
        return;
    case Expr::Kind::Binary:
    case Expr::Kind::Index:
        if (e.lhs)
            collect_paths(*e.lhs, out);
        if (e.rhs)
            collect_paths(*e.rhs, out);
        return;
    case Expr::Kind::Call:
        for (auto& a : e.args)
            if (a)
                collect_paths(*a, out);
        if (e.method_call && e.args.empty() && e.lhs)
            collect_paths(*e.lhs, out);
        return;
    case Expr::Kind::RecordLit:
    case Expr::Kind::List:
        for (auto& a : e.args)
            if (a)
                collect_paths(*a, out);
        return;
    case Expr::Kind::If:
        if (e.cond)
            collect_paths(*e.cond, out);
        if (e.then_e)
            collect_paths(*e.then_e, out);
        if (e.else_e)
            collect_paths(*e.else_e, out);
        return;
    case Expr::Kind::Match:
        if (e.lhs)
            collect_paths(*e.lhs, out);
        for (auto& arm : e.arms)
            if (arm.body)
                collect_paths(*arm.body, out);
        return;
    case Expr::Kind::Block:
        if (e.block)
            for (auto& s : e.block->stmts) {
                if (s->expr)
                    collect_paths(*s->expr, out);
                if (s->rhs)
                    collect_paths(*s->rhs, out);
                if (s->cond)
                    collect_paths(*s->cond, out);
                if (s->lo)
                    collect_paths(*s->lo, out);
                if (s->hi)
                    collect_paths(*s->hi, out);
                if (s->block)
                    ;
            }
        return;
    case Expr::Kind::Interp:
        for (auto& part : e.interp)
            if (part.expr)
                collect_paths(*part.expr, out);
        return;
    default:
        return;
    }
}

void collect_fn_refs_expr(const Expr& e, std::unordered_set<std::string>& out);

void collect_fn_refs_stmt(const Stmt& s, std::unordered_set<std::string>& out);

void collect_fn_refs_block(const Block& b, std::unordered_set<std::string>& out) {
    for (auto& s : b.stmts)
        if (s)
            collect_fn_refs_stmt(*s, out);
}

void collect_fn_refs_expr(const Expr& e, std::unordered_set<std::string>& out) {
    switch (e.kind) {
    case Expr::Kind::Var:
        if (!e.text.empty() && e.text != "_")
            out.insert(e.text);
        return;
    case Expr::Kind::Field:
    case Expr::Kind::Unary:
    case Expr::Kind::Cast:
    case Expr::Kind::Is:
    case Expr::Kind::Try:
        if (e.lhs)
            collect_fn_refs_expr(*e.lhs, out);
        return;
    case Expr::Kind::Binary:
    case Expr::Kind::Index:
        if (e.lhs)
            collect_fn_refs_expr(*e.lhs, out);
        if (e.rhs)
            collect_fn_refs_expr(*e.rhs, out);
        return;
    case Expr::Kind::Call:
        if (e.lhs)
            collect_fn_refs_expr(*e.lhs, out);
        if (!e.method_import.empty())
            out.insert(e.method_import);
        for (auto& a : e.args)
            if (a)
                collect_fn_refs_expr(*a, out);
        return;
    case Expr::Kind::RecordLit:
    case Expr::Kind::List:
        for (auto& a : e.args)
            if (a)
                collect_fn_refs_expr(*a, out);
        return;
    case Expr::Kind::If:
        if (e.cond)
            collect_fn_refs_expr(*e.cond, out);
        if (e.then_e)
            collect_fn_refs_expr(*e.then_e, out);
        if (e.else_e)
            collect_fn_refs_expr(*e.else_e, out);
        return;
    case Expr::Kind::Match:
        if (e.lhs)
            collect_fn_refs_expr(*e.lhs, out);
        for (auto& arm : e.arms)
            if (arm.body)
                collect_fn_refs_expr(*arm.body, out);
        return;
    case Expr::Kind::Block:
        if (e.block)
            collect_fn_refs_block(*e.block, out);
        return;
    case Expr::Kind::Interp:
        for (auto& part : e.interp)
            if (part.expr)
                collect_fn_refs_expr(*part.expr, out);
        return;
    case Expr::Kind::Lambda:
        if (e.arrow)
            collect_fn_refs_expr(*e.arrow, out);
        if (e.block)
            collect_fn_refs_block(*e.block, out);
        return;
    default:
        return;
    }
}

void collect_fn_refs_stmt(const Stmt& s, std::unordered_set<std::string>& out) {
    if (s.expr)
        collect_fn_refs_expr(*s.expr, out);
    if (s.rhs)
        collect_fn_refs_expr(*s.rhs, out);
    if (s.cond)
        collect_fn_refs_expr(*s.cond, out);
    if (s.lo)
        collect_fn_refs_expr(*s.lo, out);
    if (s.hi)
        collect_fn_refs_expr(*s.hi, out);
    for (auto& inv : s.invariants)
        if (inv)
            collect_fn_refs_expr(*inv, out);
    if (s.block)
        collect_fn_refs_block(*s.block, out);
}

void collect_call_names_expr(const Expr& e, std::unordered_set<std::string>& out);

void collect_call_names_block(const Block& b, std::unordered_set<std::string>& out) {
    for (auto& s : b.stmts) {
        if (!s)
            continue;
        if (s->expr)
            collect_call_names_expr(*s->expr, out);
        if (s->rhs)
            collect_call_names_expr(*s->rhs, out);
        if (s->cond)
            collect_call_names_expr(*s->cond, out);
        if (s->lo)
            collect_call_names_expr(*s->lo, out);
        if (s->hi)
            collect_call_names_expr(*s->hi, out);
        if (s->block)
            collect_call_names_block(*s->block, out);
    }
}

void collect_call_names_expr(const Expr& e, std::unordered_set<std::string>& out) {
    switch (e.kind) {
    case Expr::Kind::Field:
    case Expr::Kind::Unary:
    case Expr::Kind::Cast:
    case Expr::Kind::Is:
    case Expr::Kind::Try:
        if (e.lhs)
            collect_call_names_expr(*e.lhs, out);
        return;
    case Expr::Kind::Binary:
    case Expr::Kind::Index:
        if (e.lhs)
            collect_call_names_expr(*e.lhs, out);
        if (e.rhs)
            collect_call_names_expr(*e.rhs, out);
        return;
    case Expr::Kind::Call:
        if (e.lhs) {
            if (e.lhs->kind == Expr::Kind::Var)
                out.insert(e.lhs->text);
            else
                collect_call_names_expr(*e.lhs, out);
        }
        if (!e.method_import.empty())
            out.insert(e.method_import);
        for (auto& arg : e.args)
            if (arg)
                collect_call_names_expr(*arg, out);
        return;
    case Expr::Kind::RecordLit:
    case Expr::Kind::List:
        for (auto& arg : e.args)
            if (arg)
                collect_call_names_expr(*arg, out);
        return;
    case Expr::Kind::If:
        if (e.cond)
            collect_call_names_expr(*e.cond, out);
        if (e.then_e)
            collect_call_names_expr(*e.then_e, out);
        if (e.else_e)
            collect_call_names_expr(*e.else_e, out);
        return;
    case Expr::Kind::Match:
        if (e.lhs)
            collect_call_names_expr(*e.lhs, out);
        for (auto& arm : e.arms)
            if (arm.body)
                collect_call_names_expr(*arm.body, out);
        return;
    case Expr::Kind::Block:
        if (e.block)
            collect_call_names_block(*e.block, out);
        return;
    case Expr::Kind::Lambda:
        if (e.arrow)
            collect_call_names_expr(*e.arrow, out);
        if (e.block)
            collect_call_names_block(*e.block, out);
        return;
    case Expr::Kind::Interp:
        for (auto& part : e.interp)
            if (part.expr)
                collect_call_names_expr(*part.expr, out);
        return;
    default:
        return;
    }
}

void rename_expr_vars(Expr& e, const std::unordered_map<std::string, std::string>& ren);

void rename_block_vars(Block& b, const std::unordered_map<std::string, std::string>& ren) {
    for (auto& s : b.stmts) {
        if (!s)
            continue;
        if (s->expr)
            rename_expr_vars(*s->expr, ren);
        if (s->rhs)
            rename_expr_vars(*s->rhs, ren);
        if (s->cond)
            rename_expr_vars(*s->cond, ren);
        if (s->lo)
            rename_expr_vars(*s->lo, ren);
        if (s->hi)
            rename_expr_vars(*s->hi, ren);
        for (auto& inv : s->invariants)
            if (inv)
                rename_expr_vars(*inv, ren);
        if (s->block)
            rename_block_vars(*s->block, ren);
    }
}

// Rename free variable references while respecting the scopes introduced by
// nested match arms. This is used to alpha-rename pattern binders that would
// otherwise shadow an enclosing variable with the same name.
void rename_expr_vars(Expr& e, const std::unordered_map<std::string, std::string>& ren) {
    if (ren.empty())
        return;
    switch (e.kind) {
    case Expr::Kind::Var: {
        auto it = ren.find(e.text);
        if (it != ren.end())
            e.text = it->second;
        return;
    }
    case Expr::Kind::Field:
    case Expr::Kind::Unary:
    case Expr::Kind::Cast:
    case Expr::Kind::Is:
    case Expr::Kind::Try:
        if (e.lhs)
            rename_expr_vars(*e.lhs, ren);
        return;
    case Expr::Kind::Binary:
    case Expr::Kind::Index:
        if (e.lhs)
            rename_expr_vars(*e.lhs, ren);
        if (e.rhs)
            rename_expr_vars(*e.rhs, ren);
        return;
    case Expr::Kind::Call:
        if (e.lhs)
            rename_expr_vars(*e.lhs, ren);
        for (auto& arg : e.args)
            if (arg)
                rename_expr_vars(*arg, ren);
        return;
    case Expr::Kind::RecordLit:
    case Expr::Kind::List:
        for (auto& arg : e.args)
            if (arg)
                rename_expr_vars(*arg, ren);
        return;
    case Expr::Kind::If:
        if (e.cond)
            rename_expr_vars(*e.cond, ren);
        if (e.then_e)
            rename_expr_vars(*e.then_e, ren);
        if (e.else_e)
            rename_expr_vars(*e.else_e, ren);
        return;
    case Expr::Kind::Match:
        if (e.lhs)
            rename_expr_vars(*e.lhs, ren);
        for (auto& arm : e.arms) {
            auto inner = ren;
            for (auto& binder : arm.pat.binders)
                inner.erase(binder);
            if (arm.body)
                rename_expr_vars(*arm.body, inner);
        }
        return;
    case Expr::Kind::Interp:
        for (auto& part : e.interp)
            if (part.expr)
                rename_expr_vars(*part.expr, ren);
        return;
    case Expr::Kind::Block:
        if (e.block)
            rename_block_vars(*e.block, ren);
        return;
    default:
        return;
    }
}

bool function_is_recursive(const Function& fn) {
    if (fn.name.empty())
        return false;
    std::unordered_set<std::string> refs;
    if (fn.arrow)
        collect_fn_refs_expr(*fn.arrow, refs);
    if (fn.body)
        collect_fn_refs_block(*fn.body, refs);
    if (refs.count(fn.name))
        return true;
    size_t sep = fn.name.find('$');
    return sep != std::string::npos && refs.count(fn.name.substr(0, sep));
}

std::vector<std::string> Engine::deps_of(const Expr& e, const FactsMap& facts) const {
    std::unordered_set<std::string> gathered;
    collect_paths(e, gathered);
    std::vector<std::string> out;
    for (auto& p : gathered) {
        out.push_back(p);
        auto it = facts.find(p);
        if (it == facts.end())
            continue;
        for (auto& d : it->second.deps)
            if (std::find(out.begin(), out.end(), d) == out.end())
                out.push_back(d);
        if (it->second.has_len_form)
            for (auto& t : it->second.len_form.terms)
                if (t.first.rfind("v:", 0) == 0 || t.first.rfind("l:", 0) == 0) {
                    std::string key = t.first.substr(2);
                    if (std::find(out.begin(), out.end(), key) == out.end())
                        out.push_back(key);
                }
    }
    return out;
}

void Engine::invalidate_sweep(FactsMap& facts, const std::string& path) {
    // A field mutation also drops the cached field fact carried by the
    // enclosing record value.
    size_t dot = path.find('.');
    if (dot != std::string::npos) {
        std::string root = path.substr(0, dot);
        auto root_it = facts.find(root);
        Info* owner = root_it == facts.end() ? nullptr : &root_it->second;
        size_t start = dot + 1;
        while (owner) {
            size_t next = path.find('.', start);
            std::string field = path.substr(start, next == std::string::npos
                                                       ? std::string::npos
                                                       : next - start);
            if (next == std::string::npos) {
                owner->fields.erase(field);
                break;
            }
            auto child = owner->fields.find(field);
            if (child == owner->fields.end())
                break;
            owner = &child->second;
            start = next + 1;
        }
    }

    std::vector<std::string> doomed;
    std::string vkey = key_of_path(path);
    for (auto& entry : facts) {
        if (entry.first == path) {
            doomed.push_back(entry.first);
            continue;
        }
        const Info& info = entry.second;
        bool hit = false;
        for (auto& d : info.deps)
            if (d == path) {
                hit = true;
                break;
            }
        if (!hit && info.has_len_form) {
            auto t = info.len_form.terms.find(vkey);
            if (t != info.len_form.terms.end())
                hit = true;
        }
        if (!hit && path.size() + 1 < entry.first.size() && entry.first.rfind(path + ".", 0) == 0)
            hit = true;
        if (hit)
            doomed.push_back(entry.first);
    }
    for (auto& d : doomed) {
        auto it = facts.find(d);
        if (it == facts.end())
            continue;
        Info& info = it->second;
        if (!is_container_kind(info.kind)) {
            if (info.kind == Info::K::Other && info.ty && info.ty->kind == Type::Kind::Record) {
                Info fresh = unknown_with_type(info.ty);
                facts.insert_or_assign(d, std::move(fresh));
                continue;
            }
            facts.erase(it);
            continue;
        }
        Info::K kind = info.kind;
        TypePtr ty = info.ty;
        info.invalidate();
        info.set = true;
        info.kind = kind;
        info.ty = ty;
        info.has_len = true;
        info.len_iv = Interval::at_least(0);
        info.mark_dep(d);
    }
}

void Engine::invalidate_contents(FactsMap& facts, const std::string& path) {
    std::vector<std::string> doomed;
    for (auto& entry : facts) {
        bool hit = false;
        if (entry.first.size() > path.size() && entry.first.rfind(path + ".", 0) == 0)
            hit = true;
        if (!hit && entry.first.rfind("@pred:", 0) == 0) {
            for (auto& dep : entry.second.deps)
                if (dep == path) {
                    hit = true;
                    break;
                }
        }
        if (hit)
            doomed.push_back(entry.first);
    }
    for (auto& key : doomed)
        facts.erase(key);
}

Info Engine::eval_int(const Expr& e) {
    Info out;
    out.set = true;
    out.ty = e.ty;
    out.kind = Info::K::Int;
    long long v = e.unsigned_literal ? static_cast<long long>(e.uval) : e.ival;
    out.iv = clamp_interval(e.ty, Interval::point(v));
    out.has_iv = true;
    out.has_form = true;
    out.form = Form::constant(v);
    return out;
}

const Info* Engine::find_info(const FactsMap& facts, const std::string& path) const {
    auto it = facts.find(path);
    if (it == facts.end()) {
        for (auto& entry : facts)
            if (entry.first == path) {
                break;
            }
        return nullptr;
    }
    return &it->second;
}

Info Engine::eval(const Expr& e, FactsMap& facts) {
    if (e.kind == Expr::Kind::Binary && e.ty && e.ty->kind == Type::Kind::Bool) {
        if (const Info* atom = find_info(facts, predicate_key(e)))
            if (atom->kind == Info::K::Bool && atom->truth)
                return bool_known(e.ty, *atom->truth);
    }
    switch (e.kind) {
    case Expr::Kind::Lambda:
        return unknown_with_type(e.ty);
    case Expr::Kind::Int:
        return eval_int(e);
    case Expr::Kind::Bool: {
        Info out;
        out.set = true;
        out.kind = Info::K::Bool;
        out.ty = t_bool();
        out.truth = e.bval;
        return out;
    }
    case Expr::Kind::Float: {
        Info out = unknown_with_type(e.ty ? e.ty : t_f64());
        out.kind = Info::K::Float;
        out.has_fiv = true;
        out.fiv = FloatInterval::point(e.fval);
        return out;
    }
    case Expr::Kind::String: {
        Info out = unknown_with_type(e.ty);
        out.kind = Info::K::Str;
        out.has_len = true;
        out.len_iv = Interval::point(static_cast<long long>(e.text.size()));
        out.id_key = "s:" + e.text;
        return out;
    }
    case Expr::Kind::Var: {
        std::string p = path_of(e);
        if (const Info* info = p.empty() ? nullptr : find_info(facts, p)) {
            Info copy = *info;
            if (copy.id_key.empty() && !p.empty())
                copy.id_key = key_of_path(p);
            return copy;
        }
        if (!p.empty() && p.rfind("@sym:", 0) == 0) {
            auto sym = symbolic_values_.find(p);
            if (sym != symbolic_values_.end()) {
                Info copy = sym->second;
                if (copy.id_key.empty())
                    copy.id_key = p;
                return copy;
            }
        }
        if (!p.empty() && !global_eval_stack_.count(p)) {
            auto git = globals_.find(p);
            if (git != globals_.end() && git->second && git->second->expr) {
                Global* global = git->second;
                ExprPtr folded = eval_constant_expression(program_, *global->expr);
                const Expr* source = folded ? folded.get() : global->expr.get();
                global_eval_stack_.insert(p);
                Info value = eval(*source, facts);
                global_eval_stack_.erase(p);
                if (value.known()) {
                    value.ty = e.ty ? e.ty : global->type;
                    return value;
                }
            }
        }
        Info out = unknown_with_type(e.ty);
        if (e.ctor_type && e.ctor_variant) {
            out.has_variant = true;
            out.variant = e.ctor_variant->name;
        } else if (e.text == "None" && e.ty && e.ty->kind == Type::Kind::Option) {
            out.has_variant = true;
            out.variant = "None";
        }
        if (!p.empty()) {
            out.id_key = key_of_path(p);
            if (is_int_kind(out.kind)) {
                out.has_form = true;
                out.form = Form::term(key_of_path(p));
            }
        }
        return out;
    }
    case Expr::Kind::Field:
        return eval_field(e, facts);
    case Expr::Kind::Index:
        return eval_index(e, facts);
    case Expr::Kind::Unary:
        return eval_unary(e, facts);
    case Expr::Kind::Binary:
        return eval_binary(e, facts);
    case Expr::Kind::Cast:
        return eval_cast(e, facts);
    case Expr::Kind::Call:
        return eval_call(e, facts);
    case Expr::Kind::RecordLit:
        return eval_record_lit(e, facts);
    case Expr::Kind::List:
        return eval_list_lit(e, facts);
    case Expr::Kind::If:
        return eval_if(e, facts);
    case Expr::Kind::Match:
        return eval_match(e, facts);
    case Expr::Kind::Block:
        return eval_block_expr(e, facts);
    case Expr::Kind::Try:
        return eval_try(e, facts);
    case Expr::Kind::Is:
        return eval_is(e, facts);
    case Expr::Kind::Interp: {
        Info out;
        out.set = true;
        out.kind = Info::K::Str;
        out.ty = e.ty ? e.ty : t_str();
        long long lower = 0;
        long long upper = 0;
        bool exact = true;
        for (auto& part : e.interp) {
            if (!part.text.empty()) {
                lower += static_cast<long long>(part.text.size());
                upper += static_cast<long long>(part.text.size());
            }
            if (!part.expr)
                continue;
            Info value = eval(*part.expr, facts);
            long long part_lower = 0;
            long long part_upper = 0;
            bool have_lower = false;
            bool have_upper = false;
            if (part.spec.empty()) {
                if (value.kind == Info::K::Int) {
                    part_lower = 1;
                    have_lower = true;
                } else if (value.kind == Info::K::Bool) {
                    if (value.truth) {
                        part_lower = part_upper = *value.truth ? 4 : 5;
                        have_lower = have_upper = true;
                    } else {
                        part_lower = 4;
                        have_lower = true;
                    }
                } else if (value.kind == Info::K::Str) {
                    part_lower = 0;
                    have_lower = true;
                    if (value.has_len && value.len_iv.has_lower())
                        part_lower = std::max(0LL, value.len_iv.lo);
                    if (value.has_len && value.len_iv.has_upper()) {
                        part_upper = std::max(0LL, value.len_iv.hi);
                        have_upper = true;
                    }
                } else if (value.kind == Info::K::Float ||
                           (value.kind != Info::K::Unknown && value.kind != Info::K::Other)) {
                    part_lower = 1;
                    have_lower = true;
                }
            }
            lower += have_lower ? part_lower : 0;
            if (have_upper && exact)
                upper += part_upper;
            else
                exact = false;
        }
        out.has_len = true;
        if (exact)
            out.len_iv = Interval::range(lower, upper);
        else
            out.len_iv = Interval::at_least(lower);
        return out;
    }
    default:
        return unknown_with_type(e.ty);
    }
}

Info Engine::eval_unary(const Expr& e, FactsMap& facts) {
    if (!e.lhs)
        return unknown_with_type(e.ty);
    Info a = eval(*e.lhs, facts);
    if (e.op == "!") {
        Info out;
        out.set = true;
        out.kind = Info::K::Bool;
        out.ty = t_bool();
        if (a.truth)
            out.truth = !*a.truth;
        return out;
    }
    if (a.kind == Info::K::Float) {
        Info out = a;
        out.ty = e.ty ? e.ty : a.ty;
        if (e.op == "-" && a.has_fiv) {
            if (!a.fiv.full)
                out.fiv = FloatInterval::range(-a.fiv.hi, -a.fiv.lo);
            else
                out.fiv = FloatInterval::any();
            out.has_fiv = true;
        } else if (e.op != "-") {
            out.invalidate();
            out.set = true;
            out.ty = e.ty ? e.ty : a.ty;
            out.kind = Info::K::Float;
            out.has_fiv = true;
            out.fiv = FloatInterval::any();
        }
        return out;
    }
    if (!is_int_kind(a.kind))
        return unknown_with_type(e.ty);
    Info out = a;
    out.ty = e.ty;
    if (!a.has_iv || !a.has_lower() || !a.has_upper()) {
        out.has_iv = false;
        return out;
    }
    long long lo = a.iv.lo;
    long long hi = a.iv.hi;
    if (e.op == "-") {
        if (lo == LLONG_MIN || hi == LLONG_MIN)
            out.has_iv = false;
        else
            out.iv = clamp_interval(e.ty, Interval::range(-hi, -lo));
        out.has_form = false;
    } else if (e.op == "~") {
        if (lo == LLONG_MIN || hi == LLONG_MIN)
            out.has_iv = false;
        else
            out.iv = clamp_interval(e.ty, Interval::range(-hi - 1, -lo - 1));
        out.has_form = false;
    }
    return out;
}

std::optional<long long> Engine::form_difference(const Form& a, const Form& b) const {
    Form d = a;
    Form neg = b;
    neg.negate();
    d.add(neg);
    if (d.has_terms())
        return std::nullopt;
    return d.offset;
}

bool Engine::value_form_of(const Expr& e, const FactsMap& facts, Form& out) const {
    switch (e.kind) {
    case Expr::Kind::Int:
        out = Form::constant(e.unsigned_literal ? static_cast<long long>(e.uval) : e.ival);
        return true;
    case Expr::Kind::Var:
    case Expr::Kind::Field: {
        if (e.kind == Expr::Kind::Field && e.text == "len") {
            std::string base = e.lhs ? path_of(*e.lhs) : std::string();
            if (base.empty())
                return false;
            out = Form::term(key_of_len(base));
            return true;
        }
        std::string path = path_of(e);
        if (path.empty())
            return false;
        if (const Info* info = find_info(facts, path)) {
            if (info->has_form && !info->form.has_terms()) {
                out = Form::constant(info->form.offset);
                return true;
            }
            if (info->has_form) {
                out = info->form;
                return true;
            }
        }
        out = Form::term(key_of_path(path));
        return true;
    }
    case Expr::Kind::Unary: {
        if (!e.lhs)
            return false;
        Form inner;
        if (!value_form_of(*e.lhs, facts, inner))
            return false;
        if (e.op == "-") {
            inner.negate();
            out = inner;
            return true;
        }
        if (e.op == "~") {
            inner.negate();
            inner.offset -= 1;
            out = inner;
            return true;
        }
        return false;
    }
    case Expr::Kind::Binary: {
        if (!e.lhs || !e.rhs)
            return false;
        Form lhs, rhs;
        if (!value_form_of(*e.lhs, facts, lhs) || !value_form_of(*e.rhs, facts, rhs))
            return false;
        if (e.op == "+") {
            lhs.add(rhs);
            out = lhs;
            return true;
        }
        if (e.op == "-") {
            rhs.negate();
            lhs.add(rhs);
            out = lhs;
            return true;
        }
        if (e.op == "*") {
            if (!rhs.has_terms()) {
                lhs.scale(rhs.offset);
                out = lhs;
                return true;
            }
            if (!lhs.has_terms()) {
                rhs.scale(lhs.offset);
                out = rhs;
                return true;
            }
            return false;
        }
        return false;
    }
    case Expr::Kind::Cast:
        if (e.lhs)
            return value_form_of(*e.lhs, facts, out);
        return false;
    default:
        return false;
    }
}

std::optional<long long> fold_bitwise(const std::string& op, long long lhs, long long rhs,
                                      const TypePtr& ty) {
    int bits = int_bits_of_type(ty);
    bool uns = is_unsigned_int(ty);
    unsigned long long mask = bits >= 64 ? ~0ULL : ((1ULL << bits) - 1);
    unsigned long long x = static_cast<unsigned long long>(lhs) & mask;
    unsigned long long y = static_cast<unsigned long long>(rhs) & mask;
    unsigned long long r = 0;
    if (op == "&")
        r = x & y;
    else if (op == "|")
        r = x | y;
    else if (op == "^")
        r = x ^ y;
    else if (op == "<<" || op == ">>") {
        unsigned long long count = y & static_cast<unsigned long long>(bits - 1);
        if (op == "<<") {
            r = x << count;
        } else if (uns || count == 0) {
            r = x >> count;
        } else {
            r = x >> count;
            if ((x >> (bits - 1)) & 1ULL)
                r |= ~0ULL << (bits - count);
        }
    } else {
        return std::nullopt;
    }
    r &= mask;
    long long signed_r = bits >= 64 ? static_cast<long long>(r)
                                    : static_cast<long long>(r << (64 - bits)) >> (64 - bits);
    return uns ? static_cast<long long>(r) : signed_r;
}

long long wrap_to(long long value, int bits, bool uns) {
    if (bits >= 64)
        return value;
    unsigned long long mask = (1ULL << bits) - 1;
    unsigned long long raw = static_cast<unsigned long long>(value) & mask;
    if (uns)
        return static_cast<long long>(raw);
    return static_cast<long long>(raw << (64 - bits)) >> (64 - bits);
}

bool interval_shrink(const Interval& in, int bits, long long& lo, long long& hi) {
    if (!in.has_lower() || !in.has_upper())
        return false;
    unsigned long long mask = bits >= 64 ? ~0ULL : ((1ULL << bits) - 1);
    if (bits >= 64) {
        lo = in.lo;
        hi = in.hi;
        return true;
    }
    unsigned long long lo_u = static_cast<unsigned long long>(in.lo) & mask;
    unsigned long long span = static_cast<unsigned long long>(in.hi - in.lo);
    if ((in.hi < in.lo) || span >= mask) {
        lo = 0;
        hi = static_cast<long long>(mask);
        return true;
    }
    lo = static_cast<long long>(lo_u);
    hi = static_cast<long long>(lo_u + span);
    return true;
}

Info Engine::eval_arith(const Expr& e, const Info& a, const Info& b, const std::string& op) {
    TypePtr t = e.operand_type ? e.operand_type : e.ty;
    Info out = unknown_with_type(t);
    if (a.kind == Info::K::Float || b.kind == Info::K::Float) {
        out.kind = Info::K::Float;
        out.has_fiv = true;
        out.fiv = FloatInterval::any();
        if (op != "+" && op != "-" && op != "*" && op != "/")
            return out;
        double x = 0.0, y = 0.0;
        if (!numeric_constant_of(a, x) || !numeric_constant_of(b, y))
            return out;
        double r = 0.0;
        if (op == "+")
            r = x + y;
        else if (op == "-")
            r = x - y;
        else if (op == "*")
            r = x * y;
        else
            r = x / y;
        if (std::isnan(r))
            return out;
        out.fiv = FloatInterval::point(r);
        return out;
    }
    if (!is_int_kind(a.kind) || !is_int_kind(b.kind))
        return out;
    out.kind = Info::K::Int;
    int bits = int_bits_of_type(t);
    bool uns = is_unsigned_int(t);
    if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" &&
        op != "^" && op != "<<" && op != ">>")
        return out;

    if (op == "+" || op == "-") {
        if (a.has_form && b.has_form) {
            Form r = a.form;
            if (op == "+") {
                r.add(b.form);
            } else {
                Form neg = b.form;
                neg.negate();
                r.add(neg);
            }
            out.has_form = true;
            out.form = r;
        }
    } else if (op == "*" && a.has_form && b.has_form) {
        if (!b.form.has_terms() && b.form.denom == 1) {
            Form r = a.form;
            r.multiply(b.form.offset);
            out.has_form = true;
            out.form = r;
        } else if (!a.form.has_terms() && a.form.denom == 1) {
            Form r = b.form;
            r.multiply(a.form.offset);
            out.has_form = true;
            out.form = r;
        }
    } else if (op == "/" && a.has_form && b.has_form && !b.form.has_terms() && b.form.denom == 1 &&
               b.form.offset > 1) {
        Form r = a.form;
        r.denom = r.denom * b.form.offset;
        r.div_key = a.id_key;
        r.div_mod = b.form.offset;
        r.div_rem = 0;
        out.has_form = true;
        out.form = r;
        return out;
    }

    if ((op == "+" || op == "-") && b.has_form && !b.form.has_terms() &&
        b.form.denom == 1) {
        long long shift = op == "+" ? b.form.offset : -b.form.offset;
        for (auto& ub : a.ubs) {
            long long off = 0;
            if (__builtin_add_overflow(ub.off, shift, &off))
                continue;
            out.ubs.push_back(Info::UB{ub.key, off, ub.strict});
        }
    } else if (op == "+" && a.has_form && !a.form.has_terms() && a.form.denom == 1) {
        long long shift = a.form.offset;
        for (auto& ub : b.ubs) {
            long long off = 0;
            if (__builtin_add_overflow(ub.off, shift, &off))
                continue;
            out.ubs.push_back(Info::UB{ub.key, off, ub.strict});
        }
    }

    auto constant_of = [](const Info& i, long long& v) -> bool {
        if (i.has_iv && i.iv.has_lower() && i.iv.has_upper() && i.iv.lo == i.iv.hi) {
            v = i.iv.lo;
            return true;
        }
        if (i.has_form && !i.form.has_terms() && i.form.denom == 1) {
            v = i.form.offset;
            return true;
        }
        return false;
    };
    long long ac = 0, bc = 0;
    bool a_const = constant_of(a, ac);
    bool b_const = constant_of(b, bc);
    if (a_const && b_const) {
        if ((op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") &&
            fold_bitwise(op, ac, bc, t)) {
            out.iv = Interval::point(wrap_to(*fold_bitwise(op, ac, bc, t), bits, uns));
            out.has_iv = true;
            if ((op == "&" || op == "|" || op == "^") && out.form.denom == 1) {
                out.has_form = true;
                out.form = Form::constant(out.iv.lo);
            }
            return out;
        }
        if (op == "/" || op == "%") {
            if (bc == 0 || (ac == LLONG_MIN && bc == -1))
                return out;
            out.iv = Interval::point(wrap_to(op == "/" ? ac / bc : ac % bc, bits, uns));
            out.has_iv = true;
            out.has_form = true;
            out.form = Form::constant(out.iv.lo);
            return out;
        }
        if (op == "+" || op == "-" || op == "*") {
            if (bits >= 64) {
                unsigned long long raw = 0;
                if (op == "+")
                    raw = static_cast<unsigned long long>(ac) + static_cast<unsigned long long>(bc);
                else if (op == "-")
                    raw = static_cast<unsigned long long>(ac) - static_cast<unsigned long long>(bc);
                else
                    raw = static_cast<unsigned long long>(ac) * static_cast<unsigned long long>(bc);
                out.iv = Interval::point(static_cast<long long>(raw));
            } else {
                out.iv = Interval::point(
                    wrap_to(op == "+" ? ac + bc : (op == "-" ? ac - bc : ac * bc), bits, uns));
            }
            out.has_iv = true;
            out.has_form = true;
            out.form = Form::constant(out.iv.lo);
            return out;
        }
    }

    bool both =
        a.has_iv && b.has_iv && a.has_lower() && a.has_upper() && b.has_lower() && b.has_upper();
    bool a_finite = both;
    bool b_finite = both;

    if ((op == "+" || op == "-" || op == "*") && a_finite && b_finite) {
        long long lo = 0, hi = 0;
        bool overflow = false;
        if (op == "*") {
            if (__builtin_mul_overflow(a.iv.lo, b.iv.lo, &lo) ||
                __builtin_mul_overflow(a.iv.lo, b.iv.hi, &hi)) {
                overflow = true;
            } else {
                long long p3 = 0, p4 = 0;
                if (__builtin_mul_overflow(a.iv.hi, b.iv.lo, &p3) ||
                    __builtin_mul_overflow(a.iv.hi, b.iv.hi, &p4)) {
                    overflow = true;
                } else {
                    long long products[4] = {a.iv.lo * b.iv.lo, a.iv.lo * b.iv.hi,
                                             a.iv.hi * b.iv.lo, a.iv.hi * b.iv.hi};
                    lo = *std::min_element(products, products + 4);
                    hi = *std::max_element(products, products + 4);
                }
            }
        } else if (op == "+") {
            if (__builtin_add_overflow(a.iv.lo, b.iv.lo, &lo) ||
                __builtin_add_overflow(a.iv.hi, b.iv.hi, &hi))
                overflow = true;
        } else {
            if (__builtin_sub_overflow(a.iv.lo, b.iv.hi, &lo) ||
                __builtin_sub_overflow(a.iv.hi, b.iv.lo, &hi))
                overflow = true;
        }
        Interval type_iv;
        bool bounded = full_range(t, type_iv);
        if (overflow || (bounded && (lo < type_iv.lo || hi > type_iv.hi)))
            out.iv = bounded ? type_iv : Interval::any();
        else
            out.iv = clamp_interval(t, Interval::range(lo, hi));
        out.has_iv = true;
    } else if (op == "*") {
        bool a_nonneg = a.has_iv && a.has_lower() && a.iv.lo >= 0;
        bool b_nonneg = b.has_iv && b.has_lower() && b.iv.lo >= 0;
        if (a_nonneg && b_nonneg && a.iv.lo < (1LL << 30) && b.iv.lo < (1LL << 30)) {
            out.iv = clamp_interval(t, Interval::at_least(a.iv.lo * b.iv.lo));
            out.has_iv = true;
        }
    }

    if ((op == "/" || op == "%") && both) {
        long long divisor = b.iv.lo;
        bool point_div = divisor != 0 && b.iv.lo == b.iv.hi && a.iv.lo >= 0 && divisor > 0;
        if (point_div) {
            if (a.iv.lo == a.iv.hi) {
                out.iv = Interval::point(op == "/" ? a.iv.lo / divisor : a.iv.lo % divisor);
                out.has_iv = true;
                return out;
            }
            if (op == "/") {
                out.iv = Interval::range(0, a.iv.hi / divisor);
                out.has_iv = true;
            } else {
                out.iv = Interval::range(0, divisor - 1);
                out.has_iv = true;
            }
            return out;
        }
    }
    if (op == "/" && a.has_iv && a.has_lower() && a.iv.lo >= 0 && b.has_iv && b.has_lower() &&
        b.iv.lo >= 1) {
        out.has_iv = true;
        if (a.has_upper())
            out.iv = clamp_interval(t, Interval::range(0, a.iv.hi / b.iv.lo));
        else
            out.iv = clamp_interval(t, Interval::at_least(0));
        if (!a.id_key.empty())
            out.ubs.push_back(Info::UB{a.id_key, 0, false});
        return out;
    }
    if (!out.has_iv && (op == "+" || op == "-") && a.has_iv && b.has_form &&
        !b.form.has_terms() && b.form.denom == 1) {
        long long shift = op == "+" ? b.form.offset : -b.form.offset;
        long long lo = 0, hi = 0;
        bool ok = true;
        if (a.has_lower()) {
            if (__builtin_add_overflow(a.iv.lo, shift, &lo))
                ok = false;
        } else {
            lo = LLONG_MIN;
        }
        if (a.has_upper()) {
            if (__builtin_add_overflow(a.iv.hi, shift, &hi))
                ok = false;
        } else {
            hi = LLONG_MAX;
        }
        if (ok) {
            out.iv = clamp_interval(t, Interval::range(lo, hi));
            out.has_iv = true;
        }
    }
    if (op == "-" && !a.id_key.empty() && !b.ubs.empty()) {
        bool have_lower = false;
        long long lower = 0;
        for (auto& ub : b.ubs) {
            if (ub.key != a.id_key)
                continue;
            long long candidate = 0;
            if (__builtin_sub_overflow(0LL, ub.off, &candidate))
                continue;
            lower = have_lower ? std::max(lower, candidate) : candidate;
            have_lower = true;
        }
        if (have_lower) {
            if (!out.has_iv) {
                out.iv = Interval::any();
                out.has_iv = true;
            }
            out.iv.meet(Interval::at_least(lower));
        }
    }
    return out;
}

Info Engine::eval_concat(const Expr& e, const Info& a, const Info& b) {
    Info out;
    out.set = true;
    out.kind = a.kind;
    out.ty = e.ty ? e.ty : a.ty;
    auto length_form = [](const Info& value, Form& form) {
        if (value.has_len_form) {
            form = value.len_form;
            return true;
        }
        if (value.has_len && value.len_iv.points_at(value.len_iv.lo)) {
            form = Form::constant(value.len_iv.lo);
            return true;
        }
        return false;
    };
    Form left_form, right_form;
    bool left_known = length_form(a, left_form);
    bool right_known = length_form(b, right_form);
    if (left_known && right_known) {
        out.has_len_form = true;
        out.len_form = left_form;
        out.len_form.add(right_form);
    } else if (a.has_len && a.len_iv.has_lower() && b.has_len && b.len_iv.has_lower()) {
        out.has_len = true;
        long long lo = a.len_iv.lo + b.len_iv.lo;
        if (a.len_iv.has_upper() && b.len_iv.has_upper())
            out.len_iv = Interval::range(lo, a.len_iv.hi + b.len_iv.hi);
        else
            out.len_iv = Interval::at_least(lo);
    }
    for (auto& d : a.deps)
        out.mark_dep(d);
    for (auto& d : b.deps)
        out.mark_dep(d);
    return out;
}

Tri Engine::compare(const Info& a, const Info& b, const std::string& op) const {
    Tri t = Tri::Unknown;
    if ((op == "==" || op == "!=") && !a.id_key.empty() && a.id_key == b.id_key)
        return op == "==" ? Tri::True : Tri::False;
    if ((op == "==" || op == "!=") && a.has_form && b.has_form && a.form.same(b.form))
        return op == "==" ? Tri::True : Tri::False;
    if (a.kind == Info::K::Bool && b.kind == Info::K::Bool && a.truth && b.truth) {
        bool eq = *a.truth == *b.truth;
        if (op == "==")
            return eq ? Tri::True : Tri::False;
        if (op == "!=")
            return eq ? Tri::False : Tri::True;
        return Tri::Unknown;
    }
    if ((op == "==" || op == "!=") && a.has_variant && b.has_variant &&
        a.variant != b.variant)
        return op == "==" ? Tri::False : Tri::True;
    if (a.kind == Info::K::Str && b.kind == Info::K::Str) {
        if (!a.id_key.empty() && a.id_key == b.id_key) {
            if (op == "==" || op == "<=" || op == ">=")
                return Tri::True;
            if (op == "!=" || op == "<" || op == ">")
                return Tri::False;
        }
        return Tri::Unknown;
    }
    if (a.kind == Info::K::Float || b.kind == Info::K::Float) {
        auto exact_compare = [&](double x, double y) -> Tri {
            if (op == "==")
                return x == y ? Tri::True : Tri::False;
            if (op == "!=")
                return x != y ? Tri::True : Tri::False;
            if (op == "<")
                return x < y ? Tri::True : Tri::False;
            if (op == "<=")
                return x <= y ? Tri::True : Tri::False;
            if (op == ">")
                return x > y ? Tri::True : Tri::False;
            if (op == ">=")
                return x >= y ? Tri::True : Tri::False;
            return Tri::Unknown;
        };
        double x = 0.0, y = 0.0;
        if (numeric_constant_of(a, x) && numeric_constant_of(b, y))
            return exact_compare(x, y);
        if (a.has_fiv && b.has_fiv) {
            const FloatInterval& ai = a.fiv;
            const FloatInterval& bi = b.fiv;
            if (ai.has_upper() && bi.has_lower()) {
                if (ai.hi < bi.lo) {
                    if (op == "<" || op == "<=" || op == "!=")
                        return Tri::True;
                    if (op == ">" || op == ">=" || op == "==")
                        return Tri::False;
                }
                if (ai.hi <= bi.lo) {
                    if (op == "<=")
                        return Tri::True;
                    if (op == ">")
                        return Tri::False;
                }
            }
            if (ai.has_lower() && bi.has_upper()) {
                if (ai.lo > bi.hi) {
                    if (op == ">" || op == ">=" || op == "!=")
                        return Tri::True;
                    if (op == "<" || op == "<=" || op == "==")
                        return Tri::False;
                }
                if (ai.lo >= bi.hi) {
                    if (op == ">=")
                        return Tri::True;
                    if (op == "<")
                        return Tri::False;
                }
            }
        }
        return Tri::Unknown;
    }
    if (a.has_len_form && b.has_len_form && a.len_form.same(b.len_form)) {
        if (op == "==" || op == "<=" || op == ">=")
            return Tri::True;
        if (op == "!=" || op == "<" || op == ">")
            return Tri::False;
        return Tri::Unknown;
    }
    if (!a.has_iv || !b.has_iv) {
        if (a.has_form && b.has_form) {
            if (auto diff = form_difference(a.form, b.form)) {
                long long d = *diff;
                if (op == "==")
                    return d == 0 ? Tri::True : Tri::False;
                if (op == "!=")
                    return d != 0 ? Tri::True : Tri::False;
                if (op == "<")
                    return d < 0 ? Tri::True : Tri::False;
                if (op == "<=")
                    return d <= 0 ? Tri::True : Tri::False;
                if (op == ">")
                    return d > 0 ? Tri::True : Tri::False;
                if (op == ">=")
                    return d >= 0 ? Tri::True : Tri::False;
            }
        }
        return Tri::Unknown;
    }
    bool a_point = a.iv.has_lower() && a.iv.has_upper() && a.iv.lo == a.iv.hi;
    bool b_point = b.iv.has_lower() && b.iv.has_upper() && b.iv.lo == b.iv.hi;
    long long a_const = 0, b_const = 0;
    if (!a_point && a.has_form && !a.form.has_terms()) {
        a_point = true;
        a_const = a.form.offset;
    }
    if (!b_point && b.has_form && !b.form.has_terms()) {
        b_point = true;
        b_const = b.form.offset;
    }
    if (a_point && b_point) {
        long long x = (a.has_form && !a.form.has_terms()) ? a.form.offset : a.iv.lo;
        long long y = (b.has_form && !b.form.has_terms()) ? b.form.offset : b.iv.lo;
        if (op == "==")
            return x == y ? Tri::True : Tri::False;
        if (op == "!=")
            return x != y ? Tri::True : Tri::False;
        if (op == "<")
            return x < y ? Tri::True : Tri::False;
        if (op == "<=")
            return x <= y ? Tri::True : Tri::False;
        if (op == ">")
            return x > y ? Tri::True : Tri::False;
        if (op == ">=")
            return x >= y ? Tri::True : Tri::False;
    }
    if (!(a_point && b_point) && a.has_form && b.has_form) {
        if (auto diff = form_difference(a.form, b.form)) {
            long long d = *diff;
            if (op == "==")
                return d == 0 ? Tri::True : Tri::False;
            if (op == "!=")
                return d != 0 ? Tri::True : Tri::False;
            if (op == "<")
                return d < 0 ? Tri::True : Tri::False;
            if (op == "<=")
                return d <= 0 ? Tri::True : Tri::False;
            if (op == ">")
                return d > 0 ? Tri::True : Tri::False;
            if (op == ">=")
                return d >= 0 ? Tri::True : Tri::False;
        }
    }
    if (a.iv.has_upper() && b.iv.has_lower()) {
        if (a.iv.hi < b.iv.lo) {
            if (op == "<" || op == "<=" || op == "!=")
                return Tri::True;
            if (op == ">" || op == ">=" || op == "==")
                return Tri::False;
        }
        if (a.iv.hi == b.iv.lo && op == "<=")
            return Tri::True;
    }
    if (a.iv.has_lower() && b.iv.has_upper()) {
        if (a.iv.lo > b.iv.hi) {
            if (op == ">" || op == ">=" || op == "!=")
                return Tri::True;
            if (op == "<" || op == "<=" || op == "==")
                return Tri::False;
        }
        if (a.iv.lo == b.iv.hi && op == ">=")
            return Tri::True;
    }
    if (op == "<=" || op == "<" || op == ">=" || op == ">") {
        bool strict = op == "<" || op == ">";
        if (op == "<=" || op == "<") {
            if (!b.id_key.empty()) {
                for (auto& ub : a.ubs) {
                    if (ub.key != b.id_key)
                        continue;
                    if (op == "<=" || ub.strict || ub.off < 0)
                        return Tri::True;
                }
            }
            return Tri::Unknown;
        }
        return compare(b, a, strict ? "<" : "<=");
    }
    return Tri::Unknown;
}

Info Engine::eval_binary(const Expr& e, FactsMap& facts) {
    if (!e.lhs || !e.rhs)
        return unknown_with_type(e.ty);
    if (e.op == "&&" || e.op == "||") {
        Info a = eval(*e.lhs, facts);
        Info out;
        out.set = true;
        out.kind = Info::K::Bool;
        out.ty = t_bool();
        if (e.op == "&&" && a.truth && !*a.truth) {
            out.truth = false;
            return out;
        }
        if (e.op == "||" && a.truth && *a.truth) {
            out.truth = true;
            return out;
        }
        Info b = eval(*e.rhs, facts);
        if (e.op == "&&") {
            if ((a.truth && !*a.truth) || (b.truth && !*b.truth))
                out.truth = false;
            else if (a.truth && b.truth)
                out.truth = true;
        } else {
            if ((a.truth && *a.truth) || (b.truth && *b.truth))
                out.truth = true;
            else if (a.truth && b.truth)
                out.truth = false;
        }
        return out;
    }
    Info a = eval(*e.lhs, facts);
    Info b = eval(*e.rhs, facts);
    bool is_cmp =
        e.op == "==" || e.op == "!=" || e.op == "<" || e.op == "<=" || e.op == ">" || e.op == ">=";
    if (is_cmp) {
        Info out;
        out.set = true;
        out.kind = Info::K::Bool;
        out.ty = t_bool();
        Tri t = compare(a, b, e.op);
        if (t == Tri::True)
            out.truth = true;
        else if (t == Tri::False)
            out.truth = false;
        return out;
    }
    if (e.op == "+" && is_container_kind(a.kind) && is_container_kind(b.kind))
        return eval_concat(e, a, b);
    Info out = eval_arith(e, a, b, e.op);
    out.ty = e.ty ? e.ty : out.ty;
    return out;
}

Info Engine::eval_cast(const Expr& e, FactsMap& facts) {
    if (!e.lhs || !e.ty)
        return unknown_with_type(e.ty);
    Info a = eval(*e.lhs, facts);
    if (is_float(e.ty)) {
        Info out = unknown_with_type(e.ty);
        out.kind = Info::K::Float;
        double v = 0.0;
        if (numeric_constant_of(a, v)) {
            out.has_fiv = true;
            out.fiv = FloatInterval::point(v);
        }
        return out;
    }
    if (!is_int(e.ty))
        return unknown_with_type(e.ty);
    Info out = unknown_with_type(e.ty);
    if (!is_int_kind(a.kind) || !a.has_iv)
        return out;
    out.kind = Info::K::Int;
    if (a.iv.has_lower() && a.iv.has_upper() && a.iv.lo == a.iv.hi) {
        int bits = int_bits_of_type(e.ty);
        unsigned long long mask = bits >= 64 ? ~0ULL : ((1ULL << bits) - 1);
        unsigned long long raw = static_cast<unsigned long long>(a.iv.lo) & mask;
        long long signed_raw = bits >= 64
                                   ? static_cast<long long>(raw)
                                   : static_cast<long long>(raw << (64 - bits)) >> (64 - bits);
        out.iv = Interval::point(is_unsigned_int(e.ty) ? static_cast<long long>(raw) : signed_raw);
        out.has_iv = true;
        out.has_form = true;
        out.form = Form::constant(out.iv.lo);
        return out;
    }
    Interval clamped = clamp_interval(e.ty, a.iv);
    if (clamped.same(a.iv) || (is_unsigned_int(e.ty) && a.iv.has_lower() && a.iv.lo >= 0 &&
                               a.iv.has_upper() && clamped.has_upper() && a.iv.hi <= clamped.hi)) {
        out.iv = clamped;
        out.has_iv = true;
    }
    return out;
}

Info Engine::eval_field(const Expr& e, FactsMap& facts) {
    if (!e.lhs)
        return unknown_with_type(e.ty);

    if (e.text == "len") {
        Info out;
        std::string base = e.lhs ? path_of(*e.lhs) : std::string();
        Info src;
        if (e.lhs)
            src = eval(*e.lhs, facts);
        if (container_len_of(e, facts, out))
            return out;
        if (e.lhs && is_container_kind(src.kind)) {
            out = Info{};
            out.set = true;
            out.kind = Info::K::Int;
            out.ty = e.ty ? e.ty : t_i32();
            if (src.has_len) {
                out.has_iv = true;
                out.iv = clamp_interval(out.ty, src.len_iv);
            }
            if (src.has_len_form) {
                out.has_form = true;
                out.form = src.len_form;
            } else if (src.has_len && src.len_iv.points_at(src.len_iv.lo)) {
                out.has_form = true;
                out.form = Form::constant(src.len_iv.lo);
            } else if (!base.empty()) {
                out.has_form = true;
                out.form = Form::term(key_of_len(base));
            } else if (!src.id_key.empty()) {
                out.has_form = true;
                out.form = Form::term(src.id_key);
            }
            if (e.lhs) {
                Info equal;
                if (guarantee_equality_value(e, *e.lhs, src, facts, equal) &&
                    is_int_kind(equal.kind)) {
                    if (e.ty)
                        equal.ty = e.ty;
                    return combine_equal_info(out, equal);
                }
            }
            if (out.has_iv || out.has_form)
                return out;
        }
        return unknown_with_type(e.ty);
    }

    if (e.lhs->kind == Expr::Kind::RecordLit) {
        for (size_t i = 0; i < e.lhs->names.size() && i < e.lhs->args.size(); i++) {
            if (e.lhs->names[i] == e.text && e.lhs->args[i])
                return eval(*e.lhs->args[i], facts);
        }
    }

    std::string path = path_of(e);
    Info base = eval(*e.lhs, facts);
    if (!path.empty()) {
        if (const Info* info = find_info(facts, path))
            return *info;
    }
    auto field_fact = base.fields.find(e.text);
    if (field_fact != base.fields.end()) {
        Info fact = field_fact->second;
        if (!fact.ty)
            fact.ty = e.ty;
        if (!path.empty())
            facts.insert_or_assign(path, fact);
        return fact;
    }
    if (e.lhs->kind == Expr::Kind::Var) {
        TypePtr base_ty = type_named(e.lhs->text);
        if (base_ty && base_ty->kind == Type::Kind::Enum) {
            Info out = unknown_with_type(e.ty);
            out.kind = Info::K::Other;
            return out;
        }
    }
    Info out = unknown_with_type(e.ty);
    if (!path.empty()) {
        out.id_key = key_of_path(path);
        if (is_int_kind(out.kind)) {
            if (out.ty && is_int(out.ty)) {
                out.has_iv = true;
                out.iv = clamp_interval(out.ty, Interval::any());
            }
            out.has_form = true;
            out.form = Form::term(key_of_path(path));
        } else if (is_container_kind(out.kind)) {
            out.has_len = true;
            out.len_iv = Interval::at_least(0);
            out.has_len_form = true;
            out.len_form = Form::term(key_of_len(path));
        }
        facts.insert_or_assign(path, out);
    }
    return out;
}

bool Engine::container_len_of(const Expr& e, const FactsMap& facts, Info& out) const {
    if (!e.lhs)
        return false;
    std::string base = path_of(*e.lhs);
    if (base.empty())
        return false;
    const Info* src = find_info(facts, base);
    if (!src || !is_container_kind(src->kind))
        return false;
    out = Info{};
    out.set = true;
    out.kind = Info::K::Int;
    out.ty = e.ty ? e.ty : (e.lhs->ty && e.lhs->ty->kind == Type::Kind::List ? t_i32() : t_u64());
    if (src->has_len && src->len_iv.has_lower()) {
        out.has_iv = true;
        out.iv = clamp_interval(out.ty, src->len_iv);
        if (src->has_len_form && !src->len_form.has_terms())
            out.iv = Interval::point(src->len_iv.lo);
    }
    out.has_form = true;
    if (src->has_len_form)
        out.form = src->len_form;
    else if (src->has_len && src->len_iv.has_lower() && src->len_iv.has_upper() &&
             src->len_iv.lo == src->len_iv.hi)
        out.form = Form::constant(src->len_iv.lo);
    else
        out.form = Form::term(key_of_len(base));
    out.id_key = key_of_len(base);
    out.ubs = src->ubs;
    for (auto& d : src->deps)
        out.mark_dep(d);
    out.mark_dep(base);
    return true;
}

Info Engine::eval_index(const Expr& e, FactsMap& facts) {
    Info base = eval(*e.lhs, facts);
    check_bounds(*e.rhs, *e.lhs, facts);
    Info index = eval(*e.rhs, facts);
    TypePtr elem = nullptr;
    if (e.lhs->ty) {
        if (e.lhs->ty->kind == Type::Kind::List)
            elem = e.lhs->ty->elem;
        else if (e.lhs->ty->kind == Type::Kind::Map)
            elem = e.lhs->ty->value;
    }
    if ((e.lhs->ty && (e.lhs->ty->kind == Type::Kind::Str ||
                       e.lhs->ty->kind == Type::Kind::Bytes)) &&
        index.has_iv && index.has_lower() && index.has_upper() && index.iv.lo == index.iv.hi &&
        index.iv.lo >= 0 && base.id_key.rfind("s:", 0) == 0) {
        const std::string& text = base.id_key.substr(2);
        size_t at = static_cast<size_t>(index.iv.lo);
        if (at < text.size()) {
            Info out = unknown_with_type(e.ty ? e.ty : t_u8());
            out.kind = Info::K::Int;
            out.has_iv = true;
            out.iv = Interval::point(static_cast<unsigned char>(text[at]));
            out.has_form = true;
            out.form = Form::constant(out.iv.lo);
            return out;
        }
    }
    return unknown_with_type(elem ? elem : e.ty);
}

Info Engine::eval_list_lit(const Expr& e, FactsMap& facts) {
    for (auto& a : e.args)
        if (a)
            eval(*a, facts);
    Info out = unknown_with_type(e.ty);
    if (e.ty && e.ty->kind == Type::Kind::List) {
        out.kind = Info::K::List;
        out.has_len = true;
        out.len_iv = Interval::point(static_cast<long long>(e.args.size()));
    } else if (e.ty && e.ty->kind == Type::Kind::Map && e.map_literal) {
        out.kind = Info::K::Map;
        out.has_len = true;
        out.len_iv = Interval::point(static_cast<long long>(e.args.size() / 2));
    }
    return out;
}

Info Engine::eval_record_lit(const Expr& e, FactsMap& facts) {
    for (auto& a : e.args)
        if (a)
            eval(*a, facts);
    TypePtr type = e.ty;
    if (!type)
        return unknown_with_type(type);
    if (type->refinement || type->has_invariants())
        check_construction(e, type, facts);
    Info out = unknown_with_type(type);
    for (size_t i = 0; i < e.args.size() && i < e.names.size(); i++)
        out.mark_dep(e.names[i]);
    if (type->kind == Type::Kind::Record && !type->type_params.size()) {
        for (size_t i = 0; i < e.args.size() && i < e.names.size(); i++) {
            if (!e.args[i])
                continue;
            const Field* field = nullptr;
            for (auto& f : type->fields)
                if (f.name == e.names[i])
                    field = &f;
            if (!field || !field->type)
                continue;
            std::string field_path = std::string("{") + type_name(type) + "." + e.names[i] + "}";
            Info value = eval(*e.args[i], facts);
            if (!value.known())
                continue;
            Info stored = unknown_with_type(field->type);
            if (is_int_kind(value.kind) && is_int(field->type)) {
                if (value.has_iv) {
                    stored.has_iv = true;
                    stored.iv = clamp_interval(field->type, value.iv);
                }
                stored.has_form = true;
                stored.form = Form::term(key_of_path(field_path));
                stored.id_key = key_of_path(field_path);
            } else if (is_container_kind(value.kind)) {
                stored.kind = value.kind;
                stored.id_key = value.id_key;
                if (value.has_len_form) {
                    stored.has_len_form = true;
                    stored.len_form = value.len_form;
                }
                if (value.has_len) {
                    stored.has_len = true;
                    stored.len_iv = value.len_iv;
                }
            } else if (value.kind == Info::K::Bool && value.truth) {
                stored.truth = value.truth;
            } else if (value.kind == Info::K::Float && value.has_fiv) {
                stored.has_fiv = true;
                stored.fiv = value.fiv;
            } else if (value.kind == Info::K::Str) {
                stored.kind = Info::K::Str;
                stored.id_key = value.id_key;
                if (value.has_len) {
                    stored.has_len = true;
                    stored.len_iv = value.len_iv;
                }
                if (value.has_len_form) {
                    stored.has_len_form = true;
                    stored.len_form = value.len_form;
                }
            } else if (value.has_variant || !variant_names_of(value.ty).empty()) {
                stored = value;
                stored.ty = field->type;
            } else {
                continue;
            }
            for (auto& d : value.deps)
                stored.mark_dep(d);
            stored.guarantees = value.guarantees;
            stored.mark_dep(field_path);
            facts.insert_or_assign(field_path, stored);
            out.fields[e.names[i]] = std::move(stored);
        }
    }
    return out;
}

Info Engine::eval_call(const Expr& e, FactsMap& facts) {
    if (!e.lhs)
        return unknown_with_type(e.ty);
    std::string name;
    if (e.lhs->kind == Expr::Kind::Var) {
        name = e.lhs->text;
    } else if (e.lhs->kind == Expr::Kind::Field &&
               (e.ctor_type || e.ctor_variant ||
                (e.ty && (unrefined(e.ty)->kind == Type::Kind::Sum ||
                          unrefined(e.ty)->kind == Type::Kind::Enum)))) {
        name = e.lhs->text;
    } else {
        return unknown_with_type(e.ty);
    }

    if (name == "str::slice" || name == "bytes::slice")
        return eval_slice(e, facts);

    std::string target = !e.method_import.empty() ? e.method_import : name;
    if (e.method_call && !e.args.empty() && !e.method_import.empty())
        target = e.method_import;

    if (e.args.size() == 2 && e.args[0] && e.args[1] &&
        expr_to_string(*e.args[0]) == expr_to_string(*e.args[1])) {
        std::string op = function_base_name(name);
        std::string top = function_base_name(target);
        if (op == "lt" || top == "lt" || op == "gt" || top == "gt")
            return bool_known(e.ty, false);
        if (op == "le" || top == "le" || op == "ge" || top == "ge")
            return bool_known(e.ty, true);
    }

    bool builtin_call =
        e.builtin_list_get || e.builtin_list_reserve || e.builtin_list_resize ||
        e.builtin_map_get || e.builtin_map_remove || e.builtin_map_has ||
        e.builtin_map_keys || e.builtin_map_values;
    Function* callee = builtin_call ? nullptr : function_named(target);
    if (!builtin_call && !callee && e.method_call && !e.args.empty() && e.args[0] &&
        e.args[0]->ty) {
        TypePtr recv = e.args[0]->ty;
        for (auto& cand :
             {std::string(name), type_name(recv) + "." + name, std::string("seq::") + name}) {
            callee = function_named(cand);
            if (callee)
                break;
        }
    }

    if (e.ctor_type) {
        Info out = unknown_with_type(e.ty);
        for (auto& a : e.args) {
            if (!a)
                continue;
            Info arg = eval(*a, facts);
            out.variant_args.push_back(std::move(arg));
        }
        if (e.ctor_variant) {
            out.has_variant = true;
            out.variant = e.ctor_variant->name;
        }
        return out;
    }

    Info result = unknown_with_type(e.ty);
    std::vector<Info> arg_infos(e.args.size());
    for (size_t i = 0; i < e.args.size(); i++) {
        if (e.args[i])
            arg_infos[i] = eval(*e.args[i], facts);
    }

    if (e.args.size() == 2 && arg_infos.size() == 2) {
        std::string op = function_base_name(name);
        std::string top = function_base_name(target);
        bool same = false;
        if (arg_infos[0].has_form && arg_infos[1].has_form &&
            arg_infos[0].form.same(arg_infos[1].form))
            same = true;
        if (!arg_infos[0].id_key.empty() && arg_infos[0].id_key == arg_infos[1].id_key)
            same = true;
        if (same && (op == "lt" || top == "lt" || op == "gt" || top == "gt"))
            return bool_known(e.ty, false);
        if (same && (op == "le" || top == "le" || op == "ge" || top == "ge"))
            return bool_known(e.ty, true);
    }

    if (e.ty && e.ty->kind == Type::Kind::Bool) {
        bool truth = false;
        for (size_t i = 0; i < e.args.size(); i++) {
            if (!e.args[i] || !arg_infos[i].known())
                continue;
            if (guarantee_truth_value(e, *e.args[i], arg_infos[i], truth)) {
                Info known = bool_known(e.ty, truth);
                return known;
            }
        }
    }

    if (!callee && e.ty) {
        bool option_ctor = name == "Some" && e.ty->kind == Type::Kind::Option;
        bool result_ctor =
            (name == "Success" || name == "Error") && e.ty->kind == Type::Kind::Result;
        if ((option_ctor || result_ctor) && e.args.size() == 1) {
            result.has_variant = true;
            result.variant = name;
            result.variant_args = arg_infos;
        } else {
            TypePtr base_ty = unrefined(e.ty);
            std::string variant_name = name;
            size_t dot = variant_name.rfind('.');
            if (dot != std::string::npos)
                variant_name = variant_name.substr(dot + 1);
            size_t scope = variant_name.rfind("::");
            if (scope != std::string::npos)
                variant_name = variant_name.substr(scope + 2);
            if (base_ty && (base_ty->kind == Type::Kind::Sum ||
                            base_ty->kind == Type::Kind::Enum)) {
                for (auto& variant : base_ty->variants) {
                    if (variant.name != variant_name)
                        continue;
                    result.has_variant = true;
                    result.variant = variant.name;
                    result.variant_args = arg_infos;
                    break;
                }
            }
        }
    }

    if (e.method_call && !e.args.empty() && e.args[0]) {
        static const std::unordered_set<std::string> kMutating = {
            "resize", "append",  "push", "pop",    "insert",   "remove", "clear",
            "sort",   "reverse", "swap", "extend", "truncate", "fill",   "reserve"};
        if (kMutating.count(name)) {
            std::string recv = path_of(*e.args[0]);
            if (!recv.empty())
                invalidate_sweep(facts, recv);
        }
    }

    if (callee && !callee->is_extern && callee->ret &&
        (is_int(callee->ret) || is_float(callee->ret) || callee->ret->kind == Type::Kind::Bool ||
         callee->ret->kind == Type::Kind::Str || callee->ret->kind == Type::Kind::Rune)) {
        ExprPtr constant = eval_constant_expression(program_, e);
        if (constant) {
            if (e.ty)
                constant->ty = e.ty;
            Info folded = eval(*constant, facts);
            if (folded.known())
                return folded;
        }
    }

    if (callee && (!callee->contracts.empty() || !callee->params.empty()))
        check_call_contracts(*callee, e, facts);
    bool may_mutate =
        !callee || callee->is_extern || !(callee->pure || function_is_effect_free(*callee));
    if (may_mutate) {
        for (auto& arg : e.args) {
            if (!arg || !arg->ty)
                continue;
            TypePtr arg_ty = unrefined(arg->ty);
            if (!arg_ty || arg_ty->kind != Type::Kind::Record)
                continue;
            std::string path = path_of(*arg);
            if (!path.empty())
                invalidate_sweep(facts, path);
        }
    }
    if (const Info* atom = find_info(facts, predicate_key(e))) {
        if (atom->kind == Info::K::Bool && atom->truth) {
            Info known = *atom;
            if (e.ty)
                known.ty = e.ty;
            return known;
        }
    }
    if (callee && callee->pure && !callee->body && callee->arrow) {
        Info folded = try_fold_pure(*callee, e, facts);
        if (e_is_constant(folded)) {
            if (e.ty)
                folded.ty = e.ty;
            return folded;
        }
    }
    bool structural_recursion = false;
    if (callee && function_is_recursive(*callee)) {
        for (auto& arg : arg_infos)
            if (arg.has_variant && !arg.variant_partial) {
                structural_recursion = true;
                break;
            }
    }
    bool allow_structural_inline =
        structural_recursion && structural_inline_depth_ < 512;
    if (callee &&
        (callee->pure || function_is_effect_free(*callee) ||
         (callee->ret && callee->ret->kind == Type::Kind::Bool)) &&
        callee->arrow && (!inline_stack_.count(callee) || allow_structural_inline) &&
        inline_stack_.size() < 16) {
        std::unordered_map<std::string, const Expr*> subs;
        for (size_t i = 0; i < callee->params.size() && i < e.args.size(); i++)
            if (e.args[i])
                subs[callee->params[i].name] = e.args[i].get();
        ExprPtr body = substitute_expr(*callee->arrow, subs);
        if (body) {
            bool already = inline_stack_.count(callee) != 0;
            if (!already)
                inline_stack_.insert(callee);
            else
                structural_inline_depth_++;
            Info inlined = eval(*body, facts);
            if (!already)
                inline_stack_.erase(callee);
            else
                structural_inline_depth_--;
            if (inlined.known()) {
                if (e.ty)
                    inlined.ty = e.ty;
                result = inlined;
            }
        }
    }
    if (callee &&
        (callee->pure || function_is_effect_free(*callee) ||
         (probing_predicate_ && callee->ret && callee->ret->kind == Type::Kind::Bool)) &&
        callee->body && !function_is_recursive(*callee) && !inline_stack_.count(callee) &&
        inline_stack_.size() < 16) {
        Info inlined = inline_function_body(*callee, arg_infos);
        if (inlined.known()) {
            if (e.ty)
                inlined.ty = e.ty;
            result = inlined;
        }
    }
    if (callee) {
        apply_result_len_summaries(*callee, e, facts, result);
        apply_result_field_postconditions(*callee, e, facts, result);
        apply_result_guarantees(*callee, e, facts, result);
        if (callee == goal_fn_ && goal_relation_) {
            std::unordered_map<std::string, const Expr*> subs;
            for (size_t i = 0; i < callee->params.size() && i < e.args.size(); i++)
                if (e.args[i])
                    subs[callee->params[i].name] = e.args[i].get();
            ExprPtr inst = substitute_expr(*goal_relation_, subs);
            if (inst)
                result.guarantees.push_back(std::move(inst));
        }
    }

    if (!callee) {
        if (name == "bytes::new" && e.args.size() == 1 && e.args[0]) {
            Info n = eval(*e.args[0], facts);
            result.has_len = true;
            if (n.has_iv && n.has_lower())
                result.len_iv = Interval::at_least(std::max(0LL, n.iv.lo));
            if (n.has_iv && n.has_upper())
                result.len_iv.meet(Interval::at_most(n.iv.hi));
            if (n.has_form) {
                result.has_len_form = true;
                result.len_form = n.form;
            }
        } else if (name == "bytes::append" && e.args.size() == 2 && e.args[0]) {
            Info base = eval(*e.args[0], facts);
            result.has_len = true;
            long long lo = 1;
            long long hi = LLONG_MAX;
            if (base.has_len && base.len_iv.has_lower()) {
                if (__builtin_add_overflow(base.len_iv.lo, 1LL, &lo))
                    lo = LLONG_MAX;
            }
            if (base.has_len && base.len_iv.has_upper()) {
                if (__builtin_add_overflow(base.len_iv.hi, 1LL, &hi))
                    hi = LLONG_MAX;
            }
            if (hi == LLONG_MAX)
                result.len_iv = Interval::at_least(lo);
            else
                result.len_iv = Interval::range(lo, hi);
            if (base.has_len_form) {
                result.has_len_form = true;
                result.len_form = base.len_form;
                result.len_form.add(Form::constant(1));
            }
        } else if (name == "bytes::from_str" && e.args.size() == 1 && e.args[0]) {
            Info s = eval(*e.args[0], facts);
            result.has_len = true;
            if (s.has_len)
                result.len_iv = s.len_iv;
            if (s.has_len_form) {
                result.has_len_form = true;
                result.len_form = s.len_form;
            }
        } else if (name == "bytes::to_str" && e.args.size() == 1 && e.args[0]) {
            Info b = eval(*e.args[0], facts);
            if (b.has_len) {
                result.has_len = true;
                result.len_iv = b.len_iv;
            }
            if (b.has_len_form) {
                result.has_len_form = true;
                result.len_form = b.len_form;
            }
        } else if ((name == "bytes::slice" || name == "str::slice") && e.args.size() == 3 &&
                   e.args[1] && e.args[2]) {
            Info lo = eval(*e.args[1], facts);
            Info hi = eval(*e.args[2], facts);
            result.has_len = true;
            if (lo.has_iv && hi.has_iv && lo.has_lower() && lo.has_upper() && hi.has_lower() &&
                hi.has_upper() && lo.iv.lo == lo.iv.hi && hi.iv.lo == hi.iv.hi)
                result.len_iv = Interval::at_least(std::max(0LL, hi.iv.lo - lo.iv.lo));
        }
    }

    if (is_int_kind(result.kind) && !e_is_constant(result)) {
        Info equal;
        for (size_t i = 0; i < e.args.size(); i++) {
            if (!e.args[i] || !arg_infos[i].known())
                continue;
            if (guarantee_equality_value(e, *e.args[i], arg_infos[i], facts, equal) &&
                is_int_kind(equal.kind)) {
                if (e.ty)
                    equal.ty = e.ty;
                result = combine_equal_info(result, equal);
                break;
            }
        }
    }
    if (callee && result.kind == Info::K::Int) {
        FactsMap call_facts = facts;
        for (size_t i = 0; i < callee->params.size() && i < arg_infos.size(); i++) {
            Info arg = arg_infos[i];
            if (!arg.known())
                arg = unknown_with_type(callee->params[i].type);
            call_facts.insert_or_assign(callee->params[i].name, arg);
        }
        for (auto& clause : callee->contracts) {
            if (clause.runtime || clause.kind != Contract::Kind::Post || !clause.expr ||
                !clause.expr->lhs || !clause.expr->rhs || clause.result_name.empty())
                continue;
            const Expr& cmp = *clause.expr;
            const Expr& subject = *cmp.lhs;
            if (subject.kind != Expr::Kind::Var || subject.text != clause.result_name)
                continue;
            Info other = eval(*cmp.rhs, call_facts);
            if (!is_int_kind(other.kind))
                continue;
            if (cmp.op == "==") {
                if (other.has_form) {
                    result.has_form = true;
                    result.form = other.form;
                    result.id_key = other.id_key;
                }
                if (other.has_iv && other.has_lower() && other.has_upper()) {
                    result.has_iv = true;
                    result.iv.meet(other.iv);
                }
            } else if (other.has_iv) {
                if (cmp.op == ">=" && other.has_lower()) {
                    result.has_iv = true;
                    result.iv.meet(Interval::at_least(other.iv.lo));
                } else if (cmp.op == ">" && other.has_lower()) {
                    result.has_iv = true;
                    result.iv.meet(Interval::at_least(other.iv.lo + 1));
                } else if (cmp.op == "<=" && other.has_upper()) {
                    result.has_iv = true;
                    result.iv.meet(Interval::at_most(other.iv.hi));
                } else if (cmp.op == "<" && other.has_upper()) {
                    result.has_iv = true;
                    result.iv.meet(Interval::at_most(other.iv.hi - 1));
                }
            }
            for (auto& dep : other.deps)
                result.mark_dep(dep);
        }
    }
    if (callee && callee->pure) {
        Info summary = function_summary(*callee);
        apply_summary(result, summary);
        if (result.kind == Info::K::Int && !result.has_form && !e_is_constant(result)) {
            std::string key = "c:" + callee->name;
            for (size_t i = 0; i < e.args.size(); i++) {
                if (!e.args[i])
                    continue;
                std::string arg_key = i < arg_infos.size() ? arg_infos[i].id_key : std::string();
                if (arg_key.empty()) {
                    std::string path = path_of(*e.args[i]);
                    arg_key = path.empty() ? "e:" + expr_to_string(*e.args[i]) : key_of_path(path);
                }
                key += "|" + arg_key;
            }
            std::string call_path = "@call:" + key;
            std::string identity = key_of_path(call_path);
            result.has_form = true;
            result.form = Form::term(identity);
            result.id_key = identity;
            auto prior = facts.find(call_path);
            if (prior != facts.end() && is_int_kind(prior->second.kind) &&
                prior->second.has_iv) {
                result.has_iv = true;
                result.iv.meet(prior->second.iv);
            }
            for (auto& entry : facts) {
                const Info& known = entry.second;
                if (is_int_kind(known.kind) && known.has_iv &&
                    (known.id_key == identity ||
                     (known.has_form && known.form.same(result.form)))) {
                    result.has_iv = true;
                    result.iv.meet(known.iv);
                }
            }
            for (auto& arg : e.args)
                if (arg)
                    for (auto& dep : deps_of(*arg, facts))
                        result.mark_dep(dep);
            facts.insert_or_assign(call_path, result);
        }
    }
    if (callee && !summarizing_) {
        std::unordered_map<std::string, const Expr*> subs;
        for (size_t i = 0; i < callee->params.size() && i < e.args.size(); i++)
            if (e.args[i])
                subs[callee->params[i].name] = e.args[i].get();
        std::vector<ExprPtr> effect_posts;
        for (auto& post : callee->contracts) {
            if (post.runtime || post.kind != Contract::Kind::Post || !post.expr ||
                !post.result_name.empty())
                continue;
            ExprPtr inst = substitute_expr(*post.expr, subs);
            if (inst)
                effect_posts.push_back(std::move(inst));
        }
        if (!effect_posts.empty()) {
            std::unordered_set<std::string> touched;
            for (auto& arg : e.args)
                if (arg)
                    collect_paths(*arg, touched);
            std::vector<std::string> stale;
            for (auto& entry : facts) {
                if (entry.first.rfind("@pred:", 0) != 0)
                    continue;
                for (auto& dep : entry.second.deps)
                    if (touched.count(dep)) {
                        stale.push_back(entry.first);
                        break;
                    }
            }
            for (auto& key : stale)
                facts.erase(key);
            for (auto& inst : effect_posts) {
                if (inst->kind == Expr::Kind::Call && inst->ty &&
                    inst->ty->kind == Type::Kind::Bool)
                    facts.erase(predicate_key(*inst));
                bool dead = false;
                narrow(*inst, facts, true, &dead);
                if (inst->kind != Expr::Kind::Call || inst->args.empty())
                    continue;
                for (size_t ai = 0; ai < inst->args.size(); ai++) {
                    const Expr* arg = inst->args[ai].get();
                    if (!arg || arg->kind != Expr::Kind::Binary || arg->op != "-" || !arg->lhs ||
                        !arg->rhs || arg->rhs->kind != Expr::Kind::Int ||
                        arg->rhs->ival != 1 || !is_len_expr(*arg->lhs))
                        continue;
                    ExprPtr widened = clone_expr(*inst);
                    widened->args[ai] = clone_expr(*arg->lhs);
                    if (widened->ty && widened->ty->kind == Type::Kind::Bool)
                        facts.erase(predicate_key(*widened));
                    bool widened_dead = false;
                    narrow(*widened, facts, true, &widened_dead);
                }
            }
        }
    }
    return result;
}

Info Engine::function_summary(Function& fn) {
    auto cached = summaries_.find(&fn);
    if (cached != summaries_.end())
        return cached->second;
    if (summary_stack_.count(&fn))
        return unknown_with_type(fn.ret);

    summary_stack_.insert(&fn);
    Frame fr;
    for (auto& p : fn.params) {
        Info info = unknown_with_type(p.type);
        if (p.type && is_int(p.type)) {
            info.has_iv = true;
            info.iv = clamp_interval(p.type, Interval::any());
            info.has_form = true;
            info.form = Form::term(key_of_path(p.name));
            info.id_key = key_of_path(p.name);
        }
        if (p.type && is_container_kind(info.kind)) {
            info.has_len_form = true;
            info.len_form = Form::term(key_of_len(p.name));
            info.has_len = true;
            info.len_iv = clamp_interval(nullptr, Interval::at_least(0));
            info.len_is_relation = false;
        }
        fr.facts.insert_or_assign(p.name, info);
    }

    bool saved_summarizing = summarizing_;
    std::vector<Info> saved_returns = std::move(summary_returns_);
    std::unordered_map<std::string, Info> saved_aliases = std::move(summary_aliases_);
    Function* saved_fn = fn_;
    const Function* saved_summarizing_fn = summarizing_fn_;
    summarizing_ = true;
    summarizing_fn_ = &fn;
    summary_returns_.clear();
    summary_aliases_.clear();
    fn_ = nullptr;

    if (fn.arrow) {
        Info result = eval(*fn.arrow, fr.facts);
        auto guarantees = return_guarantees(*fn.arrow, result, fr.facts);
        for (auto& guarantee : guarantees)
            result.guarantees.push_back(std::move(guarantee));
        summary_returns_.push_back(std::move(result));
    } else if (fn.body)
        walk_block(*fn.body, fr);

    Info result;
    for (size_t i = 0; i < summary_returns_.size(); i++) {
        if (i == 0)
            result = summary_returns_[i];
        else
            result = join_infos(result, summary_returns_[i]);
    }
    if (summary_returns_.empty())
        result = unknown_with_type(fn.ret);
    if (fn.ret)
        result.ty = fn.ret;

    summarizing_ = saved_summarizing;
    summarizing_fn_ = saved_summarizing_fn;
    summary_returns_ = std::move(saved_returns);
    summary_aliases_ = std::move(saved_aliases);
    fn_ = saved_fn;
    summary_stack_.erase(&fn);
    summaries_.insert_or_assign(&fn, result);
    return result;
}

Info Engine::inline_function_body(Function& fn, const std::vector<Info>& args) {
    if (inline_stack_.count(&fn) || inline_stack_.size() >= 16)
        return unknown_with_type(fn.ret);

    Frame fr;
    for (size_t i = 0; i < fn.params.size(); i++) {
        Info arg = i < args.size() ? args[i] : unknown_with_type(fn.params[i].type);
        if (!arg.known())
            arg = unknown_with_type(fn.params[i].type);
        fr.facts.insert_or_assign(fn.params[i].name, std::move(arg));
    }

    inline_stack_.insert(&fn);
    bool saved_summarizing = summarizing_;
    std::vector<Info> saved_returns = std::move(summary_returns_);
    std::unordered_map<std::string, Info> saved_aliases = std::move(summary_aliases_);
    Function* saved_fn = fn_;
    const Function* saved_summarizing_fn = summarizing_fn_;
    summarizing_ = true;
    summarizing_fn_ = &fn;
    summary_returns_.clear();
    summary_aliases_.clear();
    fn_ = nullptr;

    if (fn.arrow) {
        Info result = eval(*fn.arrow, fr.facts);
        auto guarantees = return_guarantees(*fn.arrow, result, fr.facts);
        for (auto& guarantee : guarantees)
            result.guarantees.push_back(std::move(guarantee));
        summary_returns_.push_back(std::move(result));
    } else if (fn.body)
        walk_block(*fn.body, fr);

    Info result;
    for (size_t i = 0; i < summary_returns_.size(); i++) {
        if (i == 0)
            result = summary_returns_[i];
        else
            result = join_infos(result, summary_returns_[i]);
    }
    if (summary_returns_.empty())
        result = unknown_with_type(fn.ret);
    if (fn.ret)
        result.ty = fn.ret;

    summarizing_ = saved_summarizing;
    summarizing_fn_ = saved_summarizing_fn;
    summary_returns_ = std::move(saved_returns);
    summary_aliases_ = std::move(saved_aliases);
    fn_ = saved_fn;
    inline_stack_.erase(&fn);
    return result;
}

void Engine::apply_result_len_summaries(const Function& callee, const Expr& call, FactsMap& facts,
                                        Info& result) const {
    if (!call.ty || !is_container_kind(kind_of_type(call.ty)))
        return;
    FactsMap call_facts = facts;
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
        if (!call.args[i])
            continue;
        Info arg = const_cast<Engine*>(this)->eval(*call.args[i], facts);
        if (!arg.known())
            arg = unknown_with_type(callee.params[i].type);
        call_facts.insert_or_assign(callee.params[i].name, std::move(arg));
    }
    long long lo = 0;
    long long hi = LLONG_MAX;
    bool changed = false;
    bool exact = false;
    for (auto& clause : callee.contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Post || !clause.expr ||
            clause.result_name.empty())
            continue;
        const Expr* cmp = clause.expr.get();
        if (!cmp->lhs || !cmp->rhs || !is_len_expr(*cmp->lhs) || !cmp->lhs->lhs)
            continue;
        const Expr* subject = cmp->lhs->lhs.get();
        if (subject->kind != Expr::Kind::Var || subject->text != clause.result_name)
            continue;
        long long other = 0;
        const Expr& rhs = *cmp->rhs;
        if (cmp->op == "==") {
            Info value = const_cast<Engine*>(this)->eval(rhs, call_facts);
            if (value.has_form) {
                result.has_len = true;
                result.has_len_form = true;
                result.len_form = value.form;
                if (value.has_iv)
                    result.len_iv = value.iv;
                changed = true;
                exact = true;
                continue;
            }
            if (is_container_kind(value.kind)) {
                if (value.has_len_form) {
                    result.has_len = true;
                    result.has_len_form = true;
                    result.len_form = value.len_form;
                    changed = true;
                    exact = true;
                } else if (value.has_len) {
                    result.has_len = true;
                    result.len_iv = value.len_iv;
                    changed = true;
                    exact = true;
                }
                continue;
            }
        }
        if (rhs.kind == Expr::Kind::Int) {
            other = rhs.unsigned_literal ? static_cast<long long>(rhs.uval) : rhs.ival;
        } else if (rhs.kind == Expr::Kind::Var || rhs.kind == Expr::Kind::Field ||
                   rhs.kind == Expr::Kind::Binary || rhs.kind == Expr::Kind::Cast) {
            Info v = const_cast<Engine*>(this)->eval(rhs, call_facts);
            if (!v.has_iv || !v.has_lower() || !v.has_upper() || v.iv.lo != v.iv.hi)
                continue;
            other = v.iv.lo;
        } else {
            continue;
        }
        if (cmp->op == ">")
            lo = std::max(lo, other + 1);
        else if (cmp->op == ">=")
            lo = std::max(lo, other);
        else if (cmp->op == "<")
            hi = std::min(hi, other - 1);
        else if (cmp->op == "<=")
            hi = std::min(hi, other);
        else if (cmp->op == "==") {
            lo = std::max(lo, other);
            hi = std::min(hi, other);
        } else {
            continue;
        }
        changed = true;
    }
    if (!changed)
        return;
    result.has_len = true;
    if (exact) {
        if (result.has_len_form && result.len_form.denom == 1 &&
            result.len_form.terms.empty())
            result.len_iv = Interval::point(result.len_form.offset);
        return;
    }
    result.len_iv = Interval::range(lo, hi);
}

void Engine::apply_result_field_postconditions(const Function& callee, const Expr& call,
                                               FactsMap& facts, Info& result) {
    if (!call.ty)
        return;
    TypePtr type = unrefined(call.ty);
    if (!type || type->kind != Type::Kind::Record)
        return;

    FactsMap call_facts = facts;
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
        if (callee.params[i].name.empty())
            continue;
        Info arg = call.args[i] ? eval(*call.args[i], facts)
                                : unknown_with_type(callee.params[i].type);
        if (!arg.known() && call.args[i])
            arg = unknown_with_type(callee.params[i].type);
        call_facts.insert_or_assign(callee.params[i].name, std::move(arg));
    }

    auto field_type_of = [&](const std::string& name) -> TypePtr {
        for (auto& field : type->fields)
            if (field.name == name)
                return field.type;
        return nullptr;
    };
    auto ensure_field = [&](const std::string& name) -> Info& {
        auto& slot = result.fields[name];
        if (!slot.known() && !slot.has_variant) {
            TypePtr field_ty = field_type_of(name);
            if (field_ty) {
                slot = unknown_with_type(field_ty);
            } else {
                slot = Info{};
                slot.set = true;
            }
        }
        return slot;
    };
    auto apply_length = [&](Info& field, const Info& value, const std::string& op) {
        if (!is_container_kind(field.kind))
            field.kind = kind_of_type(field.ty);
        if (!is_container_kind(field.kind))
            return;
        field.has_len = true;
        if (op == "==") {
            if (value.has_form) {
                field.has_len_form = true;
                field.len_form = value.form;
            }
            if (value.has_iv) {
                field.len_iv = value.iv;
                if (!value.has_form && value.iv.points_at(value.iv.lo)) {
                    field.has_len_form = true;
                    field.len_form = Form::constant(value.iv.lo);
                }
            }
            return;
        }
        if (!value.has_iv)
            return;
        if (op == ">=" && value.has_lower())
            field.len_iv.meet(Interval::at_least(value.iv.lo));
        else if (op == ">" && value.has_lower())
            field.len_iv.meet(Interval::at_least(value.iv.lo + 1));
        else if (op == "<=" && value.has_upper())
            field.len_iv.meet(Interval::at_most(value.iv.hi));
        else if (op == "<" && value.has_upper())
            field.len_iv.meet(Interval::at_most(value.iv.hi - 1));
    };
    auto apply_value = [&](Info& field, const Info& value, const std::string& op) {
        if (is_int_kind(field.kind) && is_int_kind(value.kind)) {
            if (op == "==") {
                if (value.has_form) {
                    field.has_form = true;
                    field.form = value.form;
                    field.id_key = value.id_key;
                }
                if (value.has_iv)
                    field.iv = clamp_interval(field.ty, value.iv);
            } else if (value.has_iv) {
                if (op == ">=" && value.has_lower())
                    field.iv.meet(Interval::at_least(value.iv.lo));
                else if (op == ">" && value.has_lower())
                    field.iv.meet(Interval::at_least(value.iv.lo + 1));
                else if (op == "<=" && value.has_upper())
                    field.iv.meet(Interval::at_most(value.iv.hi));
                else if (op == "<" && value.has_upper())
                    field.iv.meet(Interval::at_most(value.iv.hi - 1));
            }
            return;
        }
        if (op != "==")
            return;
        if (field.kind == Info::K::Bool && value.kind == Info::K::Bool && value.truth) {
            field.truth = value.truth;
        } else if (field.kind == Info::K::Float && value.kind == Info::K::Float &&
                   value.has_fiv) {
            field.has_fiv = true;
            field.fiv = value.fiv;
        } else if (is_container_kind(field.kind) && is_container_kind(value.kind)) {
            if (value.has_len) {
                field.has_len = true;
                field.len_iv = value.len_iv;
            }
            if (value.has_len_form) {
                field.has_len_form = true;
                field.len_form = value.len_form;
            }
            if (!value.id_key.empty())
                field.id_key = value.id_key;
        }
    };

    for (auto& clause : callee.contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Post || !clause.expr ||
            clause.result_name.empty())
            continue;
        const Expr& cmp = *clause.expr;
        if (cmp.kind != Expr::Kind::Binary || !cmp.lhs || !cmp.rhs)
            continue;
        std::vector<std::string> chain;
        const Expr* base = cmp.lhs.get();
        while (base->kind == Expr::Kind::Field) {
            chain.push_back(base->text);
            base = base->lhs.get();
        }
        if (!base || base->kind != Expr::Kind::Var || base->text != clause.result_name)
            continue;
        if (chain.empty())
            continue;
        std::reverse(chain.begin(), chain.end());
        Info value = eval(*cmp.rhs, call_facts);
        if (!value.known())
            continue;
        if (chain.size() == 1) {
            apply_value(ensure_field(chain[0]), value, cmp.op);
        } else if (chain.size() == 2 && chain[1] == "len") {
            apply_length(ensure_field(chain[0]), value, cmp.op);
        }
    }
}

void Engine::apply_result_guarantees(const Function& callee, const Expr& call, FactsMap& facts,
                                     Info& result) {
    bool has_result_post = false;
    for (auto& post : callee.contracts)
        if (!post.runtime && post.kind == Contract::Kind::Post && post.expr &&
            !post.result_name.empty()) {
            has_result_post = true;
            break;
        }
    if (!has_result_post)
        return;
    std::unordered_map<std::string, const Expr*> subs;
    std::vector<ExprPtr> keep;
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
        if (!call.args[i])
            continue;
        std::string key = "@sym:" + std::to_string(symbolic_counter_++) + ":" +
                          callee.params[i].name;
        Info arg = eval(*call.args[i], facts);
        bool retag = arg.kind == Info::K::Other;
        std::string old_id = arg.id_key;
        if (retag)
            arg.id_key = key;
        std::string arg_path = path_of(*call.args[i]);
        if (retag && !arg_path.empty())
            facts.insert_or_assign(arg_path, arg);
        if (retag && !old_id.empty()) {
            std::function<void(Info&)> replace_id = [&](Info& info) {
                for (auto& variant_arg : info.variant_args) {
                    if (variant_arg.id_key == old_id)
                        variant_arg = arg;
                    else
                        replace_id(variant_arg);
                }
                for (auto& field : info.fields) {
                    if (field.second.id_key == old_id)
                        field.second = arg;
                    else
                        replace_id(field.second);
                }
            };
            for (auto& entry : facts)
                replace_id(entry.second);
        }
        symbolic_values_.insert_or_assign(key, std::move(arg));
        ExprPtr sym = var_expr(key);
        subs[callee.params[i].name] = sym.get();
        keep.push_back(std::move(sym));
    }
    ExprPtr self = var_expr(kSelfPlaceholder);
    for (auto& post : callee.contracts) {
        if (post.runtime || post.kind != Contract::Kind::Post || !post.expr ||
            post.result_name.empty())
            continue;
        subs[post.result_name] = self.get();
        ExprPtr inst = substitute_expr(*post.expr, subs);
        bool already = false;
        if (inst) {
            std::string text = expr_to_string(*inst);
            for (auto& existing : result.guarantees)
                if (existing && expr_to_string(*existing) == text) {
                    already = true;
                    break;
                }
        }
        if (inst && !already)
            result.guarantees.push_back(std::move(inst));
    }
}

bool Engine::guarantee_equality_value(const Expr& expr, const Expr& owner_expr,
                                      const Info& owner, FactsMap& facts, Info& out) {
    std::string text = expr_to_string(expr);
    for (auto& active : equality_call_stack_)
        if (active == text)
            return false;
    struct Guard {
        std::vector<std::string>& stack;
        explicit Guard(std::vector<std::string>& s) : stack(s) {}
        ~Guard() {
            stack.pop_back();
        }
    };
    equality_call_stack_.push_back(text);
    Guard guard(equality_call_stack_);
    for (auto& relation : owner.guarantees) {
        if (!relation)
            continue;
        ExprPtr inst = instantiate_self(*relation, owner_expr);
        if (!inst || inst->kind != Expr::Kind::Binary || inst->op != "==" || !inst->lhs ||
            !inst->rhs)
            continue;
        const Expr* other = nullptr;
        if (expr_to_string(*inst->lhs) == text)
            other = inst->rhs.get();
        else if (expr_to_string(*inst->rhs) == text)
            other = inst->lhs.get();
        if (!other)
            continue;
        std::string other_text = expr_to_string(*other);
        if (other_text.find(text) != std::string::npos)
            continue;
        Info value = eval(*other, facts);
        if (value.known()) {
            out = value;
            return true;
        }
    }
    return false;
}

bool Engine::guarantee_truth_value(const Expr& expr, const Expr& owner_expr, const Info& owner,
                                   bool& out) {
    std::string text = expr_to_string(expr);
    for (auto& relation : owner.guarantees) {
        if (!relation)
            continue;
        ExprPtr inst = instantiate_self(*relation, owner_expr);
        if (!inst)
            continue;
        if (expr_to_string(*inst) == text) {
            out = true;
            return true;
        }
        if (inst->kind == Expr::Kind::Unary && inst->op == "!" && inst->lhs &&
            expr_to_string(*inst->lhs) == text) {
            out = false;
            return true;
        }
    }
    return false;
}

void Engine::walk_goal_expr(const Expr& e, FactsMap& facts) {
    if (goal_failed_)
        return;
    if (e.kind == Expr::Kind::Match) {
        Info subject;
        if (e.lhs)
            subject = eval(*e.lhs, facts);
        if (e.arms.empty()) {
            goal_failed_ = true;
            return;
        }
        for (auto& arm : e.arms) {
            if (!arm.body) {
                goal_failed_ = true;
                return;
            }
            FactsMap local = facts;
            bool dead = false;
            if (e.lhs)
                assume_pattern(*e.lhs, arm.pat, subject, local, &dead);
            if (dead)
                continue;
            walk_goal_expr(*arm.body, local);
        }
        return;
    }
    if (e.kind == Expr::Kind::If) {
        if (!e.then_e || !e.else_e) {
            goal_failed_ = true;
            return;
        }
        FactsMap left = facts;
        bool dead_left = false;
        if (e.cond)
            narrow(*e.cond, left, true, &dead_left);
        if (!dead_left)
            walk_goal_expr(*e.then_e, left);
        FactsMap right = facts;
        bool dead_right = false;
        if (e.cond)
            narrow(*e.cond, right, false, &dead_right);
        if (!dead_right)
            walk_goal_expr(*e.else_e, right);
        return;
    }
    if (e.kind == Expr::Kind::Block && e.block) {
        walk_goal_block(*e.block, facts);
        return;
    }
    if (!goal_relation_)
        return;
    ExprPtr inst = instantiate_self(*goal_relation_, e);
    if (!inst)
        return;
    Info value = eval(*inst, facts);
    if (!value.truth || !*value.truth)
        goal_failed_ = true;
}

void Engine::walk_goal_block(const Block& b, FactsMap& facts) {
    for (auto& s : b.stmts) {
        if (goal_failed_)
            return;
        if (!s)
            continue;
        if (s->kind == Stmt::Kind::Return) {
            if (s->expr)
                walk_goal_expr(*s->expr, facts);
            continue;
        }
        if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForCond ||
            s->kind == Stmt::Kind::ForIn || s->kind == Stmt::Kind::Block ||
            s->kind == Stmt::Kind::Defer) {
            goal_failed_ = true;
            return;
        }
        if (s->kind == Stmt::Kind::Expr && s->expr &&
            (s->expr->kind == Expr::Kind::If || s->expr->kind == Expr::Kind::Match)) {
            walk_goal_expr(*s->expr, facts);
            continue;
        }
        Frame local;
        local.facts = facts;
        walk_stmt(*s, local);
        facts = std::move(local.facts);
    }
}

bool Engine::prove_function_relation(Function& fn, const Expr& relation) {
    if (goal_fn_ || inline_stack_.count(&fn))
        return false;
    const Function* saved_goal_fn = goal_fn_;
    std::shared_ptr<Expr> saved_goal_relation = goal_relation_;
    bool saved_goal_failed = goal_failed_;
    goal_fn_ = &fn;
    goal_relation_ = std::shared_ptr<Expr>(clone_expr(relation).release());
    goal_failed_ = false;
    inline_stack_.insert(&fn);

    Frame fr;
    for (auto& p : fn.params) {
        Info info = unknown_with_type(p.type);
        if (p.type && is_int(p.type)) {
            info.has_iv = true;
            info.iv = clamp_interval(p.type, Interval::any());
            info.has_form = true;
            info.form = Form::term(key_of_path(p.name));
            info.id_key = key_of_path(p.name);
        }
        if (p.type && is_container_kind(info.kind)) {
            info.has_len = true;
            info.len_iv = Interval::at_least(0);
            info.has_len_form = true;
            info.len_form = Form::term(key_of_len(p.name));
        }
        fr.facts.insert_or_assign(p.name, std::move(info));
    }
    for (auto& clause : fn.contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Pre || !clause.expr)
            continue;
        bool dead = false;
        narrow(*clause.expr, fr.facts, true, &dead);
    }
    if (fn.arrow)
        walk_goal_expr(*fn.arrow, fr.facts);
    else if (fn.body)
        walk_goal_block(*fn.body, fr.facts);

    inline_stack_.erase(&fn);
    bool ok = !goal_failed_;
    goal_fn_ = saved_goal_fn;
    goal_relation_ = std::move(saved_goal_relation);
    goal_failed_ = saved_goal_failed;
    return ok;
}

std::vector<ExprPtr> Engine::return_guarantees(const Expr& value, const Info& info,
                                               const FactsMap& facts) const {
    std::vector<ExprPtr> out;
    std::string path = path_of(value);
    if (path.empty())
        return out;
    std::unordered_set<std::string> allowed;
    allowed.insert(path);
    allowed.insert(kSelfPlaceholder);
    if (summarizing_fn_)
        for (auto& param : summarizing_fn_->params)
            allowed.insert(param.name);
    auto allowed_path = [&](const std::string& p) {
        if (allowed.count(p))
            return true;
        std::string base = p.substr(0, p.find('.'));
        return allowed.count(base) != 0;
    };

    for (auto& entry : facts) {
        const Info& fact = entry.second;
        if (!fact.atom_expr || !fact.truth || !*fact.truth)
            continue;
        std::unordered_set<std::string> mentioned;
        collect_paths(*fact.atom_expr, mentioned);
        if (!mentioned.count(path))
            continue;

        std::unordered_map<std::string, const Expr*> subs;
        ExprPtr self = var_expr(kSelfPlaceholder);
        subs[path] = self.get();
        for (auto& name : mentioned) {
            if (name == path)
                continue;
            auto it = facts.find(name);
            const Info* alias = nullptr;
            if (it != facts.end() && it->second.has_form)
                alias = &it->second;
            else {
                auto saved = summary_aliases_.find(name);
                if (saved != summary_aliases_.end() && saved->second.has_form)
                    alias = &saved->second;
            }
            if (!alias)
                continue;
            const Form& form = alias->form;
            bool identity = form.denom == 1 && form.offset == 0 && form.terms.size() == 1 &&
                            form.terms.begin()->first == key_of_path(name) &&
                            form.terms.begin()->second == 1;
            if (identity)
                continue;
            ExprPtr replacement = expr_for_form(form);
            if (replacement)
                subs[name] = replacement.release();
        }
        ExprPtr normalized = substitute_expr(*fact.atom_expr, subs);
        for (auto& slot : subs)
            if (slot.second != self.get())
                delete slot.second;
        if (!normalized)
            continue;
        std::unordered_set<std::string> remaining;
        collect_paths(*normalized, remaining);
        bool safe = true;
        for (auto& name : remaining) {
            if (!allowed_path(name)) {
                safe = false;
                break;
            }
        }
        if (!safe)
            continue;
        ExprPtr rel = std::move(normalized);
        std::string text = expr_to_string(*rel);
        bool duplicate = false;
        for (auto& existing : out)
            if (expr_to_string(*existing) == text) {
                duplicate = true;
                break;
            }
        if (!duplicate)
            out.push_back(std::move(rel));
    }
    (void)info;
    return out;
}

Info Engine::try_fold_pure(const Function& fn, const Expr& call, FactsMap& facts) {
    FactsMap local = facts;
    for (size_t i = 0; i < fn.params.size() && i < call.args.size(); i++)
        if (call.args[i])
            local.insert_or_assign(fn.params[i].name, eval(*call.args[i], facts));
    for (auto& p : fn.params) {
        auto it = local.find(p.name);
        if (it == local.end())
            return unknown_with_type(call.ty);
        const Info& v = it->second;
        bool const_int =
            is_int_kind(v.kind) && v.has_iv && v.has_lower() && v.has_upper() && v.iv.lo == v.iv.hi;
        double const_float_value = 0.0;
        bool const_float = float_constant_of(v, const_float_value);
        bool const_bool = v.kind == Info::K::Bool && v.truth.has_value();
        if (!const_int && !const_float && !const_bool)
            return unknown_with_type(call.ty);
    }
    if (!fn.arrow)
        return unknown_with_type(call.ty);
    if (fn.arrow->kind == Expr::Kind::Bool) {
        return bool_known(call.ty, fn.arrow->bval);
    }
    Info r = eval(*fn.arrow, local);
    if (e_is_constant(r))
        return r;
    return unknown_with_type(call.ty);
}

Info bool_known(const TypePtr& ty, bool v) {
    Info out;
    out.set = true;
    out.kind = Info::K::Bool;
    out.ty = ty ? ty : t_bool();
    out.truth = v;
    return out;
}

bool e_is_constant(const Info& i) {
    double f = 0.0;
    return (is_int_kind(i.kind) && i.has_iv && i.has_lower() && i.has_upper() &&
            i.iv.lo == i.iv.hi) ||
           (i.kind == Info::K::Float && float_constant_of(i, f)) ||
           (i.kind == Info::K::Bool && i.truth.has_value());
}

void join_guarantees(Info& out, const Info& a, const Info& b) {
    for (auto& relation : a.guarantees) {
        if (!relation)
            continue;
        std::string text = expr_to_string(*relation);
        for (auto& other : b.guarantees)
            if (other && expr_to_string(*other) == text) {
                out.guarantees.push_back(relation);
                break;
            }
    }
}

Info join_infos(const Info& a, const Info& b) {
    if (!a.known() || !b.known())
        return unknown_with_type(a.ty ? a.ty : b.ty);
    TypePtr ty = a.ty ? a.ty : b.ty;
    if (a.kind != b.kind)
        return unknown_with_type(ty);
    Info out;
    out.set = true;
    out.kind = a.kind;
    out.ty = ty;
    join_guarantees(out, a, b);
    if (is_int_kind(a.kind)) {
        out.has_iv = true;
        if (a.has_iv && b.has_iv)
            out.iv = Interval::join(a.iv, b.iv);
        else
            out.iv = Interval::any();
        out.iv = clamp_interval(ty, out.iv);
        return out;
    }
    if (a.kind == Info::K::Bool) {
        if (a.truth && b.truth && *a.truth == *b.truth)
            out.truth = *a.truth;
        return out;
    }
    if (a.kind == Info::K::Float) {
        if (a.has_fiv && b.has_fiv) {
            out.has_fiv = true;
            out.fiv = FloatInterval::join(a.fiv, b.fiv);
        }
        return out;
    }
    if (a.has_variant && b.has_variant && a.variant == b.variant) {
        out.has_variant = true;
        out.variant = a.variant;
        out.variant_partial = a.variant_partial || b.variant_partial;
        if (a.variant_args.size() == b.variant_args.size()) {
            out.variant_args.reserve(a.variant_args.size());
            for (size_t i = 0; i < a.variant_args.size(); i++)
                out.variant_args.push_back(join_infos(a.variant_args[i], b.variant_args[i]));
        }
    }
    if (!is_container_kind(a.kind))
        return out;
    if (a.has_len_form && b.has_len_form && a.len_form.same(b.len_form)) {
        out.has_len_form = true;
        out.len_form = a.len_form;
        out.has_len = a.has_len || b.has_len;
        if (a.has_len && b.has_len)
            out.len_iv = Interval::join(a.len_iv, b.len_iv);
        else
            out.len_iv = a.has_len ? a.len_iv : b.len_iv;
        return out;
    }
    if (a.has_len && b.has_len) {
        out.has_len = true;
        out.len_iv = Interval::join(a.len_iv, b.len_iv);
    }
    return out;
}

void apply_summary(Info& result, const Info& summary) {
    for (auto& relation : summary.guarantees) {
        if (!relation)
            continue;
        std::string text = expr_to_string(*relation);
        bool exists = false;
        for (auto& existing : result.guarantees)
            if (existing && expr_to_string(*existing) == text) {
                exists = true;
                break;
            }
        if (!exists)
            result.guarantees.push_back(relation);
    }
    if (summary.has_variant) {
        if (!result.has_variant) {
            result.has_variant = true;
            result.variant = summary.variant;
            result.variant_args = summary.variant_args;
            result.variant_partial = summary.variant_partial;
        } else if (result.variant != summary.variant) {
            result.has_variant = false;
            result.variant.clear();
            result.variant_args.clear();
            result.variant_partial = false;
        }
    }
    if (is_int_kind(result.kind) && is_int_kind(summary.kind) && summary.has_iv) {
        Interval iv = clamp_interval(result.ty, summary.iv);
        if (!result.has_iv) {
            result.has_iv = true;
            result.iv = iv;
        } else {
            result.iv.meet(iv);
            result.has_iv = true;
        }
    } else if (result.kind == Info::K::Bool && summary.kind == Info::K::Bool && summary.truth) {
        if (!result.truth)
            result.truth = summary.truth;
        else if (*result.truth != *summary.truth)
            result.truth.reset();
    } else if (result.kind == Info::K::Float && summary.kind == Info::K::Float && summary.has_fiv) {
        if (!result.has_fiv) {
            result.has_fiv = true;
            result.fiv = summary.fiv;
        } else {
            result.fiv.meet(summary.fiv);
        }
    }
}

bool smt_int_type(const TypePtr& ty) {
    TypePtr base = unrefined(ty);
    return base && (is_int(base) || is_rune(base));
}

int smt_type_width(const TypePtr& ty) {
    TypePtr base = unrefined(ty);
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

bool smt_identity_form(const Form& form, const std::string& key) {
    return form.denom == 1 && form.offset == 0 && form.terms.size() == 1 &&
           form.terms.begin()->first == key && form.terms.begin()->second == 1;
}

SmtAffine smt_affine_of(const Form& form) {
    SmtAffine out;
    out.offset = form.offset;
    out.denom = form.denom;
    out.terms.reserve(form.terms.size());
    for (auto& term : form.terms)
        out.terms.emplace_back(term.first, term.second);
    return out;
}

void assume_smt_facts(SmtProver& solver, const FactsMap& facts) {
    for (auto& entry : facts) {
        if (entry.first.empty())
            continue;
        const Info& info = entry.second;
        if (!info.known())
            continue;
        if (is_int_kind(info.kind)) {
            TypePtr ty = smt_int_type(info.ty) ? unrefined(info.ty) : t_i64();
            solver.declare_int("v:" + entry.first, smt_type_width(ty), is_signed_int(ty));
        } else if (info.kind == Info::K::Bool) {
            solver.declare_bool("v:" + entry.first);
        } else if (is_container_kind(info.kind)) {
            solver.declare_int("l:" + entry.first, 64, false);
        }
    }

    for (auto& entry : facts) {
        if (entry.first.empty())
            continue;
        const Info& info = entry.second;
        if (!info.known())
            continue;
        if (is_int_kind(info.kind)) {
            std::string key = "v:" + entry.first;
            if (info.has_iv && !info.iv.full) {
                solver.assume_bounds(key, info.iv.lo, info.has_lower(), info.iv.hi,
                                     info.has_upper());
            }
            if (info.has_form && info.form.denom == 1 && !smt_identity_form(info.form, key))
                solver.assume_affine(key, smt_affine_of(info.form));
            for (auto& ub : info.ubs)
                solver.assume_le(key, ub.key, ub.off);
            continue;
        }
        if (info.kind == Info::K::Bool) {
            if (info.truth)
                solver.assume_bool("v:" + entry.first, *info.truth);
            continue;
        }
        if (!is_container_kind(info.kind))
            continue;
        std::string key = "l:" + entry.first;
        if (info.has_len && !info.len_iv.full) {
            solver.assume_bounds(key, info.len_iv.lo, info.len_iv.has_lower(), info.len_iv.hi,
                                 info.len_iv.has_upper());
        }
        if (info.has_len_form && info.len_form.denom == 1 && !smt_identity_form(info.len_form, key))
            solver.assume_affine(key, smt_affine_of(info.len_form));
        for (auto& ub : info.ubs)
            solver.assume_le(key, ub.key, ub.off);
    }
}

Info Engine::eval_slice(const Expr& e, FactsMap& facts) {
    Info src;
    if (!e.args.empty())
        src = eval(*e.args[0], facts);
    Info start, end;
    if (e.args.size() >= 3) {
        start = eval(*e.args[1], facts);
        end = eval(*e.args[2], facts);
    }
    Info out;
    out.set = true;
    out.kind = e.lhs->text.rfind("str:", 0) == 0 ? Info::K::Str : Info::K::Bytes;
    out.ty = e.ty;
    bool computed = false;
    if (e.args.size() >= 3 && start.has_iv && end.has_iv && start.iv.points_at(start.iv.lo) &&
        end.iv.points_at(end.iv.lo)) {
        long long s = start.iv.lo;
        long long t = end.iv.lo;
        if (t >= s && t - s >= 0) {
            out.has_len = true;
            out.len_iv = Interval::point(t - s);
            computed = true;
        }
    } else if (e.args.size() >= 3 && start.has_len_form && end.has_len_form) {
        Form diff = end.len_form;
        Form neg = start.len_form;
        neg.negate();
        diff.add(neg);
        out.has_len_form = true;
        out.len_form = diff;
        computed = true;
    }
    (void)computed;
    for (auto& d : src.deps)
        out.mark_dep(d);
    for (auto& d : start.deps)
        out.mark_dep(d);
    for (auto& d : end.deps)
        out.mark_dep(d);
    return out;
}

void Engine::check_static_if(const Expr& e, Tri t) {
    if (!e.static_if || summarizing_ || analyzing_requirements_ || !inline_stack_.empty() ||
        !fn_)
        return;
    auto report = [&](Error err) {
        if (!reported_static_ifs_.insert(&e).second)
            return;
        report_error(std::move(err));
    };
    Pos p = e.cond ? e.cond->pos : e.pos;
    Pos end = e.cond ? e.cond->end : e.end;
    if (e.cond && e.cond->kind == Expr::Kind::Is) {
        Error err("static if does not support pattern bindings", p);
        err.at(end);
        err.label(p, end, "use a regular `if` for pattern tests");
        err.hint("pattern bindings need the runtime branch setup of a regular `if`");
        report(std::move(err));
        return;
    }
    if (loop_depth_ > 0 && (!e.cond || e.cond->kind != Expr::Kind::Bool)) {
        Error err("static if inside a loop needs a compile-time constant condition", p);
        err.at(end);
        err.label(p, end, "this static if");
        err.hint("loop-carried values are not stable across iterations");
        report(std::move(err));
        return;
    }
    if (t == Tri::Unknown) {
        Error err("static if condition could not be verified at compile time", p);
        err.at(end);
        err.label(p, end, "this static if");
        err.hint("the condition must be a compile-time constant or follow from the "
                 "contracts and control flow at this point");
        report(std::move(err));
        return;
    }
    const_cast<Expr&>(e).verified_branch = t == Tri::True ? 1 : 0;
}

Info Engine::eval_if(const Expr& e, FactsMap& facts) {
    Tri t = Tri::Unknown;
    if (e.cond) {
        Info c = eval(*e.cond, facts);
        if (c.truth)
            t = *c.truth ? Tri::True : Tri::False;
    }
    check_static_if(e, t);
    if (t == Tri::True) {
        bool dead = false;
        narrow(*e.cond, facts, true, &dead);
        size_t saved = path_assumptions_.size();
        path_assumptions_.emplace_back(e.cond.get(), true);
        Info out = e.then_e ? eval(*e.then_e, facts) : unknown_with_type(e.ty);
        path_assumptions_.resize(saved);
        return out;
    }
    if (t == Tri::False) {
        bool dead = false;
        if (e.cond)
            narrow(*e.cond, facts, false, &dead);
        size_t saved = path_assumptions_.size();
        if (e.cond)
            path_assumptions_.emplace_back(e.cond.get(), false);
        Info out = e.else_e ? eval(*e.else_e, facts) : unknown_with_type(e.ty);
        path_assumptions_.resize(saved);
        return out;
    }
    FactsMap left = facts;
    bool dead_left = false;
    if (e.cond)
        narrow(*e.cond, left, true, &dead_left);
    size_t saved_left = path_assumptions_.size();
    if (e.cond)
        path_assumptions_.emplace_back(e.cond.get(), true);
    Info a = (e.then_e && !dead_left) ? eval(*e.then_e, left) : unknown_with_type(e.ty);
    path_assumptions_.resize(saved_left);
    FactsMap right = facts;
    bool dead_right = false;
    if (e.cond)
        narrow(*e.cond, right, false, &dead_right);
    size_t saved_right = path_assumptions_.size();
    if (e.cond)
        path_assumptions_.emplace_back(e.cond.get(), false);
    Info b = (e.else_e && !dead_right) ? eval(*e.else_e, right) : unknown_with_type(e.ty);
    path_assumptions_.resize(saved_right);
    Info out;
    if (dead_left && !dead_right)
        out = b;
    else if (dead_right && !dead_left)
        out = a;
    else
        out = join_infos(a, b);
    if (e.ty)
        out.ty = e.ty;
    if (dead_left)
        facts = right;
    else if (dead_right)
        facts = left;
    return out;
}

Info Engine::eval_match(const Expr& e, FactsMap& facts) {
    if (!e.lhs)
        return unknown_with_type(e.ty);
    Info subject = eval(*e.lhs, facts);
    Info out;
    bool have = false;
    for (auto& arm : e.arms) {
        if (!arm.body)
            continue;
        Pattern pat = arm.pat;
        std::unordered_map<std::string, std::string> renaming;
        for (auto& binder : pat.binders) {
            if (binder.empty() || binder == "_" || !facts.count(binder))
                continue;
            std::string fresh = "@b:" + std::to_string(binder_counter_++) + ":" + binder;
            renaming[binder] = fresh;
            binder = fresh;
        }
        ExprPtr renamed_body;
        const Expr* body = arm.body.get();
        if (!renaming.empty()) {
            renamed_body = clone_expr(*arm.body);
            rename_expr_vars(*renamed_body, renaming);
            body = renamed_body.get();
        }
        FactsMap copy = facts;
        bool dead = false;
        assume_pattern(*e.lhs, pat, subject, copy, &dead);
        if (dead)
            continue;
        Info value = eval(*body, copy);
        if (!have) {
            out = value;
            have = true;
        } else {
            out = join_infos(out, value);
        }
    }
    if (!have)
        out = unknown_with_type(e.ty);
    if (e.ty)
        out.ty = e.ty;
    return out;
}

Info Engine::eval_block_expr(const Expr& e, FactsMap& facts) {
    if (!e.block)
        return unknown_with_type(e.ty);
    Frame inner;
    inner.facts = facts;
    Info out = unknown_with_type(e.ty);
    auto& stmts = e.block->stmts;
    for (size_t i = 0; i < stmts.size(); i++) {
        Stmt& stmt = *stmts[i];
        bool last = i + 1 == stmts.size();
        if (last && stmt.kind == Stmt::Kind::Expr) {
            if (stmt.expr)
                out = eval(*stmt.expr, inner.facts);
            break;
        }
        if (last && stmt.kind == Stmt::Kind::Return) {
            if (stmt.expr)
                out = eval(*stmt.expr, inner.facts);
            break;
        }
        walk_stmt(stmt, inner);
        if (inner.flow.returned || inner.flow.broke || inner.flow.continued)
            break;
    }
    if (e.ty)
        out.ty = e.ty;
    return out;
}

Info Engine::eval_try(const Expr& e, FactsMap& facts) {
    if (!e.lhs)
        return unknown_with_type(e.ty);
    eval(*e.lhs, facts);
    return unknown_with_type(e.ty);
}

Info Engine::eval_is(const Expr& e, FactsMap& facts) {
    Info subject;
    if (e.lhs)
        subject = eval(*e.lhs, facts);
    Info out;
    out.set = true;
    out.kind = Info::K::Bool;
    out.ty = t_bool();

    std::string target = pattern_variant_name(e.pattern);
    if (target.empty() || !subject.has_variant)
        return out;
    if (subject.variant != target) {
        out.truth = false;
        return out;
    }
    Tri literals = pattern_matches_values(e.pattern, subject.variant_args);
    if (literals == Tri::False) {
        out.truth = false;
        return out;
    }
    if (literals == Tri::True) {
        bool dead = false;
        assume_pattern(*e.lhs, e.pattern, subject, facts, &dead);
        if (!dead)
            out.truth = true;
    }
    return out;
}

bool is_int_compare_op(const std::string& op) {
    return op == "<" || op == "<=" || op == ">" || op == ">=" || op == "==" || op == "!=";
}

std::string mirror_cmp(const std::string& op) {
    if (op == "<")
        return ">";
    if (op == ">")
        return "<";
    if (op == "<=")
        return ">=";
    if (op == ">=")
        return "<=";
    return op;
}

void Engine::narrow_int_literal(FactsMap& facts, const Expr& path_expr, const std::string& op,
                                long long literal, bool* dead) {
    std::string path = path_of(path_expr);
    Info* info = nullptr;
    if (!path.empty()) {
        auto it = facts.find(path);
        if (it != facts.end() && is_int_kind(it->second.kind))
            info = &it->second;
    } else {
        Info subject = eval(path_expr, facts);
        if (!subject.id_key.empty()) {
            for (auto& entry : facts) {
                if (entry.second.id_key == subject.id_key && is_int_kind(entry.second.kind)) {
                    info = &entry.second;
                    break;
                }
            }
        }
    }
    if (!info)
        return;
    Interval& iv = info->iv;
    if (op == "<") {
        if (iv.has_lower() && iv.lo >= literal) {
            *dead = true;
        }
        iv.meet(Interval::at_most(literal - 1));
    } else if (op == "<=") {
        iv.meet(Interval::at_most(literal));
    } else if (op == ">") {
        if (iv.has_upper() && iv.hi <= literal)
            *dead = true;
        iv.meet(Interval::at_least(literal + 1));
    } else if (op == ">=") {
        iv.meet(Interval::at_least(literal));
    } else if (op == "==") {
        iv.meet(Interval::point(literal));
    } else if (op == "!=") {
        if (iv.points_at(literal))
            *dead = true;
    }
    info->has_iv = true;
    if (info->has_form) {
        for (auto& entry : facts) {
            if (&entry.second == info || !is_int_kind(entry.second.kind) ||
                !entry.second.has_form || !entry.second.form.same(info->form))
                continue;
            entry.second.has_iv = true;
            entry.second.iv.meet(info->iv);
        }
    }
}

void Engine::narrow_float_literal(FactsMap& facts, const Expr& path_expr, const std::string& op,
                                  double literal, bool* dead) {
    std::string path = path_of(path_expr);
    Info* info = nullptr;
    if (!path.empty()) {
        auto it = facts.find(path);
        if (it != facts.end() && it->second.kind == Info::K::Float)
            info = &it->second;
    } else {
        Info subject = eval(path_expr, facts);
        if (!subject.id_key.empty()) {
            for (auto& entry : facts) {
                if (entry.second.id_key == subject.id_key &&
                    entry.second.kind == Info::K::Float) {
                    info = &entry.second;
                    break;
                }
            }
        }
    }
    if (!info)
        return;
    if (!info->has_fiv)
        info->fiv = FloatInterval::any();
    FloatInterval& iv = info->fiv;
    const double inf = std::numeric_limits<double>::infinity();
    if (op == "<") {
        double bound = std::nextafter(literal, -inf);
        if (iv.has_lower() && iv.lo > bound)
            *dead = true;
        iv.meet(FloatInterval::at_most(bound));
    } else if (op == "<=") {
        if (iv.has_lower() && iv.lo > literal)
            *dead = true;
        iv.meet(FloatInterval::at_most(literal));
    } else if (op == ">") {
        double bound = std::nextafter(literal, inf);
        if (iv.has_upper() && iv.hi < bound)
            *dead = true;
        iv.meet(FloatInterval::at_least(bound));
    } else if (op == ">=") {
        if (iv.has_upper() && iv.hi < literal)
            *dead = true;
        iv.meet(FloatInterval::at_least(literal));
    } else if (op == "==") {
        if (iv.has_lower() && literal < iv.lo)
            *dead = true;
        if (iv.has_upper() && literal > iv.hi)
            *dead = true;
        iv.meet(FloatInterval::point(literal));
    } else if (op == "!=") {
        if (iv.points_at(literal))
            *dead = true;
    }
    info->has_fiv = true;
}

void Engine::narrow_len_literal(FactsMap& facts, const Expr& len_expr, const std::string& op,
                                long long literal, bool* dead) {
    if (!len_expr.lhs)
        return;
    std::string base = path_of(*len_expr.lhs);
    if (base.empty())
        return;
    auto it = facts.find(base);
    if (it == facts.end() || !is_container_kind(it->second.kind))
        return;
    Info& info = it->second;
    if (literal < 0)
        return;
    Interval& iv = info.len_iv;
    bool point = iv.has_lower() && iv.has_upper() && iv.lo == iv.hi;
    if (op == "<") {
        if ((point && iv.lo >= literal) || (iv.has_lower() && literal <= 0))
            *dead = true;
        iv.meet(Interval::at_most(literal - 1));
        info.has_len = true;
    } else if (op == "<=") {
        if (point && iv.lo > literal)
            *dead = true;
        iv.meet(Interval::at_most(literal));
        info.has_len = true;
    } else if (op == ">=") {
        if (point && iv.lo < literal)
            *dead = true;
        iv.meet(Interval::at_least(literal));
        info.has_len = true;
    } else if (op == ">") {
        if (point && iv.lo <= literal)
            *dead = true;
        iv.meet(Interval::at_least(literal + 1));
        info.has_len = true;
    } else if (op == "==") {
        if (point && iv.lo != literal)
            *dead = true;
        iv.meet(Interval::point(literal));
        info.has_len = true;
        info.has_len_form = true;
        info.len_form = Form::constant(literal);
    } else if (op == "!=") {
        if (point && iv.lo == literal)
            *dead = true;
        bool lo_point = iv.has_lower() && iv.has_upper() && iv.lo == iv.hi;
        if (literal == 0 || (lo_point && iv.lo == literal))
            iv.meet(Interval::at_least(literal + 1));
        info.has_len = true;
    }
}

void Engine::assume_pattern(const Expr& subject_expr, const Pattern& pat, const Info& subject,
                            FactsMap& facts, bool* dead) {
    std::string target = pattern_variant_name(pat);
    if (target.empty())
        return;
    if (subject.has_variant && subject.variant != target) {
        *dead = true;
        return;
    }
    Tri literals = pattern_matches_values(pat, subject.variant_args);
    if (literals == Tri::False) {
        *dead = true;
        return;
    }

    Info next = subject;
    next.set = true;
    next.has_variant = true;
    next.variant = target;
    bool have_args = subject.has_variant && subject.variant == target;
    std::vector<Info> binder_infos;
    binder_infos.reserve(pat.binders.size());
    bool named_binder = false;
    for (size_t i = 0; i < pat.binders.size(); i++) {
        Info payload;
        if (have_args && i < next.variant_args.size())
            payload = next.variant_args[i];
        else if (i < pat.binder_types.size())
            payload = unknown_with_type(pat.binder_types[i]);
        if (!pat.binders[i].empty() && pat.binders[i] != "_") {
            named_binder = true;
            auto existing = facts.find(pat.binders[i]);
            if (existing != facts.end() && existing->second.known() &&
                existing->second.id_key.rfind("@sym:", 0) == 0)
                payload = existing->second;
            else if (payload.id_key.empty() && payload.kind == Info::K::Other)
                payload.id_key = key_of_path(pat.binders[i]);
        }
        binder_infos.push_back(payload);
    }
    if (!subject.has_variant)
        next.variant_partial = !named_binder && !pat.binders.empty();
    if (!binder_infos.empty() && (have_args || named_binder))
        next.variant_args = binder_infos;
    else if (!have_args)
        next.variant_args.clear();
    if (!next.ty)
        next.ty = subject_expr.ty;

    std::string path = path_of(subject_expr);
    if (!path.empty())
        facts.insert_or_assign(path, next);

    for (size_t i = 0; i < pat.binders.size(); i++) {
        if (pat.binders[i].empty() || pat.binders[i] == "_")
            continue;
        facts.insert_or_assign(pat.binders[i], std::move(binder_infos[i]));
    }
}

void Engine::narrow_is(const Expr& cond, FactsMap& facts, bool wanted, bool* dead) {
    if (!cond.lhs)
        return;
    const std::string& target = pattern_variant_name(cond.pattern);
    if (target.empty())
        return;

    std::string path = path_of(*cond.lhs);
    Info subject;
    if (!path.empty()) {
        auto it = facts.find(path);
        if (it != facts.end())
            subject = it->second;
    }
    if (!subject.known() && !subject.has_variant)
        subject = eval(*cond.lhs, facts);

    if (wanted) {
        assume_pattern(*cond.lhs, cond.pattern, subject, facts, dead);
        return;
    }

    if (subject.has_variant) {
        if (subject.variant == target) {
            Tri literals = pattern_matches_values(cond.pattern, subject.variant_args);
            if (literals == Tri::True)
                *dead = true;
        }
        return;
    }

    if (!cond.pattern.literals.empty())
        return;
    if (path.empty())
        return;
    std::vector<std::string> names = variant_names_of(subject.ty);
    if (names.size() != 2)
        return;
    bool found = false;
    std::string other;
    for (auto& name : names) {
        if (name == target)
            found = true;
        else
            other = name;
    }
    if (!found || other.empty())
        return;
    subject.set = true;
    subject.has_variant = true;
    subject.variant = other;
    subject.variant_args.clear();
    subject.variant_partial = true;
    facts.insert_or_assign(path, std::move(subject));
}

void Engine::narrow_atom(const Expr& cond, FactsMap& facts, bool wanted, bool* dead) {
    if (cond.kind != Expr::Kind::Binary || !cond.lhs || !cond.rhs)
        return;
    const std::string& op = cond.op;
    if (!is_int_compare_op(op))
        return;

    if (wanted && cond.op == "==" && cond.lhs->kind == Expr::Kind::Binary && cond.lhs->op == "%" &&
        cond.lhs->rhs && cond.rhs->kind == Expr::Kind::Int) {
        std::string base = path_of(*cond.lhs->lhs);
        long long k = cond.lhs->rhs->kind == Expr::Kind::Int ? cond.lhs->rhs->ival : 0;
        long long rem = cond.rhs->ival;
        if (!base.empty() && k > 1) {
            auto it = facts.find(base);
            if (it != facts.end() && is_int_kind(it->second.kind)) {
                it->second.mod = k;
                it->second.mod_rem = ((rem % k) + k) % k;
            }
        }
        return;
    }

    auto literal_of = [](const Expr& e, long long& out) -> bool {
        if (e.kind != Expr::Kind::Int)
            return false;
        out = e.unsigned_literal ? static_cast<long long>(e.uval) : e.ival;
        return true;
    };

    long long literal = 0;
    std::string eop = op;
    if (!wanted) {
        if (op == "<")
            eop = ">=";
        else if (op == "<=")
            eop = ">";
        else if (op == ">")
            eop = "<=";
        else if (op == ">=")
            eop = "<";
        else if (op == "==") {
            eop = "!=";
        } else if (op == "!=")
            eop = "==";
    }

    auto float_literal_of = [](const Expr& e, double& out) -> bool {
        if (e.kind != Expr::Kind::Float)
            return false;
        out = e.fval;
        return true;
    };
    double float_literal = 0.0;
    if (float_literal_of(*cond.rhs, float_literal)) {
        narrow_float_literal(facts, *cond.lhs, eop, float_literal, dead);
        return;
    }
    if (float_literal_of(*cond.lhs, float_literal)) {
        narrow_float_literal(facts, *cond.rhs, mirror_cmp(eop), float_literal, dead);
        return;
    }

    if (literal_of(*cond.rhs, literal)) {
        const Expr& subject = *cond.lhs;
        if (is_len_expr(subject))
            narrow_len_literal(facts, subject, eop, literal, dead);
        else
            narrow_int_literal(facts, subject, eop, literal, dead);
        return;
    }
    if (literal_of(*cond.lhs, literal)) {
        const Expr& subject = *cond.rhs;
        std::string flipped = mirror_cmp(eop);
        if (is_len_expr(subject))
            narrow_len_literal(facts, subject, flipped, literal, dead);
        else
            narrow_int_literal(facts, subject, flipped, literal, dead);
        return;
    }

    if (wanted && op == "==") {
        std::string lpath = path_of(*cond.lhs);
        std::string rpath = path_of(*cond.rhs);
        if (!lpath.empty() && !rpath.empty() && lpath != rpath) {
            auto lit = facts.find(lpath);
            auto rit = facts.find(rpath);
            if (lit != facts.end() && rit != facts.end() && is_int_kind(lit->second.kind) &&
                is_int_kind(rit->second.kind)) {
                auto self_form = [](const Info& info, const std::string& path) {
                    return info.has_form && info.form.denom == 1 && info.form.offset == 0 &&
                           info.form.terms.size() == 1 &&
                           info.form.terms.begin()->first == key_of_path(path) &&
                           info.form.terms.begin()->second == 1;
                };
                bool prefer_rhs = self_form(rit->second, rpath) && !self_form(lit->second, lpath);
                const std::string& rep_path = prefer_rhs ? rpath : lpath;
                const std::string& other_path = prefer_rhs ? lpath : rpath;
                Info rep = prefer_rhs ? rit->second : lit->second;
                invalidate_sweep(facts, other_path);
                rep.mark_dep(rep_path);
                facts.insert_or_assign(other_path, std::move(rep));
                return;
            }
        }
    }

    if (is_len_expr(*cond.lhs) || is_len_expr(*cond.rhs)) {
        const Expr& len_side = is_len_expr(*cond.lhs) ? *cond.lhs : *cond.rhs;
        const Expr& other_side = is_len_expr(*cond.lhs) ? *cond.rhs : *cond.lhs;
        if (!len_side.lhs)
            return;
        std::string base = path_of(*len_side.lhs);
        if (base.empty())
            return;
        auto it = facts.find(base);
        if (it == facts.end() || !is_container_kind(it->second.kind))
            return;
        std::string lop = wanted ? op : mirror_cmp(op);
        if (is_len_expr(*cond.rhs))
            lop = mirror_cmp(lop);
        Info other = eval(other_side, facts);
        Info& info = it->second;
        if (other.has_iv) {
            if (lop == "<=" && other.has_upper())
                info.len_iv.meet(Interval::at_most(other.iv.hi));
            else if (lop == "<" && other.has_upper())
                info.len_iv.meet(Interval::at_most(other.iv.hi - 1));
            else if (lop == ">=" && other.has_lower())
                info.len_iv.meet(Interval::at_least(other.iv.lo));
            else if (lop == ">" && other.has_lower())
                info.len_iv.meet(Interval::at_least(other.iv.lo + 1));
            else if (lop == "==" && other.has_lower() && other.has_upper())
                info.len_iv.meet(Interval::range(other.iv.lo, other.iv.hi));
        }
        if (lop == "<=" || lop == "<") {
            std::string key = other.id_key;
            if (key.empty() && other.has_form && other.form.denom == 1 &&
                other.form.offset == 0 && other.form.terms.size() == 1 &&
                other.form.terms.begin()->second == 1)
                key = other.form.terms.begin()->first;
            if (!key.empty()) {
                bool strict = lop == "<";
                long long off = strict ? -1 : 0;
                bool exists = false;
                for (auto& ub : info.ubs)
                    if (ub.key == key && ub.off == off && ub.strict == strict)
                        exists = true;
                if (!exists)
                    info.ubs.push_back(Info::UB{key, off, strict});
            }
        }
        info.has_len = true;
        if (lop == "==" && other.has_form) {
            info.has_len_form = true;
            info.len_form = other.form;
        }
        info.len_iv.meet(Interval::at_least(0));
    }

    std::string lpath = path_of(*cond.lhs);
    std::string rpath = path_of(*cond.rhs);
    if ((op == "<=" || op == "<" || op == ">=" || op == ">")) {
        bool wanted_le =
            (wanted && (op == "<" || op == "<=")) || (!wanted && (op == ">" || op == ">="));
        bool strict = wanted ? (op == "<" || op == ">") : (op == "<=" || op == ">=");
        const Expr& lower_expr = wanted_le ? *cond.lhs : *cond.rhs;
        const Expr& upper_expr = wanted_le ? *cond.rhs : *cond.lhs;
        std::string lower = path_of(lower_expr);
        std::string upper_key;
        if (is_len_expr(upper_expr) && upper_expr.lhs) {
            std::string b = path_of(*upper_expr.lhs);
            if (!b.empty())
                upper_key = key_of_len(b);
        } else {
            std::string up = path_of(upper_expr);
            if (!up.empty())
                upper_key = key_of_path(up);
        }
        std::string lower_key;
        long long lower_offset = 0;
        Info* lower_info = nullptr;
        Info* upper_info = nullptr;
        std::string upper_path = path_of(upper_expr);
        if (!upper_path.empty()) {
            auto uit = facts.find(upper_path);
            if (uit != facts.end() && is_int_kind(uit->second.kind))
                upper_info = &uit->second;
        }
        if (!lower.empty()) {
            lower_key = key_of_path(lower);
            auto lit = facts.find(lower);
            if (lit != facts.end() && is_int_kind(lit->second.kind))
                lower_info = &lit->second;
        } else {
            Info lhs_info = eval(lower_expr, facts);
            if (lhs_info.has_form && lhs_info.form.denom == 1 &&
                lhs_info.form.terms.size() == 1 &&
                lhs_info.form.terms.begin()->second == 1) {
                lower_key = lhs_info.form.terms.begin()->first;
                lower_offset = lhs_info.form.offset;
                for (auto& entry : facts) {
                    if (is_int_kind(entry.second.kind) &&
                        (entry.second.id_key == lower_key ||
                         key_of_path(entry.first) == lower_key)) {
                        lower_info = &entry.second;
                        break;
                    }
                }
            }
        }
        if (lower_info && !upper_key.empty()) {
            long long off = 0;
            bool valid_off = !__builtin_sub_overflow(-lower_offset, strict ? 1 : 0, &off);
            if (valid_off) {
                bool exists = false;
                for (auto& ub : lower_info->ubs)
                    if (ub.key == upper_key && ub.off == off && ub.strict == strict)
                        exists = true;
                if (!exists)
                    lower_info->ubs.push_back(Info::UB{upper_key, off, strict});
                Info upper_value = eval(upper_expr, facts);
                if (upper_value.has_iv && upper_value.has_upper()) {
                    long long cap = 0;
                    if (!__builtin_add_overflow(upper_value.iv.hi, off, &cap)) {
                        lower_info->iv.meet(Interval::at_most(cap));
                        lower_info->has_iv = true;
                        if (lower_info->iv.has_lower() && lower_info->iv.lo > cap)
                            *dead = true;
                    }
                }
                if (upper_info && lower_info->has_iv && lower_info->iv.has_lower()) {
                    upper_info->iv.meet(Interval::at_least(lower_info->iv.lo));
                    upper_info->has_iv = true;
                }
            }
        }
    }

    if (cond.lhs->kind == Expr::Kind::Var && cond.rhs->kind == Expr::Kind::Bool) {
        std::string path = path_of(*cond.lhs);
        if (path.empty())
            return;
        auto it = facts.find(path);
        if (it == facts.end() || it->second.kind != Info::K::Bool)
            return;
        bool value = cond.rhs->bval;
        std::optional<bool> expected = wanted ? value : !value;
        if (op == "!=")
            expected = !*expected;
        if (it->second.truth) {
            if (*it->second.truth != expected) {
                *dead = true;
            }
        } else {
            it->second.truth = expected;
        }
    }
}

void Engine::narrow(const Expr& cond, FactsMap& facts, bool wanted, bool* dead) {
    *dead = false;
    switch (cond.kind) {
    case Expr::Kind::Bool:
        if (cond.bval != wanted)
            *dead = true;
        return;
    case Expr::Kind::Var: {
        std::string path = path_of(cond);
        if (path.empty())
            return;
        auto it = facts.find(path);
        if (it == facts.end() || it->second.kind != Info::K::Bool)
            return;
        if (it->second.truth) {
            if (*it->second.truth != wanted)
                *dead = true;
        } else {
            it->second.truth = wanted;
        }
        return;
    }
    case Expr::Kind::Unary:
        if (cond.op == "!" && cond.lhs) {
            narrow(*cond.lhs, facts, !wanted, dead);
            return;
        }
        return;
    case Expr::Kind::Is:
        narrow_is(cond, facts, wanted, dead);
        return;
    case Expr::Kind::Binary: {
        if (cond.op == "&&") {
            if (!wanted)
                return;
            if (!cond.lhs || !cond.rhs)
                return;
            narrow(*cond.lhs, facts, true, dead);
            if (!*dead)
                narrow(*cond.rhs, facts, true, dead);
            return;
        }
        if (cond.op == "||") {
            if (wanted)
                return;
            if (!cond.lhs || !cond.rhs)
                return;
            narrow(*cond.lhs, facts, false, dead);
            if (!*dead)
                narrow(*cond.rhs, facts, false, dead);
            return;
        }
        if (is_int_compare_op(cond.op)) {
            std::string key = predicate_key(cond);
            auto it = facts.find(key);
            if (it != facts.end() && it->second.truth) {
                if (*it->second.truth != wanted)
                    *dead = true;
            } else {
                Info atom;
                atom.set = true;
                atom.kind = Info::K::Bool;
                atom.ty = t_bool();
                atom.truth = wanted;
                atom.atom_expr = std::shared_ptr<Expr>(clone_expr(cond).release());
                std::unordered_set<std::string> paths;
                collect_paths(cond, paths);
                for (auto& path : paths)
                    atom.mark_dep(path);
                facts.insert_or_assign(std::move(key), std::move(atom));
            }
            if (!wanted) {
                ExprPtr mirrored = clone_expr(cond);
                mirrored->op = mirror_cmp(cond.op);
                std::string mirror_key = predicate_key(*mirrored);
                auto existing = facts.find(mirror_key);
                if (existing == facts.end() || !existing->second.truth) {
                    Info atom;
                    atom.set = true;
                    atom.kind = Info::K::Bool;
                    atom.ty = t_bool();
                    atom.truth = true;
                    atom.atom_expr = std::shared_ptr<Expr>(std::move(mirrored));
                    std::unordered_set<std::string> paths;
                    collect_paths(*atom.atom_expr, paths);
                    for (auto& path : paths)
                        atom.mark_dep(path);
                    facts.insert_or_assign(std::move(mirror_key), std::move(atom));
                }
            }
            narrow_atom(cond, facts, wanted, dead);
            return;
        }
        return;
    }
    case Expr::Kind::Call: {
        if (!cond.ty || cond.ty->kind != Type::Kind::Bool)
            return;
        std::string key = predicate_key(cond);
        auto it = facts.find(key);
        if (it != facts.end()) {
            if (it->second.truth) {
                if (*it->second.truth != wanted)
                    *dead = true;
                return;
            }
            it->second.truth = wanted;
            if (!it->second.atom_expr)
                it->second.atom_expr = std::shared_ptr<Expr>(clone_expr(cond).release());
            return;
        }
        Info atom;
        atom.set = true;
        atom.kind = Info::K::Bool;
        atom.ty = t_bool();
        atom.truth = wanted;
        atom.atom_expr = std::shared_ptr<Expr>(clone_expr(cond).release());
        std::unordered_set<std::string> paths;
        collect_paths(cond, paths);
        for (auto& path : paths)
            atom.mark_dep(path);
        facts.insert_or_assign(std::move(key), std::move(atom));
        return;
    }
    default:
        return;
    }
}

void Engine::report_error(Error err) {
    if (suppress_reports_)
        return;
    if (program_.roots && fn_ && fn_->module == program_.module) {
        for (auto& existing : program_.errors)
            if (existing.pos.line == err.pos.line && existing.pos.col == err.pos.col &&
                existing.what() == err.what())
                return;
        program_.errors.push_back(std::move(err));
        return;
    }
    warn(err.pos, err.what());
}

void Engine::report_unproven(Error err) {
    if (suppress_reports_)
        return;
    report_error(std::move(err));
}

std::string Engine::state_hint(const FactsMap& facts, const Expr& clause) const {
    std::unordered_set<std::string> mentioned;
    collect_paths(clause, mentioned);
    std::vector<std::string> notes;
    for (auto& path : mentioned) {
        auto it = facts.find(path);
        if (it == facts.end() || !it->second.known())
            continue;
        const Info& info = it->second;
        std::string text;
        if (is_container_kind(info.kind)) {
            if (info.has_len_form)
                text = "len " + info.len_form.text();
            else if (info.has_len)
                text = "len " + info.iv_text_of(info.len_iv);
            else
                continue;
        } else if (is_int_kind(info.kind)) {
            if (!info.has_iv)
                continue;
            text = info.iv.text();
        } else if (info.kind == Info::K::Float) {
            if (!info.has_fiv)
                continue;
            text = info.fiv.text();
        } else if (info.kind == Info::K::Bool && info.truth) {
            text = *info.truth ? "true" : "false";
        } else {
            continue;
        }
        notes.push_back("`" + path + "` is " + text);
    }
    if (notes.empty())
        return "";
    std::string out = "known here: ";
    for (size_t i = 0; i < notes.size(); i++)
        out += (i ? ", " : "") + notes[i];
    return out;
}

Error Engine::cannot_prove(Pos p, const Expr& clause, const std::string& kind,
                           const FactsMap& facts, const std::string& detail) {
    Error err(kind + " could not be verified at compile time", p);
    err.at(clause.end);
    err.label(clause.pos, clause.end, "required by this contract");
    std::string hint = state_hint(facts, clause);
    if (!detail.empty())
        err.note(detail);
    if (!hint.empty())
        err.note(hint);
    err.hint("narrow the input with an `if`, refine the type, or return `Result`/`Option` "
             "so the condition is checked once at construction");
    return err;
}

Tri Engine::judge(const Expr& clause, FactsMap& facts, const std::optional<Info>& result,
                  std::vector<std::pair<std::string, Info>>& result_names, bool* refuted,
                  const Expr* result_expr,
                  const std::vector<std::pair<std::string, const Expr*>>* bindings) {
    if (refuted)
        *refuted = false;
    (void)result;
    Info value = eval(clause, facts);
    if (value.kind != Info::K::Bool)
        return Tri::Unknown;
    if (value.truth)
        return *value.truth ? Tri::True : Tri::False;

    std::string result_name;
    if (!result_names.empty())
        result_name = result_names.front().first;
    auto lookup = [this](const std::string& name) { return function_named(name); };
    auto solve = [&](SmtProver::Mode mode) {
        SmtProver solver(mode);
        assume_smt_facts(solver, facts);
        return solver.prove(clause, lookup, result_name, result_expr, bindings, &path_assumptions_);
    };
    SmtProver::Result smt_result = solve(SmtProver::Mode::Integer);
    if (smt_result == SmtProver::Result::Unknown)
        smt_result = solve(SmtProver::Mode::Bitvector);
    if (smt_result == SmtProver::Result::Unsat)
        return Tri::True;
    if (smt_result == SmtProver::Result::Refuted) {
        if (refuted)
            *refuted = true;
        return Tri::False;
    }
    return Tri::Unknown;
}

void Engine::check_clause(const Function& callee, const Contract& clause, const Expr& call,
                          FactsMap& facts, bool definition) {
    if (!clause.expr)
        return;
    FactsMap local = facts;
    for (auto& pre_clause : callee.contracts) {
        if (pre_clause.runtime || pre_clause.kind != Contract::Kind::Pre || !pre_clause.expr)
            continue;
        if (&pre_clause == &clause)
            break;
        FactsMap args;
        for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
            Info arg;
            if (call.args[i])
                arg = eval(*call.args[i], local);
            if (!arg.known() && call.args[i])
                arg = unknown_with_type(callee.params[i].type);
            args.insert_or_assign(callee.params[i].name, arg);
        }
        bool dead = false;
        narrow(*pre_clause.expr, args, true, &dead);
        for (auto& entry : args) {
            if (entry.first.empty())
                continue;
            local.insert_or_assign(entry.first, entry.second);
        }
    }
    std::vector<std::pair<std::string, Info>> result_names;
    std::vector<std::pair<std::string, const Expr*>> bindings;
    std::vector<Info> arg_infos(callee.params.size());
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
        if (call.args[i])
            arg_infos[i] = eval(*call.args[i], local);
        if (!arg_infos[i].known() && call.args[i])
            arg_infos[i] = unknown_with_type(callee.params[i].type);
    }
    std::unordered_set<std::string> param_names;
    for (auto& param : callee.params)
        param_names.insert(param.name);
    auto mentions_param = [&](const Expr& e) {
        std::unordered_set<std::string> paths;
        collect_paths(e, paths);
        for (auto& path : paths) {
            std::string base = path.substr(0, path.find('.'));
            if (param_names.count(base))
                return true;
        }
        return false;
    };
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++) {
        if (call.args[i]) {
            std::string actual = path_of(*call.args[i]);
            if (!actual.empty())
                arg_infos[i].id_key = key_of_path(actual);
            else
                arg_infos[i].id_key = "e:" + expr_to_string(*call.args[i]);
        }
        local.insert_or_assign(callee.params[i].name, arg_infos[i]);
        if (call.args[i] && !mentions_param(*call.args[i]))
            bindings.emplace_back(callee.params[i].name, call.args[i].get());
    }
    if (definition && clause.kind == Contract::Kind::Post && clause.result_name.empty()) {
        return;
    }
    std::unordered_map<std::string, const Expr*> param_subs;
    for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++)
        if (call.args[i])
            param_subs[callee.params[i].name] = call.args[i].get();
    ExprPtr substituted = substitute_expr(*clause.expr, param_subs);
    bool substituted_ok = substituted != nullptr;
    const Expr& judged_clause = substituted ? *substituted : *clause.expr;

    std::vector<std::pair<const Expr*, bool>> saved_assumptions = path_assumptions_;
    std::vector<std::pair<const Expr*, bool>> scoped_assumptions;
    for (auto& assumption : path_assumptions_) {
        if (!assumption.first)
            continue;
        std::unordered_set<std::string> paths;
        collect_paths(*assumption.first, paths);
        bool safe = true;
        for (auto& path : paths) {
            std::string base = path.substr(0, path.find('.'));
            if (!param_names.count(base))
                continue;
            const Expr* arg = nullptr;
            for (size_t i = 0; i < callee.params.size() && i < call.args.size(); i++)
                if (callee.params[i].name == base) {
                    arg = call.args[i].get();
                    break;
                }
            if (!arg || arg->kind != Expr::Kind::Var || arg->text != base) {
                safe = false;
                break;
            }
        }
        if (safe)
            scoped_assumptions.push_back(assumption);
    }
    path_assumptions_ = std::move(scoped_assumptions);
    bool refuted = false;
    Tri t = judge(judged_clause, local, std::nullopt, result_names, &refuted, nullptr,
                  substituted_ok ? nullptr : &bindings);
    path_assumptions_ = std::move(saved_assumptions);
    if (t == Tri::True)
        return;
    // Self-recursive call preconditions are induction hypotheses alongside the
    // recursive effect postconditions.
    if (t == Tri::Unknown && fn_ == &callee)
        return;
    // A precondition that only constrains this function's own parameters is not
    // a failure at the call site: it is an obligation on callers. Record it on
    // the enclosing function and let its call sites discharge or reject it.
    if (t == Tri::Unknown && substituted_ok && clause.kind == Contract::Kind::Pre && fn_ &&
        !summarizing_ && can_infer_precondition(*fn_, judged_clause)) {
        remember_inferred_pre(*fn_, judged_clause);
        return;
    }
    Pos site = call.pos;
    std::string kind = clause.kind == Contract::Kind::Pre ? "precondition" : "postcondition";
    if (t == Tri::False) {
        Error err(kind + " cannot hold here", site);
        err.at(call.end);
        err.label(clause.expr->pos, clause.expr->end, "contract requires");
        err.note("the arguments make this contract false");
        report_error(std::move(err));
        return;
    }
    Error err = cannot_prove(site, *clause.expr, kind, local, "");
    err.label(call.pos, call.end, "at this call");
    report_unproven(std::move(err));
}

void Engine::check_call_contracts(Function& callee, const Expr& call, FactsMap& facts) {
    if (summarizing_)
        return;
    ensure_requirements(callee);
    for (auto& clause : callee.contracts) {
        if (clause.runtime || clause.kind == Contract::Kind::Post)
            continue;
        check_clause(callee, clause, call, facts, false);
    }
    auto inferred = inferred_pres_.find(&callee);
    if (inferred != inferred_pres_.end())
        for (auto& clause : inferred->second)
            check_clause(callee, clause, call, facts, false);
}

void Engine::check_construction(const Expr& e, const TypePtr& type, FactsMap& facts) {
    if (summarizing_ || !type || (!type->refinement && !type->has_invariants()) || e.const_verified)
        return;
    bool checked = e.checked_construction || e.kind == Expr::Kind::Try;
    bool runtime_check = checked && e.needs_runtime_check;

    auto check_invariant = [&](const Expr& inv, FactsMap& scope, const std::string& what) {
        FactsMap local = scope;
        std::vector<std::pair<std::string, Info>> names;
        bool refuted = false;
        Tri t = judge(inv, local, std::nullopt, names, &refuted);
        if (t == Tri::True)
            return;
        if (t == Tri::False) {
            Error err("invariant cannot hold for " + what, inv.pos);
            err.at(inv.end);
            err.label(inv.pos, inv.end, "required by this invariant");
            std::string hint = state_hint(scope, inv);
            if (!hint.empty())
                err.note(hint);
            err.hint("the value must satisfy the invariant where it is constructed");
            report_error(std::move(err));
            return;
        }
        if (runtime_check)
            return;
        Error err = cannot_prove(inv.pos, inv, "invariant", scope, what);
        err.label(inv.pos, inv.end, "required by this invariant");
        report_error(std::move(err));
    };

    if (type->refinement) {
        if (e.args.size() == 1 && e.args[0]) {
            FactsMap local = facts;
            local.insert_or_assign("self", eval(*e.args[0], facts));
            for (auto& inv : type->invariants)
                check_invariant(*inv, local, "this construction");
        }
        return;
    }

    if (type->kind != Type::Kind::Record)
        return;

    FactsMap local = facts;
    for (size_t i = 0; i < e.args.size() && i < e.names.size(); i++) {
        if (!e.args[i])
            continue;
        const Field* field = nullptr;
        for (auto& f : type->fields)
            if (f.name == e.names[i])
                field = &f;
        if (!field)
            continue;
        Info value = eval(*e.args[i], facts);
        local.insert_or_assign(field->name, value);
    }

    for (size_t i = 0; i < e.args.size() && i < e.names.size(); i++) {
        const Field* field = nullptr;
        for (auto& f : type->fields)
            if (f.name == e.names[i])
                field = &f;
        if (!field || !field->type || (!field->type->refinement && !field->type->has_invariants()))
            continue;
        auto it = local.find(field->name);
        if (it == local.end() || (it->second.ty && same_type(field->type, it->second.ty)))
            continue;
        FactsMap scope = facts;
        scope.insert_or_assign("self", it->second);
        for (auto& inv : field->type->invariants)
            check_invariant(*inv, scope, "field '" + field->name + "'");
    }

    for (auto& inv : type->invariants)
        check_invariant(*inv, local, "this construction");
}

void Engine::check_decl_invariant(const TypePtr& type, const Info& value, Pos pos,
                                  FactsMap& facts) {
    (void)type;
    (void)value;
    (void)pos;
    (void)facts;
}

void Engine::check_bounds(const Expr& index_expr, const Expr& base_expr, FactsMap& facts) {
    if (summarizing_)
        return;
    TypePtr base_ty = base_expr.ty;
    if (!base_ty || base_ty->kind != Type::Kind::List)
        return;
    std::string base_path = path_of(base_expr);
    if (base_path.empty())
        return;
    const Info* container = find_info(facts, base_path);
    bool len_known = false;
    long long upper_bound = 0;
    if (container) {
        if (container->has_len && container->len_iv.has_upper()) {
            len_known = true;
            upper_bound = container->len_iv.hi;
        } else if (container->has_len_form) {
            Form form = container->len_form;
            bool resolved = true;
            long long offset = form.offset;
            for (auto& term : form.terms) {
                if (term.first.rfind("v:", 0) == 0) {
                    std::string p = term.first.substr(2);
                    if (p == base_path) {
                        resolved = false;
                        break;
                    }
                    const Info* t = find_info(facts, p);
                    if (!t || !t->has_iv || !t->iv.has_upper() || !t->iv.has_lower() ||
                        t->iv.lo != t->iv.hi) {
                        resolved = false;
                        break;
                    }
                    offset += term.second * t->iv.lo;
                } else if (term.first.rfind("i:", 0) == 0) {
                    offset += term.second * std::stoll(term.first.substr(2));
                } else {
                    resolved = false;
                    break;
                }
            }
            if (resolved) {
                len_known = true;
                upper_bound = offset;
            }
        }
    }
    Info index = eval(index_expr, facts);
    bool lower_ok = index.has_iv && index.has_lower() && index.iv.lo >= 0;
    Info len_info;
    bool have_len = false;
    if (container) {
        if (container->has_len_form) {
            len_info.set = true;
            len_info.kind = Info::K::Int;
            len_info.has_form = true;
            len_info.form = container->len_form;
            len_info.id_key = key_of_len(base_path);
            have_len = true;
        }
        if (container->has_len && container->len_iv.has_lower()) {
            len_info.set = true;
            len_info.kind = Info::K::Int;
            len_info.has_iv = true;
            len_info.iv = container->len_iv;
            have_len = true;
            if (len_info.id_key.empty())
                len_info.id_key = key_of_len(base_path);
        }
    }
    bool upper_ok = false;
    if (have_len) {
        for (auto& ub : index.ubs)
            if (ub.key == len_info.id_key && ub.off <= -1)
                upper_ok = true;
        if (!upper_ok && index.has_form && len_info.has_form) {
            Form diff = len_info.form;
            Form neg = index.form;
            neg.negate();
            diff.add(neg);
            if (diff.terms.size() == 1) {
                auto it = diff.terms.begin();
                if (it->second > 0 && diff.offset > 0)
                    upper_ok = true;
            }
        }
        if (!upper_ok && len_info.has_iv && len_info.iv.has_upper() && index.has_iv &&
            index.has_upper())
            upper_ok = index.iv.hi < len_info.iv.hi;
    }
    if (lower_ok && upper_ok)
        return;
    check_bounds_detail(index_expr, base_path, facts, len_known, upper_bound, index);
    bool negative = index.has_iv && index.has_upper() && index.iv.hi < 0;
    bool past_end = len_known && index.has_iv && index.has_lower() && index.iv.lo >= upper_bound;
    if (negative || past_end)
        return;
    std::string index_path = path_of(index_expr);
    if (index_path.empty())
        return;
    bool dead = false;
    narrow_int_literal(facts, index_expr, ">=", 0, &dead);
    if (dead)
        return;
    auto index_it = facts.find(index_path);
    if (index_it == facts.end() || !is_int_kind(index_it->second.kind))
        return;
    if (!len_info.id_key.empty()) {
        bool exists = false;
        for (auto& ub : index_it->second.ubs)
            if (ub.key == len_info.id_key && ub.off <= -1)
                exists = true;
        if (!exists)
            index_it->second.ubs.push_back(Info::UB{len_info.id_key, -1, true});
    }
}

void Engine::check_bounds_detail(const Expr& index_expr, const std::string& base_path,
                                 FactsMap& facts, bool len_known, long long upper_bound,
                                 const Info& index) {
    bool unsigned_index = index.ty && is_unsigned_int(unrefined(index.ty));
    bool negative = !unsigned_index && index.has_iv && index.has_upper() && index.iv.hi < 0;
    bool past_end = len_known && index.has_iv && index.has_lower() && index.iv.lo >= upper_bound;
    if (!negative && !past_end)
        return;
    Error err("index may be out of bounds", index_expr.pos);
    err.at(index_expr.end);
    std::string hint = state_hint(facts, index_expr);
    if (!hint.empty())
        err.note(hint);
    err.hint("guard the index with `if` and `continue`/`return`, or use the "
             "`Option`-returning accessor");
    report_error(std::move(err));
}

void Engine::walk_block(const Block& b, Frame& fr) {
    size_t assumption_base = path_assumptions_.size();
    std::vector<std::pair<std::string, Info>> saved;
    for (auto& s : b.stmts) {
        if (s->kind != Stmt::Kind::Let && s->kind != Stmt::Kind::Var)
            continue;
        auto it = fr.facts.find(s->name);
        saved.emplace_back(s->name, it == fr.facts.end() ? Info{} : it->second);
    }
    for (auto& s : b.stmts) {
        walk_stmt(*s, fr);
        if (fr.flow.returned || fr.flow.broke || fr.flow.continued)
            break;
    }
    for (auto it = saved.rbegin(); it != saved.rend(); ++it) {
        if (it->second.known())
            fr.facts.insert_or_assign(it->first, it->second);
        else
            fr.facts.erase(it->first);
    }
    path_assumptions_.resize(assumption_base);
}

void Engine::walk_stmt(const Stmt& s, Frame& fr) {
    switch (s.kind) {
    case Stmt::Kind::Let:
    case Stmt::Kind::Var: {
        if (!s.expr) {
            Info unknown = unknown_with_type(s.decl_type);
            if (s.decl_type && is_int(s.decl_type)) {
                unknown.has_iv = true;
                unknown.iv = clamp_interval(s.decl_type, Interval::any());
            }
            fr.facts.insert_or_assign(s.name, unknown);
            return;
        }
        Info value = eval(*s.expr, fr.facts);
        if (!value.known())
            value = unknown_with_type(s.decl_type ? s.decl_type : s.expr->ty);
        value.ty = s.decl_type ? s.decl_type : s.expr->ty;
        if (is_int_kind(value.kind))
            value.id_key = key_of_path(s.name);
        bool scalar_snapshot = s.kind == Stmt::Kind::Let && is_int_kind(value.kind);
        if (scalar_snapshot && !value.has_form) {
            value.has_form = true;
            value.form = Form::term(key_of_path(s.name));
        }
        invalidate_sweep(fr.facts, s.name);
        if (!scalar_snapshot)
            for (auto& d : deps_of(*s.expr, fr.facts))
                value.mark_dep(d);
        fr.facts.insert_or_assign(s.name, value);
        if (s.decl_type && s.decl_type->refinement)
            check_decl_invariant(s.decl_type, value, s.pos, fr.facts);
        return;
    }
    case Stmt::Kind::Assign:
        walk_assign(s, fr);
        return;
    case Stmt::Kind::Return: {
        if (s.expr) {
            Info result = eval(*s.expr, fr.facts);
            if (summarizing_) {
                auto guarantees = return_guarantees(*s.expr, result, fr.facts);
                for (auto& guarantee : guarantees)
                    result.guarantees.push_back(std::move(guarantee));
                summary_returns_.push_back(std::move(result));
            } else if (!analyzing_requirements_)
                check_postconditions(fr, s.expr.get(), result);
        } else if (!summarizing_ && !analyzing_requirements_) {
            check_postconditions(fr, nullptr, Info{});
        }
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }
    case Stmt::Kind::Assert:
        if (s.expr) {
            bool assume = true;
            if (s.compile_time && !summarizing_ && !analyzing_requirements_) {
                FactsMap local = fr.facts;
                std::vector<std::pair<std::string, Info>> names;
                bool refuted = false;
                Tri t = judge(*s.expr, local, std::nullopt, names, &refuted);
                if (t != Tri::True) {
                    assume = false;
                    Error err(t == Tri::False
                                  ? "static assertion can never hold"
                                  : "static assertion could not be verified at compile time",
                              s.expr->pos);
                    err.at(s.expr->end);
                    err.label(s.expr->pos, s.expr->end, "this static assertion");
                    std::string hint = state_hint(fr.facts, *s.expr);
                    if (!hint.empty())
                        err.note(hint);
                    err.hint("static assertions are compile-time only; use a runtime "
                             "`assert` for conditions that need execution-time checks");
                    report_error(std::move(err));
                }
            }
            if (assume) {
                eval(*s.expr, fr.facts);
                bool dead = false;
                narrow(*s.expr, fr.facts, true, &dead);
            }
        }
        return;
    case Stmt::Kind::Expr:
        if (s.expr && s.expr->kind == Expr::Kind::If) {
            walk_if(*s.expr, fr);
            return;
        }
        if (s.expr && s.expr->kind == Expr::Kind::Match) {
            walk_match_stmt(*s.expr, fr);
            return;
        }
        if (s.expr)
            eval(*s.expr, fr.facts);
        return;
    case Stmt::Kind::Block:
        if (s.block) {
            Frame inner;
            inner.facts = fr.facts;
            walk_block(*s.block, inner);
            if (inner.flow.returned) {
                fr.flow.returned = true;
                fr.dead = true;
            }
        }
        return;
    case Stmt::Kind::ForRange:
        walk_for_range(s, fr);
        return;
    case Stmt::Kind::ForCond:
        walk_for_cond(s, fr);
        return;
    case Stmt::Kind::ForIn:
        walk_for_in(s, fr);
        return;
    case Stmt::Kind::Break:
        fr.flow.broke = true;
        fr.dead = true;
        return;
    case Stmt::Kind::Continue:
        fr.flow.continued = true;
        fr.dead = true;
        return;
    case Stmt::Kind::Defer:
        if (s.expr)
            eval(*s.expr, fr.facts);
        return;
    }
}

void Engine::walk_assign(const Stmt& s, Frame& fr) {
    if (!s.expr || !s.rhs)
        return;
    Info rhs = eval(*s.rhs, fr.facts);
    if (s.expr->kind != Expr::Kind::Var && s.expr->kind != Expr::Kind::Field) {
        std::unordered_set<std::string> touched;
        bool index_write = s.expr->kind == Expr::Kind::Index;
        if (index_write) {
            check_bounds(s.expr->rhs ? *s.expr->rhs : *s.expr, s.expr->lhs ? *s.expr->lhs : *s.expr,
                         fr.facts);
            if (s.expr->lhs)
                collect_paths(*s.expr->lhs, touched);
        } else {
            collect_paths(*s.expr, touched);
        }
        for (auto& p : touched) {
            if (index_write)
                invalidate_contents(fr.facts, p);
            else
                invalidate_sweep(fr.facts, p);
        }
        return;
    }
    std::string path = path_of(*s.expr);
    if (path.empty())
        return;
    if (s.op == "+=" && s.expr->ty && s.expr->ty->kind == Type::Kind::List) {
        Info existing = eval(*s.expr, fr.facts);
        if (existing.known() && is_container_kind(existing.kind) &&
            (existing.has_len || existing.has_len_form)) {
            Info combined = eval_concat(*s.rhs, existing, rhs);
            combined.ty = s.expr->ty;
            combined.mark_dep(path);
            invalidate_sweep(fr.facts, path);
            fr.facts.insert_or_assign(path, combined);
            return;
        }
        Info grown = unknown_with_type(s.expr->ty);
        grown.kind = Info::K::List;
        grown.has_len = true;
        grown.len_iv = Interval::at_least(1);
        if (rhs.known() && rhs.has_len && rhs.len_iv.has_lower())
            grown.len_iv = Interval::at_least(std::max(1LL, rhs.len_iv.lo));
        grown.mark_dep(path);
        invalidate_sweep(fr.facts, path);
        fr.facts.insert_or_assign(path, grown);
        return;
    }
    Info value = rhs;
    bool compound = s.op == "+=" || s.op == "-=" || s.op == "*=" || s.op == "/=" || s.op == "%=";
    if (compound) {
        Info existing = eval(*s.expr, fr.facts);
        std::string op = s.op.substr(0, s.op.size() - 1);
        if (is_int_kind(existing.kind) && is_int_kind(rhs.kind)) {
            value = eval_arith(*s.expr, existing, rhs, op);
        } else {
            value = unknown_with_type(s.expr->ty);
        }
    }
    if (!value.known())
        value = unknown_with_type(s.expr->ty);
    value.ty = s.expr->ty ? s.expr->ty : value.ty;
    if (is_int_kind(value.kind))
        value.id_key = key_of_path(path);
    invalidate_sweep(fr.facts, path);
    if (compound)
        for (auto& d : deps_of(*s.expr, fr.facts))
            value.mark_dep(d);
    for (auto& d : deps_of(*s.rhs, fr.facts))
        value.mark_dep(d);
    fr.facts.insert_or_assign(path, value);
}

void Engine::walk_if(const Expr& e, Frame& fr) {
    if (!e.cond)
        return;
    Tri t = Tri::Unknown;
    Info cond = eval(*e.cond, fr.facts);
    if (cond.truth)
        t = *cond.truth ? Tri::True : Tri::False;
    check_static_if(e, t);

    const Block* then_block =
        e.then_e && e.then_e->kind == Expr::Kind::Block ? e.then_e->block.get() : nullptr;
    const Block* else_block =
        e.else_e && e.else_e->kind == Expr::Kind::Block ? e.else_e->block.get() : nullptr;

    if (t == Tri::True) {
        bool dead = false;
        narrow(*e.cond, fr.facts, true, &dead);
        if (then_block) {
            size_t saved = path_assumptions_.size();
            path_assumptions_.emplace_back(e.cond.get(), true);
            walk_block(*then_block, fr);
            path_assumptions_.resize(saved);
        }
        return;
    }
    if (t == Tri::False) {
        bool dead = false;
        narrow(*e.cond, fr.facts, false, &dead);
        if (else_block) {
            size_t saved = path_assumptions_.size();
            path_assumptions_.emplace_back(e.cond.get(), false);
            walk_block(*else_block, fr);
            path_assumptions_.resize(saved);
        }
        return;
    }

    Frame left;
    left.facts = fr.facts;
    bool dead_left = false;
    narrow(*e.cond, left.facts, true, &dead_left);
    if (!dead_left && then_block) {
        size_t saved = path_assumptions_.size();
        path_assumptions_.emplace_back(e.cond.get(), true);
        walk_block(*then_block, left);
        path_assumptions_.resize(saved);
    }

    Frame right;
    right.facts = fr.facts;
    bool dead_right = false;
    narrow(*e.cond, right.facts, false, &dead_right);
    if (!dead_right && else_block) {
        size_t saved = path_assumptions_.size();
        path_assumptions_.emplace_back(e.cond.get(), false);
        walk_block(*else_block, right);
        path_assumptions_.resize(saved);
    }

    if (dead_left && dead_right) {
        fr.dead = true;
        fr.flow.returned = true;
        return;
    }
    if (dead_left) {
        path_assumptions_.emplace_back(e.cond.get(), false);
        fr.facts = right.facts;
        fr.flow = right.flow;
        return;
    }
    if (dead_right) {
        path_assumptions_.emplace_back(e.cond.get(), true);
        fr.facts = left.facts;
        fr.flow = left.flow;
        return;
    }
    if (left.flow.returned && !right.flow.returned) {
        path_assumptions_.emplace_back(e.cond.get(), false);
        fr.facts = right.facts;
        fr.flow = right.flow;
        return;
    }
    if (right.flow.returned && !left.flow.returned) {
        path_assumptions_.emplace_back(e.cond.get(), true);
        fr.facts = left.facts;
        fr.flow = left.flow;
        return;
    }
    if (left.flow.returned && right.flow.returned) {
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }
    auto atom_holds_in = [&](const FactsMap& base, const Info& atom) {
        if (!atom.atom_expr || atom.kind != Info::K::Bool || !atom.truth)
            return false;
        FactsMap probe = base;
        bool saved = summarizing_;
        bool saved_probe = probing_predicate_;
        summarizing_ = true;
        probing_predicate_ = true;
        Info value = eval(*atom.atom_expr, probe);
        probing_predicate_ = saved_probe;
        summarizing_ = saved;
        return value.kind == Info::K::Bool && value.truth && *value.truth == *atom.truth;
    };
    FactsMap merged;
    for (auto& entry : left.facts) {
        auto it = right.facts.find(entry.first);
        if (it == right.facts.end()) {
            if (entry.first.rfind("@pred:", 0) == 0 &&
                atom_holds_in(right.facts, entry.second))
                merged.insert_or_assign(entry.first, entry.second);
            continue;
        }
        Info joined = join_infos(entry.second, it->second);
        if (!joined.known())
            continue;
        joined.ty = entry.second.ty ? entry.second.ty : it->second.ty;
        for (auto& dep : entry.second.deps)
            joined.mark_dep(dep);
        for (auto& dep : it->second.deps)
            joined.mark_dep(dep);
        merged.insert_or_assign(entry.first, joined);
    }
    for (auto& entry : right.facts) {
        if (left.facts.count(entry.first))
            continue;
        if (entry.first.rfind("@pred:", 0) == 0 && atom_holds_in(left.facts, entry.second))
            merged.insert_or_assign(entry.first, entry.second);
    }
    fr.facts = merged;
    fr.flow = Flow{};
}

void Engine::walk_match_stmt(const Expr& e, Frame& fr) {
    Info subject;
    if (e.lhs)
        subject = eval(*e.lhs, fr.facts);
    FactsMap merged;
    bool any_continue = false;
    for (auto& arm : e.arms) {
        Frame arm_frame;
        arm_frame.facts = fr.facts;
        bool dead = false;
        if (e.lhs)
            assume_pattern(*e.lhs, arm.pat, subject, arm_frame.facts, &dead);
        if (dead)
            continue;
        for (auto& b : arm.pat.binders)
            if (!b.empty() && b != "_" && !arm_frame.facts.count(b))
                arm_frame.facts.insert_or_assign(b, unknown_with_type(nullptr));
        const Block* body =
            arm.body && arm.body->kind == Expr::Kind::Block ? arm.body->block.get() : nullptr;
        if (body)
            walk_block(*body, arm_frame);
        if (arm_frame.flow.returned)
            continue;
        any_continue = true;
        if (merged.empty()) {
            merged = arm_frame.facts;
        } else {
            for (auto it = merged.begin(); it != merged.end();) {
                if (!arm_frame.facts.count(it->first))
                    it = merged.erase(it);
                else
                    ++it;
            }
        }
    }
    if (!any_continue) {
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }
    fr.facts = merged;
}

void Engine::check_loop_invariants(const Stmt& s, const FactsMap& facts) {
    if (summarizing_)
        return;
    for (size_t i = 0; i < s.invariants.size(); i++) {
        auto& inv = s.invariants[i];
        if (!inv)
            continue;
        if (i < s.invariants_runtime.size() && s.invariants_runtime[i])
            continue;
        FactsMap local = facts;
        std::vector<std::pair<std::string, Info>> result_names;
        bool refuted = false;
        Tri t = judge(*inv, local, std::nullopt, result_names, &refuted);
        Pos p = inv->pos;
        Error err("loop invariant could not be verified at compile time", p);
        err.at(inv->end);
        err.label(inv->pos, inv->end, "this loop invariant");
        std::string hint = state_hint(facts, *inv);
        if (!hint.empty())
            err.note(hint);
        if (t == Tri::True)
            continue;
        if (t == Tri::False) {
            err = Error("loop invariant can never hold", p), err.at(inv->end),
            err.label(inv->pos, inv->end, "this loop invariant");
            err.hint("express the invariant as a relation over the loop variable, the "
                     "collection length, and the accumulator");
            report_error(std::move(err));
            continue;
        }
        err.hint("express the invariant as a relation over the loop variable, the "
                 "collection length, and the accumulator");
        report_unproven(std::move(err));
    }
}

void Engine::assume_loop_invariants(const Stmt& s, FactsMap& facts, std::vector<bool>* assumed) {
    if (assumed)
        assumed->assign(s.invariants.size(), false);
    for (size_t i = 0; i < s.invariants.size(); i++) {
        auto& inv = s.invariants[i];
        if (!inv || (i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            continue;
        bool dead = false;
        narrow(*inv, facts, true, &dead);
        if (assumed) {
            FactsMap check = facts;
            std::vector<std::pair<std::string, Info>> names;
            bool refuted = false;
            (*assumed)[i] = judge(*inv, check, std::nullopt, names, &refuted) == Tri::True;
        }
    }
}

bool Engine::invariant_touches_assigned(const Expr& inv,
                                        const std::unordered_set<std::string>& mutated,
                                        const std::string& loop_var) const {
    std::unordered_set<std::string> mentioned;
    collect_paths(inv, mentioned);
    for (auto& name : mentioned) {
        if (!loop_var.empty() && name == loop_var)
            continue;
        if (mutated.count(name))
            return true;
        for (auto& path : mutated)
            if (path.size() > name.size() && path.compare(0, name.size(), name) == 0 &&
                path[name.size()] == '.')
                return true;
    }
    return false;
}

void Engine::check_loop_invariant_step(const Stmt& s, const FactsMap& facts,
                                       const std::unordered_set<std::string>& mutated,
                                       const std::vector<bool>& assumed,
                                       const std::string& loop_var, const std::string& phase,
                                       bool skip_stale) {
    if (summarizing_)
        return;
    for (size_t i = 0; i < s.invariants.size(); i++) {
        auto& inv = s.invariants[i];
        if (!inv || (i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            continue;
        if (skip_stale && invariant_touches_assigned(*inv, mutated, loop_var))
            continue;
        FactsMap local = facts;
        std::vector<std::pair<std::string, Info>> result_names;
        bool refuted = false;
        Tri t = judge(*inv, local, std::nullopt, result_names, &refuted);
        if (t == Tri::True)
            continue;
        bool may_refute = (i < assumed.size() && assumed[i]) ||
                          !invariant_touches_assigned(*inv, mutated, loop_var);
        std::string hint = state_hint(facts, *inv);
        if (t == Tri::False && may_refute) {
            Error err("loop invariant does not hold " + phase, inv->pos);
            err.at(inv->end);
            err.label(inv->pos, inv->end, "this loop invariant");
            if (!hint.empty())
                err.note(hint);
            err.hint("the body must re-establish the invariant on every iteration");
            report_error(std::move(err));
            continue;
        }
        Error err("loop invariant could not be verified " + phase, inv->pos);
        err.at(inv->end);
        err.label(inv->pos, inv->end, "this loop invariant");
        if (!hint.empty())
            err.note(hint);
        err.hint("the body must re-establish the invariant on every iteration");
        report_unproven(std::move(err));
    }
}

bool Engine::body_has_early_exit(const Block& body) {
    for (auto& s : body.stmts) {
        if (s->kind == Stmt::Kind::Break || s->kind == Stmt::Kind::Continue ||
            s->kind == Stmt::Kind::Return)
            return true;
        if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForCond ||
            s->kind == Stmt::Kind::ForIn)
            continue;
        if (s->block && body_has_early_exit(*s->block))
            return true;
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            if (s->expr->then_e && s->expr->then_e->kind == Expr::Kind::Block &&
                s->expr->then_e->block && body_has_early_exit(*s->expr->then_e->block))
                return true;
            if (s->expr->else_e && s->expr->else_e->kind == Expr::Kind::Block &&
                s->expr->else_e->block && body_has_early_exit(*s->expr->else_e->block))
                return true;
        }
        if (s->expr && s->expr->kind == Expr::Kind::Match) {
            for (auto& arm : s->expr->arms)
                if (arm.body && arm.body->kind == Expr::Kind::Block && arm.body->block &&
                    body_has_early_exit(*arm.body->block))
                    return true;
        }
    }
    return false;
}

void Engine::derive_invariants(const Stmt& s, FactsMap& out, const Frame& body) {
    (void)body;
    std::vector<LoopPush> pushes;
    collect_pushes(*s.block, pushes, false);
    bool breaks = body_has_break(*s.block);
    bool nested = body_has_nested_loop(*s.block);
    std::unordered_set<std::string> mutated;
    collect_assigned(*s.block, mutated);
    Info lo, hi;
    if (s.lo)
        lo = eval(*s.lo, out);
    if (s.hi)
        hi = eval(*s.hi, out);
    long long lo_const = lo.known() && lo.has_iv && lo.iv.points_at(lo.iv.lo) ? lo.iv.lo : 0;
    long long hi_const = hi.known() && hi.has_iv && hi.iv.points_at(hi.iv.lo) ? hi.iv.lo : 0;
    Form lo_form, hi_form;
    bool lo_ok = s.lo && value_form_of(*s.lo, out, lo_form);
    bool hi_ok = s.hi && value_form_of(*s.hi, out, hi_form);
    for (auto& push : pushes) {
        if (push.conditionally)
            continue;
        auto it = out.find(push.container);
        if (it == out.end())
            continue;
        Info& info = it->second;
        info.kind = Info::K::List;
        info.has_len = true;
        if (nested || breaks) {
            info.len_iv = Interval::at_least(0);
            info.has_len_form = false;
            continue;
        }
        Form entry_len = Form::constant(0);
        if (info.has_len_form)
            entry_len = info.len_form;
        else if (info.has_len && info.len_iv.points_at(info.len_iv.lo))
            entry_len = Form::constant(info.len_iv.lo);
        if (lo_ok && hi_ok) {
            Form axis = hi_form;
            Form bank = lo_form;
            bank.negate();
            axis.add(bank);
            Form total = entry_len;
            total.add(axis);
            info.has_len_form = true;
            info.len_form = total;
            info.len_is_relation = true;
            if (hi_const > lo_const)
                info.len_iv = clamp_interval(nullptr, Interval::at_least(0));
        } else if (hi_const > lo_const) {
            info.len_iv = Interval::point(entry_len.offset + (hi_const - lo_const));
            info.has_len_form = false;
            info.len_is_relation = false;
        }
    }
}

void Engine::reset_loop_facts(FactsMap& facts, const FactsMap& original,
                              const std::unordered_set<std::string>& mutated) {
    for (auto& path : mutated) {
        invalidate_sweep(facts, path);
        auto it = original.find(path);
        if (it == original.end() || !it->second.ty)
            continue;
        TypePtr ty = it->second.ty;
        Info fresh = unknown_with_type(ty);
        if (is_int(ty)) {
            fresh.has_iv = true;
            fresh.iv = clamp_interval(ty, Interval::any());
            fresh.has_form = true;
            fresh.form = Form::term(key_of_path(path));
            fresh.id_key = key_of_path(path);
        } else if (is_container_kind(fresh.kind)) {
            fresh.has_len = true;
            fresh.len_iv = Interval::at_least(0);
            fresh.has_len_form = true;
            fresh.len_form = Form::term(key_of_len(path));
        }
        facts.insert_or_assign(path, fresh);
    }
}

void Engine::apply_halving_bounds(const Stmt& s, const FactsMap& before, FactsMap& after) {
    if (!s.cond || !s.block || body_has_nested_loop(*s.block))
        return;
    const Expr& cond = *s.cond;
    if (cond.kind != Expr::Kind::Binary || !cond.lhs || !cond.rhs ||
        cond.rhs->kind != Expr::Kind::Int)
        return;
    long long threshold = cond.rhs->ival;
    bool test = (cond.op == ">" && threshold == 1) || (cond.op == ">=" && threshold == 2);
    if (!test)
        return;
    std::string axis = path_of(*cond.lhs);
    if (axis.empty() || !is_int(cond.lhs->ty))
        return;
    int bits = int_bits_of_type(cond.lhs->ty);
    if (bits <= 1)
        return;

    bool halving = false;
    std::unordered_map<std::string, int> increments;
    for (auto& stmt : s.block->stmts) {
        if (stmt->kind != Stmt::Kind::Assign || !stmt->expr || !stmt->rhs)
            continue;
        std::string target = path_of(*stmt->expr);
        if (target.empty())
            continue;
        if (target == axis) {
            if (stmt->op == "/=" && stmt->rhs->kind == Expr::Kind::Int &&
                stmt->rhs->ival >= 2)
                halving = true;
            if (stmt->op == "=" && stmt->rhs->kind == Expr::Kind::Binary &&
                stmt->rhs->op == "/" && stmt->rhs->lhs && stmt->rhs->rhs &&
                stmt->rhs->lhs->kind == Expr::Kind::Var && stmt->rhs->lhs->text == axis &&
                stmt->rhs->rhs->kind == Expr::Kind::Int && stmt->rhs->rhs->ival >= 2)
                halving = true;
            continue;
        }
        if (stmt->op == "+=" && stmt->rhs->kind == Expr::Kind::Int && stmt->rhs->ival > 0) {
            increments[target] += static_cast<int>(stmt->rhs->ival);
        } else if (stmt->op == "=" && stmt->rhs->kind == Expr::Kind::Binary &&
                   stmt->rhs->op == "+" && stmt->rhs->lhs && stmt->rhs->rhs &&
                   stmt->rhs->lhs->kind == Expr::Kind::Var && stmt->rhs->lhs->text == target &&
                   stmt->rhs->rhs->kind == Expr::Kind::Int && stmt->rhs->rhs->ival > 0) {
            increments[target] += static_cast<int>(stmt->rhs->rhs->ival);
        } else {
            increments[target] = -1;
        }
    }
    if (!halving)
        return;

    for (auto& entry : increments) {
        if (entry.second <= 0)
            continue;
        auto it = after.find(entry.first);
        if (it == after.end() || !is_int_kind(it->second.kind))
            continue;
        long long start = 0;
        auto prior = before.find(entry.first);
        if (prior != before.end() && prior->second.has_iv &&
            prior->second.has_upper()) {
            start = prior->second.iv.hi;
        } else {
            Interval full;
            if (full_range(it->second.ty, full))
                start = full.hi;
            else
                continue;
        }
        long long budget = static_cast<long long>(bits) * entry.second;
        long long cap = 0;
        if (__builtin_add_overflow(start, budget, &cap))
            continue;
        it->second.has_iv = true;
        it->second.iv.meet(Interval::at_most(cap));
    }
}

void Engine::walk_for_range(const Stmt& s, Frame& fr) {
    if (!s.block)
        return;
    FactsMap pre = fr.facts;
    Info lo, hi;
    if (s.lo)
        lo = eval(*s.lo, fr.facts);
    if (s.hi)
        hi = eval(*s.hi, fr.facts);
    TypePtr it = s.lo ? s.lo->ty : nullptr;
    std::string hi_key;
    if (hi.has_form && hi.form.denom == 1 && hi.form.offset == 0 &&
        hi.form.terms.size() == 1 && hi.form.terms.begin()->second == 1)
        hi_key = hi.form.terms.begin()->first;
    else if (s.hi) {
        std::string path = path_of(*s.hi);
        if (!path.empty())
            hi_key = key_of_path(path);
    }

    FactsMap header = pre;
    long long lo_point = 0;
    bool lo_is_point =
        lo.known() && lo.has_iv && lo.iv.has_lower() && lo.iv.has_upper() && lo.iv.lo == lo.iv.hi;
    if (lo_is_point) {
        lo_point = lo.iv.lo;
        if (s.hi) {
            bool dead = false;
            if (is_len_expr(*s.hi))
                narrow_len_literal(header, *s.hi, ">=", lo_point, &dead);
            else
                narrow_int_literal(header, *s.hi, ">=", lo_point, &dead);
            if (!dead)
                hi = eval(*s.hi, header);
        }
    }

    bool empty = false;
    if (s.lo && s.hi && lo.has_iv && lo.has_lower() && hi.has_iv && hi.has_upper() &&
        hi.iv.hi <= lo.iv.lo)
        empty = true;

    FactsMap entry_facts = pre;
    FactsMap body_facts = pre;
    if (s.lo) {
        long long llo = lo.known() && lo.has_iv && lo.has_lower()
                            ? lo.iv.lo
                            : (is_unsigned_int(it) ? 0 : LLONG_MIN / 2);
        Info iter;
        iter.set = true;
        iter.kind = Info::K::Int;
        iter.ty = it;
        iter.has_form = true;
        iter.form = Form::term(key_of_path(s.name));
        iter.id_key = key_of_path(s.name);
        iter.has_iv = true;
        if (hi.known() && hi.has_iv && hi.has_upper())
            iter.iv = clamp_interval(it, Interval::range(llo, hi.iv.hi - 1));
        else
            iter.iv = clamp_interval(it, Interval::at_least(llo));
        if (iter.has_iv && iter.iv.has_lower() && iter.iv.has_upper() && iter.iv.lo > iter.iv.hi)
            empty = true;
        if (!hi_key.empty())
            iter.ubs.push_back(Info::UB{hi_key, -1, false});

        Info first = iter;
        if (lo.known() && lo.has_form)
            first.form = lo.form;
        if (lo.known() && lo.has_iv)
            first.iv = clamp_interval(it, lo.iv);
        else
            first.iv = clamp_interval(it, Interval::at_least(llo));
        first.ubs = iter.ubs;

        body_facts.insert_or_assign(s.name, iter);
        entry_facts.insert_or_assign(s.name, first);
    }

    check_loop_invariants(s, entry_facts);

    if (empty) {
        fr.facts = std::move(pre);
        fr.flow = Flow{};
        return;
    }

    size_t saved_assumptions = path_assumptions_.size();
    for (size_t i = 0; i < s.invariants.size(); i++) {
        if (!s.invariants[i] || (i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            continue;
        path_assumptions_.emplace_back(s.invariants[i].get(), true);
    }

    bool has_compile_invariants = false;
    for (size_t i = 0; i < s.invariants.size(); i++)
        if (s.invariants[i] && !(i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            has_compile_invariants = true;

    std::unordered_set<std::string> mutated;
    collect_assigned(*s.block, mutated);
    std::unordered_set<std::string> length_mutated;
    collect_length_assigned(*s.block, length_mutated);
    auto filter_length_reset = [&](std::unordered_set<std::string>& reset) {
        for (auto it = reset.begin(); it != reset.end();) {
            auto entry = pre.find(*it);
            if (entry != pre.end() && is_container_kind(entry->second.kind) &&
                !length_mutated.count(*it))
                it = reset.erase(it);
            else
                ++it;
        }
    };
    bool early_exit = body_has_early_exit(*s.block);

    Frame body;
    body.facts = body_facts;
    std::vector<bool> assumed;
    assume_loop_invariants(s, body.facts, &assumed);
    if (has_compile_invariants || s.hi) {
        loop_depth_++;
        walk_block(*s.block, body);
        loop_depth_--;
    }
    if (body.flow.returned) {
        path_assumptions_.resize(saved_assumptions);
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }

    bool loop_var_assigned = mutated.count(s.name) != 0;
    if (has_compile_invariants && !early_exit && s.lo && !loop_var_assigned) {
        auto current = body.facts.find(s.name);
        if (current != body.facts.end()) {
            FactsMap next = body.facts;
            Info advanced = current->second;
            if (advanced.has_form) {
                Form one = Form::constant(1);
                advanced.form.add(one);
            }
            if (advanced.has_iv && !advanced.iv.full) {
                if (advanced.iv.has_lower())
                    advanced.iv.lo += 1;
                if (advanced.iv.has_upper() && advanced.iv.hi < LLONG_MAX)
                    advanced.iv.hi += 1;
                advanced.iv = clamp_interval(it, advanced.iv);
            }
            advanced.ubs.clear();
            if (!hi_key.empty())
                advanced.ubs.push_back(Info::UB{hi_key, 0, false});
            next.insert_or_assign(s.name, advanced);
            check_loop_invariant_step(s, next, mutated, assumed, s.name, "after the loop body",
                                      false);
        }
    }

    bool boundary_reachable = s.lo && s.hi && lo.has_iv && lo.has_upper() && hi.has_iv &&
                              hi.has_lower() && hi.iv.lo >= lo.iv.hi;
    if (has_compile_invariants && !early_exit && s.hi && boundary_reachable) {
        Info end = eval(*s.hi, header);
        if (end.known() && is_int_kind(end.kind)) {
            end.ty = it ? it : end.ty;
            FactsMap term = header;
            term.insert_or_assign(s.name, end);
            std::vector<bool> boundary_assumed;
            check_loop_invariant_step(s, term, mutated, boundary_assumed, s.name,
                                      "at the loop boundary", true);
        }
    }

    path_assumptions_.resize(saved_assumptions);

    if (has_compile_invariants) {
        FactsMap after = pre;
        derive_invariants(s, after, body);

        std::vector<LoopPush> pushes;
        collect_pushes(*s.block, pushes, false);
        std::unordered_set<std::string> unconditional;
        std::unordered_set<std::string> conditional;
        for (auto& push : pushes) {
            if (push.conditionally)
                conditional.insert(push.container);
            else
                unconditional.insert(push.container);
        }
        std::unordered_set<std::string> reset;
        for (auto& m : mutated) {
            if (unconditional.count(m) && !conditional.count(m))
                continue;
            reset.insert(m);
        }
        filter_length_reset(reset);
        reset_loop_facts(after, pre, reset);
        auto outer_loop_var = pre.find(s.name);
        bool had_outer_loop_var = outer_loop_var != pre.end();
        Info saved_outer_loop_var;
        if (had_outer_loop_var)
            saved_outer_loop_var = outer_loop_var->second;
        if (s.hi) {
            Info end = eval(*s.hi, header);
            if (end.known() && is_int_kind(end.kind)) {
                end.ty = it ? it : end.ty;
                after.insert_or_assign(s.name, end);
            }
        }
        assume_loop_invariants(s, after);
        if (had_outer_loop_var)
            after.insert_or_assign(s.name, saved_outer_loop_var);
        else {
            if (summarizing_) {
                auto loop_var = after.find(s.name);
                if (loop_var != after.end() && loop_var->second.has_form)
                    summary_aliases_[s.name] = loop_var->second;
            }
            after.erase(s.name);
        }
        fr.facts = std::move(after);
        fr.flow = Flow{};
        return;
    }

    std::vector<LoopPush> pushes;
    collect_pushes(*s.block, pushes, false);
    bool breaks = body_has_break(*s.block);
    bool nested = body_has_nested_loop(*s.block);
    FactsMap after = pre;
    for (auto& push : pushes) {
        if (push.conditionally)
            continue;
        auto it = after.find(push.container);
        if (it == after.end())
            continue;
        Info& info = it->second;
        if (!info.has_len || !info.len_iv.has_lower() || !info.len_iv.has_upper() ||
            info.len_iv.lo != info.len_iv.hi)
            continue;
        long long before = info.len_iv.lo;
        long long iterations_hi = -1;
        if (lo.known() && hi.known() && lo.has_iv && hi.has_iv && lo.iv.points_at(lo.iv.lo) &&
            hi.iv.points_at(hi.iv.lo) && hi.iv.lo > lo.iv.lo)
            iterations_hi = hi.iv.lo - lo.iv.lo;
        if (nested)
            continue;
        if (!breaks && iterations_hi >= 0) {
            info.len_iv = Interval::point(before + iterations_hi);
            info.has_len_form = false;
            info.len_is_relation = false;
        } else {
            info.len_iv = Interval::at_least(before);
            info.has_len_form = false;
            info.len_is_relation = false;
        }
    }
    std::unordered_set<std::string> reset = mutated;
    filter_length_reset(reset);
    reset_loop_facts(after, pre, reset);
    fr.facts = std::move(after);
    fr.flow = Flow{};
}

void Engine::walk_for_in(const Stmt& s, Frame& fr) {
    if (!s.block)
        return;
    FactsMap pre = fr.facts;
    TypePtr elem = nullptr;
    if (s.expr) {
        eval(*s.expr, fr.facts);
        if (s.expr->ty) {
            if (s.expr->ty->kind == Type::Kind::List)
                elem = s.expr->ty->elem;
            else if (s.expr->ty->kind == Type::Kind::Map)
                elem = s.expr->ty->key;
        }
    }

    FactsMap header = pre;
    if (!s.name.empty())
        header.insert_or_assign(s.name, unknown_with_type(elem));

    check_loop_invariants(s, header);

    size_t saved_assumptions = path_assumptions_.size();
    for (size_t i = 0; i < s.invariants.size(); i++) {
        if (!s.invariants[i] || (i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            continue;
        path_assumptions_.emplace_back(s.invariants[i].get(), true);
    }
    Frame body;
    body.facts = header;
    std::vector<bool> assumed;
    assume_loop_invariants(s, body.facts, &assumed);
    loop_depth_++;
    walk_block(*s.block, body);
    loop_depth_--;
    if (body.flow.returned) {
        path_assumptions_.resize(saved_assumptions);
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }

    std::unordered_set<std::string> mutated;
    collect_assigned(*s.block, mutated);
    if (!body_has_early_exit(*s.block))
        check_loop_invariant_step(s, body.facts, mutated, assumed, s.name, "after the loop body",
                                  false);

    path_assumptions_.resize(saved_assumptions);

    bool push_safe = true;
    PushBounds pushes = push_bounds_block(*s.block, push_safe);
    bool can_derive = push_safe && !body_has_early_exit(*s.block) &&
                      !body_has_nested_loop(*s.block) && s.expr;
    FactsMap source_facts = pre;
    Info source;
    Form source_len;
    bool source_len_known = false;
    if (can_derive) {
        source = eval(*s.expr, source_facts);
        if (source.has_len_form) {
            source_len = source.len_form;
            source_len_known = true;
        } else if (source.has_len && source.len_iv.points_at(source.len_iv.lo)) {
            source_len = Form::constant(source.len_iv.lo);
            source_len_known = true;
        }
    }

    FactsMap after = pre;
    reset_loop_facts(after, pre, mutated);
    if (can_derive && source_len_known) {
        for (auto& push : pushes) {
            if (push.second.first != push.second.second || push.second.first <= 0)
                continue;
            auto entry = pre.find(push.first);
            if (entry == pre.end() || !is_container_kind(entry->second.kind))
                continue;
            Form entry_len;
            if (entry->second.has_len_form)
                entry_len = entry->second.len_form;
            else if (entry->second.has_len &&
                     entry->second.len_iv.points_at(entry->second.len_iv.lo))
                entry_len = Form::constant(entry->second.len_iv.lo);
            else
                continue;
            Form added = source_len;
            added.multiply(push.second.first);
            Form total = entry_len;
            total.add(added);
            auto it = after.find(push.first);
            if (it == after.end() || !is_container_kind(it->second.kind))
                continue;
            it->second.has_len = true;
            it->second.has_len_form = true;
            it->second.len_form = total;
            it->second.len_iv = Interval::at_least(0);
        }
    }
    assume_loop_invariants(s, after);
    fr.facts = std::move(after);
    fr.flow = Flow{};
}

void Engine::walk_for_cond(const Stmt& s, Frame& fr) {
    if (!s.block)
        return;
    FactsMap pre = fr.facts;
    bool dead = false;
    if (s.cond) {
        eval(*s.cond, pre);
        narrow(*s.cond, pre, true, &dead);
    }
    if (dead) {
        fr.facts = std::move(pre);
        return;
    }
    check_loop_invariants(s, pre);
    size_t saved_assumptions = path_assumptions_.size();
    if (s.cond)
        path_assumptions_.emplace_back(s.cond.get(), true);
    for (size_t i = 0; i < s.invariants.size(); i++) {
        if (!s.invariants[i] || (i < s.invariants_runtime.size() && s.invariants_runtime[i]))
            continue;
        path_assumptions_.emplace_back(s.invariants[i].get(), true);
    }
    Frame body;
    body.facts = pre;
    std::vector<bool> assumed;
    assume_loop_invariants(s, body.facts, &assumed);
    loop_depth_++;
    walk_block(*s.block, body);
    loop_depth_--;
    if (body.flow.returned) {
        path_assumptions_.resize(saved_assumptions);
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }
    bool constant_loop =
        !s.cond || (s.cond->kind == Expr::Kind::Bool && s.cond->bval);
    if (constant_loop && !body_has_break(*s.block)) {
        path_assumptions_.resize(saved_assumptions);
        fr.flow.returned = true;
        fr.dead = true;
        return;
    }
    std::unordered_set<std::string> mutated;
    collect_assigned(*s.block, mutated);
    std::unordered_set<std::string> length_mutated;
    collect_length_assigned(*s.block, length_mutated);
    if (!body_has_early_exit(*s.block))
        check_loop_invariant_step(s, body.facts, mutated, assumed, "", "after the loop body",
                                  false);
    path_assumptions_.resize(saved_assumptions);
    FactsMap base = fr.facts;
    std::unordered_set<std::string> reset = mutated;
    for (auto it = reset.begin(); it != reset.end();) {
        auto entry = base.find(*it);
        if (entry != base.end() && is_container_kind(entry->second.kind) &&
            !length_mutated.count(*it))
            it = reset.erase(it);
        else
            ++it;
    }
    reset_loop_facts(fr.facts, base, reset);
    assume_loop_invariants(s, fr.facts);
    apply_halving_bounds(s, base, fr.facts);
    fr.flow = Flow{};
}

void Engine::collect_assigned(const Block& b, std::unordered_set<std::string>& out) {
    for (auto& s : b.stmts) {
        if (s->kind == Stmt::Kind::Assign && s->expr) {
            std::unordered_set<std::string> touched;
            collect_paths(*s->expr, touched);
            for (auto& p : touched)
                out.insert(p);
        }
        if (s->block)
            collect_assigned(*s->block, out);
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            if (s->expr->then_e && s->expr->then_e->kind == Expr::Kind::Block &&
                s->expr->then_e->block)
                collect_assigned(*s->expr->then_e->block, out);
            if (s->expr->else_e && s->expr->else_e->kind == Expr::Kind::Block &&
                s->expr->else_e->block)
                collect_assigned(*s->expr->else_e->block, out);
        }
    }
}

void Engine::collect_length_assigned(const Block& b, std::unordered_set<std::string>& out) {
    for (auto& s : b.stmts) {
        if (s->kind == Stmt::Kind::Assign && s->expr &&
            s->expr->kind != Expr::Kind::Index) {
            std::unordered_set<std::string> touched;
            collect_paths(*s->expr, touched);
            for (auto& p : touched)
                out.insert(p);
        }
        if (s->block)
            collect_length_assigned(*s->block, out);
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            if (s->expr->then_e && s->expr->then_e->kind == Expr::Kind::Block &&
                s->expr->then_e->block)
                collect_length_assigned(*s->expr->then_e->block, out);
            if (s->expr->else_e && s->expr->else_e->kind == Expr::Kind::Block &&
                s->expr->else_e->block)
                collect_length_assigned(*s->expr->else_e->block, out);
        }
    }
}

void Engine::collect_pushes(const Block& body, std::vector<LoopPush>& out, bool conditional) {
    for (auto& s : body.stmts) {
        if (s->kind == Stmt::Kind::Assign && s->op == "+=" && s->expr &&
            s->expr->kind == Expr::Kind::Var && s->rhs && s->rhs->kind == Expr::Kind::List &&
            s->expr->ty && s->expr->ty->kind == Type::Kind::List) {
            LoopPush push;
            push.container = s->expr->text;
            push.conditionally = conditional;
            out.push_back(push);
        }
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            const Expr& cond = *s->expr;
            if (cond.then_e && cond.then_e->kind == Expr::Kind::Block && cond.then_e->block)
                collect_pushes(*cond.then_e->block, out, true);
            if (cond.else_e && cond.else_e->kind == Expr::Kind::Block && cond.else_e->block)
                collect_pushes(*cond.else_e->block, out, true);
        }
        if (s->block)
            collect_pushes(*s->block, out, conditional);
    }
}

bool Engine::body_has_break(const Block& body) {
    for (auto& s : body.stmts) {
        if (s->kind == Stmt::Kind::Break)
            return true;
        if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForCond ||
            s->kind == Stmt::Kind::ForIn)
            continue;
        if (s->block && body_has_break(*s->block))
            return true;
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            if (s->expr->then_e && s->expr->then_e->kind == Expr::Kind::Block &&
                s->expr->then_e->block && body_has_break(*s->expr->then_e->block))
                return true;
            if (s->expr->else_e && s->expr->else_e->kind == Expr::Kind::Block &&
                s->expr->else_e->block && body_has_break(*s->expr->else_e->block))
                return true;
        }
    }
    return false;
}

bool Engine::body_has_nested_loop(const Block& body) {
    for (auto& s : body.stmts) {
        if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForCond ||
            s->kind == Stmt::Kind::ForIn)
            return true;
        if (s->block && body_has_nested_loop(*s->block))
            return true;
        if (s->expr && s->expr->kind == Expr::Kind::If) {
            if (s->expr->then_e && s->expr->then_e->kind == Expr::Kind::Block &&
                s->expr->then_e->block && body_has_nested_loop(*s->expr->then_e->block))
                return true;
            if (s->expr->else_e && s->expr->else_e->kind == Expr::Kind::Block &&
                s->expr->else_e->block && body_has_nested_loop(*s->expr->else_e->block))
                return true;
        }
    }
    return false;
}

bool Engine::body_assigns(const Block& body, const std::string& path) {
    std::unordered_set<std::string> assigned;
    collect_assigned(body, assigned);
    return assigned.count(path) != 0;
}

void Engine::collect_result_guarantees(const Expr& expr, FactsMap& facts,
                                       std::vector<ExprPtr>& out) {
    if (expr.kind == Expr::Kind::Call) {
        Info value = eval(expr, facts);
        for (auto& guarantee : value.guarantees) {
            if (!guarantee)
                continue;
            ExprPtr inst = instantiate_self(*guarantee, expr);
            if (inst)
                out.push_back(std::move(inst));
        }
        for (auto& arg : expr.args)
            if (arg)
                collect_result_guarantees(*arg, facts, out);
        return;
    }
    if (expr.lhs)
        collect_result_guarantees(*expr.lhs, facts, out);
    if (expr.rhs)
        collect_result_guarantees(*expr.rhs, facts, out);
    if (expr.cond)
        collect_result_guarantees(*expr.cond, facts, out);
    if (expr.then_e)
        collect_result_guarantees(*expr.then_e, facts, out);
    if (expr.else_e)
        collect_result_guarantees(*expr.else_e, facts, out);
    for (auto& arg : expr.args)
        if (arg)
            collect_result_guarantees(*arg, facts, out);
}

void Engine::check_postconditions_expr(Frame& fr, const Expr& expr) {
    if (expr.kind != Expr::Kind::If || !expr.cond) {
        Info result = eval(expr, fr.facts);
        check_postconditions(fr, &expr, result);
        return;
    }
    Tri t = Tri::Unknown;
    Info cond = eval(*expr.cond, fr.facts);
    if (cond.truth)
        t = *cond.truth ? Tri::True : Tri::False;
    check_static_if(expr, t);
    auto check_branch = [&](const Expr* branch, bool wanted) {
        if (!branch)
            return;
        Frame local;
        local.facts = fr.facts;
        bool dead = false;
        narrow(*expr.cond, local.facts, wanted, &dead);
        if (dead)
            return;
        size_t saved = path_assumptions_.size();
        path_assumptions_.emplace_back(expr.cond.get(), wanted);
        check_postconditions_expr(local, *branch);
        path_assumptions_.resize(saved);
    };
    if (t == Tri::True) {
        check_branch(expr.then_e.get(), true);
        return;
    }
    if (t == Tri::False) {
        check_branch(expr.else_e.get(), false);
        return;
    }
    check_branch(expr.then_e.get(), true);
    check_branch(expr.else_e.get(), false);
}

void Engine::check_postconditions(Frame& fr, const Expr* result_expr, const Info& result) {
    if (!fn_ || fn_->contracts.empty())
        return;
    if (result_expr && result_expr->kind == Expr::Kind::If) {
        check_postconditions_expr(fr, *result_expr);
        return;
    }
    bool recursive = function_is_recursive(*fn_);
    // Every named post result is another name for the same returned value, so
    // clauses can relate them (for example `post s => s == r`).
    std::vector<std::string> post_result_names;
    for (auto& clause : fn_->contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Post || !clause.expr ||
            clause.result_name.empty())
            continue;
        if (std::find(post_result_names.begin(), post_result_names.end(), clause.result_name) ==
            post_result_names.end())
            post_result_names.push_back(clause.result_name);
    }
    for (auto& clause : fn_->contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Post || !clause.expr)
            continue;
        // Recursive effect contracts are induction hypotheses for recursive calls.
        if (recursive && clause.result_name.empty())
            continue;
        FactsMap local = fr.facts;
        if (!clause.result_name.empty()) {
            Info r = result;
            r.ty = fn_->ret;
            local.insert_or_assign(clause.result_name, r);
            if (result_expr) {
                std::string rp = path_of(*result_expr);
                if (!rp.empty()) {
                    if (const Info* src = find_info(local, rp)) {
                        Info aliased = *src;
                        local.insert_or_assign(clause.result_name, aliased);
                    }
                }
                if (result_expr->kind == Expr::Kind::RecordLit && result_expr->ty &&
                    result_expr->ty->kind == Type::Kind::Record) {
                    std::string type = type_name(result_expr->ty);
                    for (auto& name : result_expr->names) {
                        std::string field_path = "{" + type + "." + name + "}";
                        auto it = local.find(field_path);
                        if (it != local.end())
                            local.insert_or_assign(clause.result_name + "." + name, it->second);
                    }
                }
                if (result_expr->kind == Expr::Kind::Call && result_expr->lhs &&
                    result_expr->lhs->kind == Expr::Kind::Var && !clause.result_name.empty()) {
                    std::string target = !result_expr->method_import.empty()
                                             ? result_expr->method_import
                                             : result_expr->lhs->text;
                    Function* callee = function_named(target);
                    if (callee) {
                        auto placeholder = std::make_unique<Expr>();
                        placeholder->kind = Expr::Kind::Var;
                        placeholder->text = clause.result_name;
                        std::unordered_map<std::string, const Expr*> subs;
                        for (size_t i = 0;
                             i < callee->params.size() && i < result_expr->args.size(); i++)
                            if (result_expr->args[i])
                                subs[callee->params[i].name] = result_expr->args[i].get();
                        for (auto& post : callee->contracts) {
                            if (post.runtime || post.kind != Contract::Kind::Post || !post.expr ||
                                post.result_name.empty())
                                continue;
                            subs[post.result_name] = placeholder.get();
                            ExprPtr inst = substitute_expr(*post.expr, subs);
                            if (inst) {
                                eval(*inst, local);
                                bool dead = false;
                                narrow(*inst, local, true, &dead);
                            }
                        }
                    }
                }
            }
        }
        if (result_expr && result_expr->kind == Expr::Kind::Call && !clause.result_name.empty()) {
            std::string target = !result_expr->method_import.empty() ? result_expr->method_import
                                                                     : (result_expr->lhs &&
                                                                                result_expr->lhs
                                                                                        ->kind ==
                                                                                    Expr::Kind::Var
                                                                            ? result_expr->lhs
                                                                                  ->text
                                                                            : std::string());
            Function* callee = target.empty() ? nullptr : function_named(target);
            if (callee && (callee->body || callee->arrow)) {
                std::unordered_map<std::string, const Expr*> subs;
                ExprPtr self = var_expr(kSelfPlaceholder);
                subs[clause.result_name] = self.get();
                ExprPtr relation = substitute_expr(*clause.expr, subs);
                if (relation) {
                    std::unordered_map<std::string, const Expr*> arg_subs;
                    for (size_t i = 0;
                         i < callee->params.size() && i < result_expr->args.size(); i++) {
                        const Expr* arg = result_expr->args[i].get();
                        if (!arg || arg->kind != Expr::Kind::Var)
                            continue;
                        if (arg->text != callee->params[i].name)
                            arg_subs[arg->text] = var_expr(callee->params[i].name).release();
                    }
                    if (!arg_subs.empty()) {
                        ExprPtr rewritten = substitute_expr(*relation, arg_subs);
                        for (auto& slot : arg_subs)
                            delete slot.second;
                        if (rewritten)
                            relation = std::move(rewritten);
                    }
                    if (prove_function_relation(*callee, *relation)) {
                        auto result_it = local.find(clause.result_name);
                        if (result_it != local.end())
                            result_it->second.guarantees.push_back(
                                std::shared_ptr<Expr>(relation.release()));
                        continue;
                    }
                }
            }
        }
        if (!clause.result_name.empty()) {
            std::vector<std::pair<std::string, Info>> alias_facts;
            std::string prefix = clause.result_name + ".";
            for (auto& entry : local) {
                if (entry.first.rfind(prefix, 0) == 0)
                    alias_facts.emplace_back(entry.first.substr(prefix.size()), entry.second);
            }
            auto base_it = local.find(clause.result_name);
            for (auto& name : post_result_names) {
                if (name == clause.result_name)
                    continue;
                if (base_it != local.end())
                    local.insert_or_assign(name, base_it->second);
                for (auto& fact : alias_facts)
                    local.insert_or_assign(name + "." + fact.first, fact.second);
            }
        }
        std::vector<std::pair<std::string, Info>> names;
        if (!clause.result_name.empty())
            names.emplace_back(clause.result_name, result);
        ExprPtr specialized_clause;
        std::string result_variant;
        if (result_expr && result_expr->kind == Expr::Kind::Call) {
            if (result_expr->ctor_variant)
                result_variant = result_expr->ctor_variant->name;
            else if (result_expr->lhs && result_expr->lhs->kind == Expr::Kind::Var) {
                const std::string& name = result_expr->lhs->text;
                if (name == "Some" || name == "None" || name == "Success" || name == "Error")
                    result_variant = name;
            }
        }
        if (clause.expr->kind == Expr::Kind::Match && clause.expr->lhs &&
            clause.expr->lhs->kind == Expr::Kind::Var &&
            clause.expr->lhs->text == clause.result_name && !result_variant.empty()) {
            const std::string& variant_name = result_variant;
            for (auto& arm : clause.expr->arms) {
                bool matches = arm.pat.wildcard || arm.pat.ctor == variant_name;
                if (!matches && arm.pat.ctor.size() > variant_name.size()) {
                    std::string suffix = arm.pat.ctor.substr(
                        arm.pat.ctor.size() - variant_name.size());
                    matches = suffix == variant_name &&
                              (arm.pat.ctor[arm.pat.ctor.size() - variant_name.size() - 1] == '.' ||
                               arm.pat.ctor[arm.pat.ctor.size() - variant_name.size() - 1] == ':');
                }
                if (!matches || !arm.body)
                    continue;
                std::unordered_map<std::string, const Expr*> subs;
                for (size_t i = 0; i < arm.pat.binders.size() && i < result_expr->args.size();
                     i++) {
                    if (arm.pat.binders[i] == "_" || arm.pat.binders[i].empty() ||
                        !result_expr->args[i])
                        continue;
                    subs[arm.pat.binders[i]] = result_expr->args[i].get();
                }
                specialized_clause = substitute_expr(*arm.body, subs);
                break;
            }
        }
        if (!specialized_clause && result_expr && !clause.result_name.empty() &&
            !result_expr->ctor_type &&
            (result_expr->kind == Expr::Kind::Var || result_expr->kind == Expr::Kind::Field) &&
            !path_of(*result_expr).empty()) {
            std::unordered_map<std::string, const Expr*> subs;
            subs[clause.result_name] = result_expr;
            specialized_clause = substitute_expr(*clause.expr, subs);
        }
        const Expr& judged_clause = specialized_clause ? *specialized_clause : *clause.expr;
        if (result_expr) {
            bool known_truth = false;
            if (guarantee_truth_value(judged_clause, *result_expr, result, known_truth) &&
                known_truth)
                continue;
        }
        std::vector<ExprPtr> extra_assumptions;
        size_t saved_assumptions = path_assumptions_.size();
        if (result_expr) {
            for (auto& guarantee : result.guarantees) {
                if (!guarantee)
                    continue;
                ExprPtr inst = instantiate_self(*guarantee, *result_expr);
                if (!inst)
                    continue;
                path_assumptions_.emplace_back(inst.get(), true);
                extra_assumptions.push_back(std::move(inst));
            }
            std::vector<ExprPtr> nested;
            collect_result_guarantees(*result_expr, fr.facts, nested);
            for (auto& assumption : nested) {
                path_assumptions_.emplace_back(assumption.get(), true);
                extra_assumptions.push_back(std::move(assumption));
            }
        }
        bool refuted = false;
        Tri t = judge(judged_clause, local, std::nullopt, names, &refuted,
                      specialized_clause ? nullptr : result_expr);
        path_assumptions_.resize(saved_assumptions);
        if (t == Tri::True)
            continue;
        Pos p = clause.expr->pos;
        std::string hint = state_hint(fr.facts, *clause.expr);
        if (t == Tri::False) {
            Error err("postcondition can never hold at this return", p);
            err.at(clause.expr->end);
            err.label(clause.expr->pos, clause.expr->end, "this postcondition");
            if (!hint.empty())
                err.note(hint);
            err.hint("postconditions must follow from the function's arms; state the "
                     "relation in terms of the parameter facts and the result");
            report_error(std::move(err));
            continue;
        }
        Error err("postcondition could not be verified at compile time", p);
        err.at(clause.expr->end);
        err.label(clause.expr->pos, clause.expr->end, "this postcondition");
        if (!hint.empty())
            err.note(hint);
        err.hint("postconditions must follow from the function's arms; state the "
                 "relation in terms of the parameter facts and the result");
        report_unproven(std::move(err));
    }
}

void Engine::analyze_function(Function& fn, bool check_post) {
    Function* saved_fn = fn_;
    bool saved_summarizing = summarizing_;
    bool saved_requirements = analyzing_requirements_;
    std::vector<Info> saved_returns = std::move(summary_returns_);
    size_t saved_assumptions = path_assumptions_.size();
    fn_ = &fn;
    summarizing_ = false;
    analyzing_requirements_ = !check_post;
    summary_returns_.clear();

    Frame fr;
    fr.facts.clear();
    for (auto& p : fn.params) {
        Info info = unknown_with_type(p.type);
        if (p.type && is_int(p.type)) {
            info.has_iv = true;
            info.iv = clamp_interval(p.type, Interval::any());
            info.has_form = true;
            info.form = Form::term(key_of_path(p.name));
            info.id_key = key_of_path(p.name);
        }
        if (p.type && is_container_kind(info.kind)) {
            info.has_len_form = true;
            info.len_form = Form::term(key_of_len(p.name));
            info.has_len = true;
            info.len_iv = clamp_interval(nullptr, Interval::at_least(0));
            info.len_is_relation = false;
        }
        fr.facts.insert_or_assign(p.name, info);
    }
    for (auto& clause : fn.contracts) {
        if (clause.runtime || clause.kind != Contract::Kind::Pre || !clause.expr)
            continue;
        bool dead = false;
        narrow(*clause.expr, fr.facts, true, &dead);
        path_assumptions_.emplace_back(clause.expr.get(), true);
    }
    // Inferred preconditions are real assumptions while proving the body: the
    // same clause is checked at every call to the function, exactly like an
    // explicit `pre`.
    auto inferred = inferred_pres_.find(&fn);
    if (inferred != inferred_pres_.end())
        for (auto& clause : inferred->second) {
            if (!clause.expr)
                continue;
            bool dead = false;
            narrow(*clause.expr, fr.facts, true, &dead);
            path_assumptions_.emplace_back(clause.expr.get(), true);
        }
    if (fn.arrow) {
        Info result = eval(*fn.arrow, fr.facts);
        if (check_post)
            check_postconditions(fr, fn.arrow.get(), result);
    } else if (fn.body) {
        walk_block(*fn.body, fr);
    }

    path_assumptions_.resize(saved_assumptions);
    summary_returns_ = std::move(saved_returns);
    summarizing_ = saved_summarizing;
    analyzing_requirements_ = saved_requirements;
    fn_ = saved_fn;
}

void Engine::ensure_requirements(Function& fn) {
    if (requirements_ready_.count(&fn) || requirements_in_flight_.count(&fn))
        return;
    // Without parameters there is nothing an inferred precondition could
    // constrain, and externs/lambdas have no body to analyse.
    if (fn.is_extern || fn.is_lambda || fn.params.empty() || (!fn.body && !fn.arrow)) {
        requirements_ready_.insert(&fn);
        return;
    }
    requirements_in_flight_.insert(&fn);
    bool saved_suppress = suppress_reports_;
    suppress_reports_ = true;
    analyze_function(fn, false);
    suppress_reports_ = saved_suppress;
    requirements_in_flight_.erase(&fn);
    requirements_ready_.insert(&fn);
}

bool Engine::can_infer_precondition(const Function& fn, const Expr& clause) const {
    if (!fn.pub && !fn.is_test && !called_names_.count(function_base_name(fn.name)))
        return false;
    std::unordered_set<std::string> paths;
    collect_paths(clause, paths);
    if (paths.empty())
        return false;
    std::unordered_set<std::string> params;
    for (auto& p : fn.params)
        params.insert(p.name);
    for (auto& path : paths) {
        std::string base = path.substr(0, path.find_first_of(".["));
        // Qualified variants contribute their type name (`Opcode.Close`), which
        // is not a value and therefore not a parameter obligation.
        if (types_.count(base))
            continue;
        if (!params.count(base))
            return false;
    }
    return true;
}

void Engine::remember_inferred_pre(const Function& fn, const Expr& clause) {
    auto& list = inferred_pres_[&fn];
    std::string key = expr_to_string(clause);
    for (auto& existing : list)
        if (existing.expr && expr_to_string(*existing.expr) == key)
            return;
    Contract inferred;
    inferred.kind = Contract::Kind::Pre;
    inferred.expr = clone_expr(clause);
    inferred.pos = clause.pos;
    list.push_back(std::move(inferred));
}

void Engine::verify_function(Function& fn) {
    if (fn.contracts.empty() && !fn.body)
        return;
    ensure_requirements(fn);
    analyze_function(fn, true);
}

} // namespace

void verify_program(Program& program) {
    program.errors.clear();
    Engine engine(program);
    engine.run();
    if (program.errors.empty())
        return;
    Error first = std::move(program.errors.front());
    for (size_t i = 1; i < program.errors.size(); i++)
        first.extra.push_back(std::make_shared<Error>(std::move(program.errors[i])));
    program.errors.clear();
    throw first;
}

} // namespace haze
