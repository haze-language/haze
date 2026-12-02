#include "haze.h"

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
TypePtr t_bool() {
    return make(Type::Kind::Bool);
}
TypePtr t_str() {
    return make(Type::Kind::Str);
}
TypePtr t_ptr() {
    return make(Type::Kind::Ptr);
}

TypePtr t_list(TypePtr elem) {
    auto t = make(Type::Kind::List);
    t->elem = std::move(elem);
    return t;
}

TypePtr t_record(const std::string& name) {
    auto t = make(Type::Kind::Record);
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

TypePtr t_function(std::vector<TypePtr> params, TypePtr ret) {
    auto t = make(Type::Kind::Function);
    t->params = std::move(params);
    t->ret = std::move(ret);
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

bool same_type(const TypePtr& a, const TypePtr& b) {
    if (!a || !b)
        return false;
    if (a->kind != b->kind)
        return false;
    if (a->kind == Type::Kind::List)
        return same_type(a->elem, b->elem);
    if (a->kind == Type::Kind::Option)
        return same_type(a->elem, b->elem);
    if (a->kind == Type::Kind::Result)
        return same_type(a->elem, b->elem) && same_type(a->err, b->err);
    if (a->kind == Type::Kind::Function) {
        if (!same_type(a->ret, b->ret) || a->params.size() != b->params.size())
            return false;
        for (size_t i = 0; i < a->params.size(); i++)
            if (!same_type(a->params[i], b->params[i]))
                return false;
        return true;
    }
    if (a->kind == Type::Kind::Unknown || a->kind == Type::Kind::Record ||
        a->kind == Type::Kind::Sum || a->kind == Type::Kind::Enum ||
        a->kind == Type::Kind::Param)
        return a->name == b->name;
    return true;
}

bool is_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16 ||
                 t->kind == Type::Kind::I32 || t->kind == Type::Kind::I64);
}

bool is_narrow_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16);
}

int int_rank(const TypePtr& t) {
    if (!t)
        return 0;
    switch (t->kind) {
    case Type::Kind::I8:
        return 1;
    case Type::Kind::I16:
        return 2;
    case Type::Kind::I32:
        return 3;
    case Type::Kind::I64:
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
    default:
        return v;
    }
}

bool is_managed(const TypePtr& t) {
    return t && (t->kind == Type::Kind::Ptr || t->kind == Type::Kind::List ||
                 t->kind == Type::Kind::Record || t->kind == Type::Kind::Sum ||
                 t->kind == Type::Kind::Option || t->kind == Type::Kind::Result ||
                 t->kind == Type::Kind::Function);
}

std::string type_name(const TypePtr& t) {
    if (!t)
        return "?";
    switch (t->kind) {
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
    case Type::Kind::Bool:
        return "bool";
    case Type::Kind::Str:
        return "str";
    case Type::Kind::Ptr:
        return "ptr";
    case Type::Kind::List:
        return "list[" + type_name(t->elem) + "]";
    case Type::Kind::Option:
        return "Option[" + type_name(t->elem) + "]";
    case Type::Kind::Result:
        return "Result[" + type_name(t->elem) + ", " + type_name(t->err) + "]";
    case Type::Kind::Function: {
        std::string s = "fn(";
        for (size_t i = 0; i < t->params.size(); i++) {
            if (i)
                s += ", ";
            s += type_name(t->params[i]);
        }
        s += ") " + type_name(t->ret);
        return s;
    }
    case Type::Kind::Record:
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
    case Type::Kind::Str:
    case Type::Kind::Ptr:
    case Type::Kind::List:
    case Type::Kind::Record:
    case Type::Kind::Sum:
    case Type::Kind::Option:
    case Type::Kind::Result:
    case Type::Kind::Function:
    case Type::Kind::Param:
        return "l";
    default:
        return "w";
    }
}

bool assignable(const TypePtr& to, const TypePtr& from) {
    if (!to || !from)
        return false;
    if (same_type(to, from))
        return true;
    if (is_int(to) && is_int(from) && int_rank(to) > int_rank(from))
        return true;
    if (to->kind == Type::Kind::Option && from->kind == Type::Kind::Option)
        return same_type(to->elem, from->elem) || from->elem->kind == Type::Kind::Unknown ||
               to->elem->kind == Type::Kind::Unknown;
    if (to->kind == Type::Kind::Result && from->kind == Type::Kind::Result)
        return (same_type(to->elem, from->elem) ||
                from->elem->kind == Type::Kind::Unknown ||
                to->elem->kind == Type::Kind::Unknown) &&
               (same_type(to->err, from->err) || from->err->kind == Type::Kind::Unknown ||
                to->err->kind == Type::Kind::Unknown);
    if (to->kind == Type::Kind::Unknown || from->kind == Type::Kind::Unknown)
        return true;
    return false;
}

} // namespace haze
