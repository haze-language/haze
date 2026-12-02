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
    if (a->kind == Type::Kind::Unknown || a->kind == Type::Kind::Record ||
        a->kind == Type::Kind::Sum)
        return a->name == b->name;
    return true;
}

bool is_int(const TypePtr& t) {
    return t && (t->kind == Type::Kind::I32 || t->kind == Type::Kind::I64);
}

bool is_managed(const TypePtr& t) {
    return t && (t->kind == Type::Kind::Ptr || t->kind == Type::Kind::List ||
                 t->kind == Type::Kind::Record || t->kind == Type::Kind::Sum);
}

std::string type_name(const TypePtr& t) {
    if (!t)
        return "?";
    switch (t->kind) {
    case Type::Kind::Void:
        return "void";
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
    case Type::Kind::Record:
    case Type::Kind::Sum:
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
    if (to->kind == Type::Kind::I64 && from->kind == Type::Kind::I32)
        return true;
    if (to->kind == Type::Kind::Unknown || from->kind == Type::Kind::Unknown)
        return true;
    return false;
}

} // namespace haze
