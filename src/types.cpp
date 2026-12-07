#include "haze.h"

#include <climits>
#include <unordered_map>

namespace haze {

namespace {
TypePtr make(Type::Kind k) {
    auto t = std::make_shared<Type>();
    t->kind = k;
    return t;
}
} // namespace

TypePtr t_void() {
    return make(Type::Kind::Void);
}
TypePtr t_i8() {
    return make(Type::Kind::I8);
}
TypePtr t_i16() {
    return make(Type::Kind::I16);
}
TypePtr t_i32() {
    return make(Type::Kind::I32);
}
TypePtr t_i64() {
    return make(Type::Kind::I64);
}
TypePtr t_u8() {
    return make(Type::Kind::U8);
}
TypePtr t_u16() {
    return make(Type::Kind::U16);
}
TypePtr t_u32() {
    return make(Type::Kind::U32);
}
TypePtr t_u64() {
    return make(Type::Kind::U64);
}
TypePtr t_f64() {
    return make(Type::Kind::F64);
}
TypePtr t_bool() {
    return make(Type::Kind::Bool);
}
TypePtr t_str() {
    return make(Type::Kind::Str);
}
TypePtr t_rune() {
    return make(Type::Kind::Rune);
}
TypePtr t_cstr() {
    return make(Type::Kind::CStr);
}
TypePtr t_ptr() {
    return make(Type::Kind::Ptr);
}
TypePtr t_bytes() {
    return make(Type::Kind::Bytes);
}

TypePtr t_cstr_error() {
    static TypePtr type = [] {
        auto t = make(Type::Kind::Enum);
        t->name = "CStrError";
        Variant null_pointer;
        null_pointer.name = "NullPointer";
        Variant invalid;
        invalid.name = "InvalidUtf8";
        t->variants.push_back(std::move(null_pointer));
        t->variants.push_back(std::move(invalid));
        return t;
    }();
    return type;
}

TypePtr t_utf8_error() {
    static TypePtr type = [] {
        auto t = make(Type::Kind::Enum);
        t->name = "Utf8Error";
        Variant invalid;
        invalid.name = "InvalidEncoding";
        Variant bounds;
        bounds.name = "OutOfBounds";
        t->variants.push_back(std::move(invalid));
        t->variants.push_back(std::move(bounds));
        return t;
    }();
    return type;
}

TypePtr t_list(TypePtr elem) {
    auto t = make(Type::Kind::List);
    t->elem = std::move(elem);
    return t;
}

TypePtr t_map(TypePtr key, TypePtr value) {
    auto t = make(Type::Kind::Map);
    t->key = std::move(key);
    t->value = std::move(value);
    return t;
}

TypePtr t_record(const std::string& name) {
    auto t = make(Type::Kind::Record);
    t->name = name;
    return t;
}

TypePtr t_extern_record(const std::string& name) {
    auto t = make(Type::Kind::ExternRecord);
    t->name = name;
    return t;
}

TypePtr t_sum(const std::string& name) {
    auto t = make(Type::Kind::Sum);
    t->name = name;
    return t;
}

TypePtr t_enum(const std::string& name) {
    auto t = make(Type::Kind::Enum);
    t->name = name;
    return t;
}

TypePtr t_option(TypePtr elem) {
    auto t = make(Type::Kind::Option);
    t->elem = std::move(elem);
    return t;
}

TypePtr t_result(TypePtr ok, TypePtr err) {
    auto t = make(Type::Kind::Result);
    t->elem = std::move(ok);
    t->err = std::move(err);
    return t;
}

TypePtr t_generic_ref(const std::string& name, std::vector<TypePtr> args) {
    auto t = make(Type::Kind::GenericRef);
    t->name = name;
    t->params = std::move(args);
    return t;
}

bool contains_type_param(const TypePtr& t) {
    if (!t)
        return false;
    switch (t->kind) {
    case Type::Kind::Param:
        return true;
    case Type::Kind::List:
    case Type::Kind::Option:
        return contains_type_param(t->elem);
    case Type::Kind::Map:
        return contains_type_param(t->key) || contains_type_param(t->value);
    case Type::Kind::Result:
        return contains_type_param(t->elem) || contains_type_param(t->err);
    case Type::Kind::GenericRef:
        for (auto& arg : t->params)
            if (contains_type_param(arg))
                return true;
        return false;
    case Type::Kind::Function:
        for (auto& param : t->params)
            if (contains_type_param(param))
                return true;
        return contains_type_param(t->ret);
    default:
        return false;
    }
}

namespace {

using GenericSubst = std::unordered_map<std::string, TypePtr>;

TypePtr substitute_generic_type(const TypePtr& t, const GenericSubst& subst,
                                std::unordered_map<std::string, TypePtr>& cache);

TypePtr instantiate_generic_impl(const TypePtr& tmpl, const std::vector<TypePtr>& args,
                                 std::unordered_map<std::string, TypePtr>& cache) {
    if (!tmpl || args.size() != tmpl->type_params.size())
        return tmpl;

    std::string key = tmpl->name + "<";
    for (size_t i = 0; i < args.size(); i++) {
        if (i)
            key += ",";
        key += type_name(args[i]);
    }
    key += ">";

    auto existing = cache.find(key);
    if (existing != cache.end())
        return existing->second;

    auto inst = make(tmpl->kind);
    inst->name = key;
    inst->base = tmpl;
    inst->params = args;
    inst->pub = tmpl->pub;
    inst->module = tmpl->module;
    inst->refinement = tmpl->refinement;
    inst->invariants = tmpl->invariants;
    inst->pos = tmpl->pos;
    cache[key] = inst;

    GenericSubst local;
    for (size_t i = 0; i < tmpl->type_params.size(); i++)
        local[tmpl->type_params[i]] = args[i];

    for (auto& f : tmpl->fields) {
        Field copy;
        copy.name = f.name;
        copy.pub = f.pub;
        copy.pos = f.pos;
        copy.type = substitute_generic_type(f.type, local, cache);
        inst->fields.push_back(std::move(copy));
    }
    for (auto& v : tmpl->variants) {
        Variant copy;
        copy.name = v.name;
        copy.pos = v.pos;
        for (auto& f : v.fields) {
            Field field;
            field.name = f.name;
            field.pub = f.pub;
            field.pos = f.pos;
            field.type = substitute_generic_type(f.type, local, cache);
            copy.fields.push_back(std::move(field));
        }
        inst->variants.push_back(std::move(copy));
    }
    return inst;
}

TypePtr substitute_generic_type(const TypePtr& t, const GenericSubst& subst,
                                std::unordered_map<std::string, TypePtr>& cache) {
    if (!t)
        return t;
    switch (t->kind) {
    case Type::Kind::Param: {
        auto it = subst.find(t->name);
        return it == subst.end() ? t : it->second;
    }
    case Type::Kind::List:
        return t_list(substitute_generic_type(t->elem, subst, cache));
    case Type::Kind::Map:
        return t_map(substitute_generic_type(t->key, subst, cache),
                     substitute_generic_type(t->value, subst, cache));
    case Type::Kind::Option:
        return t_option(substitute_generic_type(t->elem, subst, cache));
    case Type::Kind::Result:
        return t_result(substitute_generic_type(t->elem, subst, cache),
                        substitute_generic_type(t->err, subst, cache));
    case Type::Kind::Function: {
        std::vector<TypePtr> params;
        for (auto& p : t->params)
            params.push_back(substitute_generic_type(p, subst, cache));
        TypePtr ret = substitute_generic_type(t->ret, subst, cache);
        return t->c_abi ? t_cfunction(std::move(params), std::move(ret))
                        : t_function(std::move(params), std::move(ret));
    }
    case Type::Kind::GenericRef: {
        std::vector<TypePtr> args;
        for (auto& arg : t->params)
            args.push_back(substitute_generic_type(arg, subst, cache));
        if (t->base && !contains_type_param(t_generic_ref(t->name, args)))
            return instantiate_generic_impl(t->base, args, cache);
        auto ref = t_generic_ref(t->name, std::move(args));
        ref->base = t->base;
        return ref;
    }
    default:
        return t;
    }
}

} // namespace

TypePtr instantiate_generic_type(const TypePtr& tmpl, const std::vector<TypePtr>& args) {
    std::unordered_map<std::string, TypePtr> cache;
    return instantiate_generic_impl(tmpl, args, cache);
}

TypePtr t_function(std::vector<TypePtr> params, TypePtr ret) {
    auto t = make(Type::Kind::Function);
    t->params = std::move(params);
    t->ret = std::move(ret);
    return t;
}

TypePtr t_cfunction(std::vector<TypePtr> params, TypePtr ret) {
    auto t = t_function(std::move(params), std::move(ret));
    t->c_abi = true;
    return t;
}

TypePtr t_param(const std::string& name) {
    auto t = make(Type::Kind::Param);
    t->name = name;
    return t;
}

TypePtr t_unknown(const std::string& name) {
    auto t = make(Type::Kind::Unknown);
    t->name = name;
    return t;
}

TypePtr unrefined(const TypePtr& t) {
    if (!t)
        return t;
    if (t->refinement && t->base)
        return t->base;
    return t;
}

bool same_type(const TypePtr& a, const TypePtr& b) {
    if (!a || !b)
        return false;
    if (a->kind != b->kind)
        return false;
    if (a->kind == Type::Kind::List)
        return same_type(a->elem, b->elem);
    if (a->kind == Type::Kind::Map)
        return same_type(a->key, b->key) && same_type(a->value, b->value);
    if (a->kind == Type::Kind::Option)
        return same_type(a->elem, b->elem);
    if (a->kind == Type::Kind::Result)
        return same_type(a->elem, b->elem) && same_type(a->err, b->err);
    if (a->kind == Type::Kind::GenericRef) {
        if (a->name != b->name || a->params.size() != b->params.size())
            return false;
        for (size_t i = 0; i < a->params.size(); i++)
            if (!same_type(a->params[i], b->params[i]))
                return false;
        return true;
    }
    if (a->kind == Type::Kind::Function) {
        if (a->c_abi != b->c_abi)
            return false;
        if (!same_type(a->ret, b->ret) || a->params.size() != b->params.size())
            return false;
        for (size_t i = 0; i < a->params.size(); i++)
            if (!same_type(a->params[i], b->params[i]))
                return false;
        return true;
    }
    if (a->kind == Type::Kind::Unknown || a->kind == Type::Kind::Record ||
        a->kind == Type::Kind::ExternRecord || a->kind == Type::Kind::Sum ||
        a->kind == Type::Kind::Enum || a->kind == Type::Kind::Param)
        return a->name == b->name;
    if (a->kind == Type::Kind::Void || a->kind == Type::Kind::I8 || a->kind == Type::Kind::I16 ||
        a->kind == Type::Kind::I32 || a->kind == Type::Kind::I64 || a->kind == Type::Kind::U8 ||
        a->kind == Type::Kind::U16 || a->kind == Type::Kind::U32 || a->kind == Type::Kind::U64 ||
        a->kind == Type::Kind::F64 || a->kind == Type::Kind::Bool || a->kind == Type::Kind::Str ||
        a->kind == Type::Kind::Rune || a->kind == Type::Kind::CStr || a->kind == Type::Kind::Ptr ||
        a->kind == Type::Kind::Bytes)
        return a->name == b->name;
    return true;
}

bool is_int(const TypePtr& t) {
    return t &&
           (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16 || t->kind == Type::Kind::I32 ||
            t->kind == Type::Kind::I64 || t->kind == Type::Kind::U8 || t->kind == Type::Kind::U16 ||
            t->kind == Type::Kind::U32 || t->kind == Type::Kind::U64);
}

bool is_signed_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16 ||
                 t->kind == Type::Kind::I32 || t->kind == Type::Kind::I64);
}

bool is_unsigned_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::U8 || t->kind == Type::Kind::U16 ||
                 t->kind == Type::Kind::U32 || t->kind == Type::Kind::U64);
}

bool is_float(const TypePtr& t) {
    return t && t->kind == Type::Kind::F64;
}

bool is_rune(const TypePtr& t) {
    return t && t->kind == Type::Kind::Rune;
}

bool is_extern_record(const TypePtr& t) {
    return t && t->kind == Type::Kind::ExternRecord;
}

bool is_narrow_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16 ||
                 t->kind == Type::Kind::U8 || t->kind == Type::Kind::U16);
}

int int_rank(const TypePtr& t) {
    if (!t)
        return 0;
    switch (t->kind) {
    case Type::Kind::I8:
    case Type::Kind::U8:
        return 1;
    case Type::Kind::I16:
    case Type::Kind::U16:
        return 2;
    case Type::Kind::I32:
    case Type::Kind::U32:
        return 3;
    case Type::Kind::I64:
    case Type::Kind::U64:
        return 4;
    default:
        return 0;
    }
}

long long truncate_int(long long v, const TypePtr& t) {
    if (!t)
        return v;
    switch (t->kind) {
    case Type::Kind::I8:
        return static_cast<int8_t>(static_cast<unsigned char>(v));
    case Type::Kind::I16:
        return static_cast<int16_t>(static_cast<unsigned short>(v));
    case Type::Kind::I32:
        return static_cast<int32_t>(static_cast<unsigned int>(v));
    case Type::Kind::U8:
        return static_cast<unsigned char>(v);
    case Type::Kind::U16:
        return static_cast<unsigned short>(v);
    case Type::Kind::U32:
        return static_cast<unsigned int>(v);
    default:
        return v;
    }
}

bool int_constant_fits(long long v, const TypePtr& t) {
    if (!t)
        return false;
    switch (t->kind) {
    case Type::Kind::I8:
        return v >= -128 && v <= 127;
    case Type::Kind::I16:
        return v >= -32768 && v <= 32767;
    case Type::Kind::I32:
        return v >= INT32_MIN && v <= INT32_MAX;
    case Type::Kind::I64:
        return true;
    case Type::Kind::U8:
        return v >= 0 && v <= 255;
    case Type::Kind::U16:
        return v >= 0 && v <= 65535;
    case Type::Kind::U32:
        return v >= 0 && v <= static_cast<long long>(UINT32_MAX);
    case Type::Kind::U64:
        return v >= 0;
    default:
        return false;
    }
}

bool is_managed(const TypePtr& t) {
    return t && (t->kind == Type::Kind::Ptr || t->kind == Type::Kind::Str ||
                 t->kind == Type::Kind::List || t->kind == Type::Kind::Map ||
                 t->kind == Type::Kind::Bytes || t->kind == Type::Kind::Record ||
                 t->kind == Type::Kind::Sum || t->kind == Type::Kind::Option ||
                 t->kind == Type::Kind::Result ||
                 (t->kind == Type::Kind::Function && !t->c_abi));
}

std::string type_name(const TypePtr& t) {
    if (!t)
        return "?";
    switch (t->kind) {
    case Type::Kind::Void:
        return t->name.empty() ? "void" : t->name;
    case Type::Kind::I8:
        return t->name.empty() ? "i8" : t->name;
    case Type::Kind::I16:
        return t->name.empty() ? "i16" : t->name;
    case Type::Kind::I32:
        return t->name.empty() ? "i32" : t->name;
    case Type::Kind::I64:
        return t->name.empty() ? "i64" : t->name;
    case Type::Kind::U8:
        return t->name.empty() ? "u8" : t->name;
    case Type::Kind::U16:
        return t->name.empty() ? "u16" : t->name;
    case Type::Kind::U32:
        return t->name.empty() ? "u32" : t->name;
    case Type::Kind::U64:
        return t->name.empty() ? "u64" : t->name;
    case Type::Kind::F64:
        return t->name.empty() ? "f64" : t->name;
    case Type::Kind::Bool:
        return t->name.empty() ? "bool" : t->name;
    case Type::Kind::Str:
        return t->name.empty() ? "str" : t->name;
    case Type::Kind::Rune:
        return t->name.empty() ? "rune" : t->name;
    case Type::Kind::CStr:
        return t->name.empty() ? "cstr" : t->name;
    case Type::Kind::Ptr:
        return t->name.empty() ? "ptr" : t->name;
    case Type::Kind::Bytes:
        return t->name.empty() ? "bytes" : t->name;
    case Type::Kind::List:
        return "List[" + type_name(t->elem) + "]";
    case Type::Kind::Map:
        return "Map[" + type_name(t->key) + ", " + type_name(t->value) + "]";
    case Type::Kind::Option:
        return "Option[" + type_name(t->elem) + "]";
    case Type::Kind::Result:
        return "Result[" + type_name(t->elem) + ", " + type_name(t->err) + "]";
    case Type::Kind::GenericRef: {
        std::string s = t->name + "[";
        for (size_t i = 0; i < t->params.size(); i++) {
            if (i)
                s += ", ";
            s += type_name(t->params[i]);
        }
        s += "]";
        return s;
    }
    case Type::Kind::Function: {
        std::string s = t->c_abi ? "extern (C) fn(" : "fn(";
        for (size_t i = 0; i < t->params.size(); i++) {
            if (i)
                s += ", ";
            s += type_name(t->params[i]);
        }
        s += ") " + type_name(t->ret);
        return s;
    }
    case Type::Kind::Record:
    case Type::Kind::ExternRecord:
    case Type::Kind::Sum:
    case Type::Kind::Enum:
    case Type::Kind::Param:
        return t->name.empty() ? "?" : t->name;
    case Type::Kind::Unknown:
        return t->name.empty() ? "?" : t->name;
    }
    return "?";
}

std::string qbe_type(const TypePtr& t) {
    if (!t)
        return "w";
    switch (t->kind) {
    case Type::Kind::I64:
    case Type::Kind::U64:
    case Type::Kind::Str:
    case Type::Kind::CStr:
    case Type::Kind::Ptr:
    case Type::Kind::Bytes:
    case Type::Kind::List:
    case Type::Kind::Map:
    case Type::Kind::Record:
    case Type::Kind::ExternRecord:
    case Type::Kind::Sum:
    case Type::Kind::Option:
    case Type::Kind::Result:
    case Type::Kind::Function:
    case Type::Kind::Param:
        return "l";
    case Type::Kind::F64:
        return "d";
    default:
        return "w";
    }
}

bool assignable(const TypePtr& to, const TypePtr& from) {
    if (!to || !from)
        return false;
    if (same_type(to, from))
        return true;
    if (from->refinement) {
        TypePtr base = from->base;
        while (base) {
            if (same_type(to, base))
                return true;
            if (!base->refinement)
                break;
            base = base->base;
        }
        if (to->kind == from->kind && to->name.empty())
            return true;
    }
    if (is_int(to) && is_int(from) && int_rank(to) > int_rank(from))
        return is_signed_int(to) == is_signed_int(from);
    if (is_float(to) && is_float(from))
        return true;
    if (to->kind == Type::Kind::Option && from->kind == Type::Kind::Option)
        return same_type(to->elem, from->elem) || from->elem->kind == Type::Kind::Unknown ||
               to->elem->kind == Type::Kind::Unknown;
    if (to->kind == Type::Kind::Result && from->kind == Type::Kind::Result)
        return (same_type(to->elem, from->elem) || from->elem->kind == Type::Kind::Unknown ||
                to->elem->kind == Type::Kind::Unknown) &&
               (same_type(to->err, from->err) || from->err->kind == Type::Kind::Unknown ||
                to->err->kind == Type::Kind::Unknown);
    if ((to->kind == Type::Kind::Record || to->kind == Type::Kind::Sum ||
         to->kind == Type::Kind::Enum) &&
        to->kind == from->kind && to->base && from->base && to->base == from->base &&
        to->params.size() == from->params.size()) {
        for (size_t i = 0; i < to->params.size(); i++) {
            if (!assignable(to->params[i], from->params[i]) &&
                to->params[i]->kind != Type::Kind::Unknown &&
                from->params[i]->kind != Type::Kind::Unknown)
                return false;
        }
        return true;
    }
    if (to->kind == Type::Kind::Ptr && from->kind == Type::Kind::Function && from->c_abi)
        return true;
    if (to->kind == Type::Kind::Unknown || from->kind == Type::Kind::Unknown)
        return true;
    return false;
}

} // namespace haze
