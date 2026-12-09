#ifndef HAZE_SMT_H
#define HAZE_SMT_H

#include "haze.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace haze {

struct SmtAffine {
    long long offset = 0;
    long long denom = 1;
    std::vector<std::pair<std::string, long long>> terms;
};

class SmtProver {
public:
    enum class Result { Unsat, Sat, Refuted, Unknown };
    enum class Mode { Bitvector, Integer };

    explicit SmtProver(Mode mode = Mode::Bitvector);
    ~SmtProver();

    SmtProver(const SmtProver&) = delete;
    SmtProver& operator=(const SmtProver&) = delete;

    void declare_int(const std::string& key, int bits, bool is_signed);
    void declare_bool(const std::string& key);

    void assume_bounds(const std::string& key, long long lo, bool has_lo, long long hi,
                       bool has_hi);
    void assume_affine(const std::string& key, const SmtAffine& value);
    void assume_le(const std::string& key, const std::string& upper_key, long long offset);
    void assume_bool(const std::string& key, bool value);

    Result prove(const Expr& clause,
                 const std::function<const Function*(const std::string&)>& lookup,
                 const std::string& result_name = std::string(), const Expr* result_expr = nullptr,
                 const std::vector<std::pair<std::string, const Expr*>>* bindings = nullptr,
                 const std::vector<std::pair<const Expr*, bool>>* assumptions = nullptr);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace haze

#endif
