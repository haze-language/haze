#include "haze.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <utility>

namespace haze {

namespace {

constexpr size_t kObjectHeader = 8;
// Must match runtime/hazert.cpp's Mutator layout (enforced by static_asserts
// there).
constexpr size_t kMutatorBlockBase = 88;
constexpr size_t kMutatorLineBase = 96;
// reserved[0]: non-zero when the mutator's current block belongs to the old
// generation, in which case freshly allocated objects need the old bit.
constexpr size_t kMutatorOldBlock = 66;
constexpr uint32_t kHeaderOld = 0x80;

size_t slot_size(const TypePtr& t) {
    return (qbe_type(t) == "l" || qbe_type(t) == "d") ? 8 : 4;
}

// List elements are packed by storage width rather than by the width of the
// register-level value.  Bools live in registers as words (so conditions and
// calls stay cheap), but keeping one byte per element in a list quarters the
// memory traffic of the common "flag array" pattern without changing the
// language-level type.
bool byte_list_element(const TypePtr& t) {
    return t && t->kind == Type::Kind::Bool;
}

size_t list_element_size(const TypePtr& t) {
    return byte_list_element(t) ? 1 : slot_size(t);
}

size_t align_up(size_t n, size_t a) {
    return (n + a - 1) / a * a;
}

std::string double_literal(double value) {
    std::ostringstream ss;
    ss << std::setprecision(17) << value;
    std::string s = ss.str();
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
        s.find('E') == std::string::npos)
        s += ".0";
    return "d_" + s;
}

struct FieldLayout {
    size_t size = 0;
    std::vector<size_t> offsets;
};

FieldLayout layout_fields(const std::vector<Field>& fields, size_t start) {
    FieldLayout out;
    size_t at = start;
    for (auto& f : fields) {
        size_t sz = slot_size(f.type);
        at = align_up(at, sz);
        out.offsets.push_back(at);
        at += sz;
    }
    out.size = at;
    return out;
}

struct CLayout {
    size_t size = 0;
    size_t alignment = 1;
    std::vector<size_t> offsets;
};

size_t c_scalar_size(const TypePtr& t) {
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
    case Type::Kind::Bool:
        return 4;
    case Type::Kind::I64:
    case Type::Kind::U64:
    case Type::Kind::F64:
    case Type::Kind::Ptr:
    case Type::Kind::CStr:
        return 8;
    default:
        return 0;
    }
}

CLayout c_layout(const TypePtr& type) {
    CLayout out;
    size_t at = 0;
    for (auto& field : type->fields) {
        size_t sz = c_scalar_size(field.type);
        if (sz == 0)
            throw Error(field.pos, "unsupported extern field type");
        if (sz > out.alignment)
            out.alignment = sz;
        at = align_up(at, sz);
        out.offsets.push_back(at);
        at += sz;
    }
    out.size = align_up(at, out.alignment);
    return out;
}

size_t sum_payload_size(const TypePtr& t) {
    size_t size = 8;
    for (auto& v : t->variants) {
        FieldLayout lay = layout_fields(v.fields, 8);
        if (lay.size > size)
            size = lay.size;
    }
    return align_up(size, 8);
}

struct Value {
    TypePtr ty;
    std::string s;
    bool valid = false;
};

struct Local {
    TypePtr ty;
    std::string slot;
    int root_index = -1;
    bool str_builder = false;
    bool cached_value = false;
    Value cached;
};

struct LoopCtx {
    std::string break_label;
    std::string continue_label;
    size_t defer_depth = 0;
};

struct DeferEntry {
    Expr* expr = nullptr;
    Block* block = nullptr;
    std::string flag_slot;
    std::unordered_map<std::string, Local> locals;
};

struct BlockOut {
    std::string label;
    std::vector<std::string> lines;
    bool terminated = false;
};

class Gen {
public:
    Gen(Program& p, std::string source_name) : program_(p), source_name_(std::move(source_name)) {
        types_["Utf8Error"] = t_utf8_error();
        types_["CStrError"] = t_cstr_error();
        for (auto& t : program_.types) {
            types_[t->name] = t;
            if (t->kind == Type::Kind::Sum)
                for (auto& v : t->variants)
                    ctors_[v.name] = CtorInfo{t, &v};
        }
        for (auto& fn : program_.functions) {
            FuncSig sig;
            sig.ret = fn->ret;
            sig.is_extern = fn->is_extern;
            sig.c_abi = fn->c_abi || fn->is_extern;
            sig.extern_symbol = fn->extern_symbol;
            for (auto& p : fn->params)
                sig.params.push_back(p.type);
            sigs_[fn->name] = std::move(sig);
            functions_by_name_[fn->name] = fn.get();
            if (program_.profile && !fn->is_extern && fn->type_params.empty()) {
                prof_ids_[fn->name] = static_cast<int>(prof_names_.size());
                prof_names_.push_back(fn->name);
            }
        }
        for (auto& g : program_.globals)
            globals_[g.name] = &g;
    }

    std::string run() {
        emit_extern_types();
        for (auto& fn : program_.functions) {
            if (fn->is_extern || !fn->type_params.empty())
                continue;
            gen_function(*fn);
        }
        emit_type_init();

        std::ostringstream out;
        out << "# generated by haze from " << source_name_ << "\n\n";
        out << type_defs_.str();
        out << data_.str();
        out << funcs_.str();
        return out.str();
    }

private:
    struct CtorInfo {
        TypePtr sum;
        const Variant* variant;
    };

    Program& program_;
    std::string source_name_;
    SigMap sigs_;
    std::unordered_map<std::string, TypePtr> types_;
    std::unordered_map<std::string, CtorInfo> ctors_;
    std::unordered_map<std::string, Global*> globals_;
    std::unordered_map<std::string, Function*> functions_by_name_;
    std::vector<std::string> prof_names_;
    std::unordered_map<std::string, int> prof_ids_;
    int prof_id_ = -1;
    std::unordered_map<std::string, std::string> closure_syms_;
    std::unordered_map<std::string, std::string> enum_fmt_tables_;
    int fmt_table_counter_ = 0;
    std::ostringstream data_;
    std::ostringstream funcs_;
    std::ostringstream type_defs_;
    std::unordered_map<std::string, std::string> string_syms_;
    std::unordered_map<std::string, std::string> bytes_syms_;
    std::unordered_map<std::string, std::string> descriptor_syms_;
    std::unordered_map<std::string, std::string> type_id_syms_;
    std::string zero_byte_temp_;
    bool zero_byte_sym_ = false;
    // Set while emitting unrolled copies whose induction advance is applied
    // once in bulk after the copies.
    const Stmt* suppress_advance_stmt_ = nullptr;
    struct TypeInit {
        size_t total = 0;
        size_t count = 0;
        std::string offsets;
        std::string id_sym;
    };
    std::vector<TypeInit> type_inits_;
    std::string unit_success_sym_;
    int string_counter_ = 0;
    int bytes_counter_ = 0;
    int descriptor_counter_ = 0;
    int rootmap_counter_ = 0;

    Function* fn_ = nullptr;
    std::vector<BlockOut> blocks_;
    int cur_ = -1;
    int next_temp_ = 0;
    int next_slot_ = 0;
    int next_block_ = 0;
    std::vector<std::string> allocs_;
    std::vector<std::string> pre_entry_;
    std::vector<std::string> entry_;
    std::vector<std::unordered_map<std::string, Local>> scopes_;
    std::vector<std::vector<DeferEntry>> defer_scopes_;
    std::vector<size_t> lookup_floors_;
    std::vector<LoopCtx> loops_;
    bool has_root_frame_ = false;
    bool gc_poll_ = true;
    struct InlineFrame {
        std::string ret_label;
        std::string ret_slot;
        TypePtr ret_type;
    };
    std::vector<InlineFrame> inline_frames_;
    std::vector<std::string> inline_stack_;
    int inline_depth_ = 0;
    bool memoized_ = false;
    bool memo_store_ = true;
    std::string memo_sym_;
    std::string memo_param_slot_;
    std::string memo_key_slot_;
    std::string memo_val_slot_;
    TypePtr memo_param_type_;
    // 0 = being analyzed, 1 = may allocate, 2 = cannot allocate.  Keeping
    // callee summaries lets loops that only call pure scalar helpers skip the
    // safepoint check and lets the inliner see through small call chains.
    std::unordered_map<std::string, uint8_t> alloc_summary_;
    std::string root_frame_;
    std::string root_slots_;
    std::string temp_root_slots_;
    std::string rootmap_sym_;
    std::string rootoffs_sym_;
    std::string gc_pending_addr_;
    int root_count_ = 0;
    size_t root_alloc_index_ = 0;

    static constexpr int kTempRootSlots = 1024;
    int temp_root_high_ = 0;
    bool word_return_ = false;
    bool has_post_ = false;
    bool checking_post_ = false;
    std::unordered_map<std::string, std::string> post_slots_;

    struct RangeInfo {
        bool lower_known = false;
        long long lower = 0;
        bool upper_known = false;
        long long upper_coeff = 0;
        std::string upper_len_key;
        long long upper_offset = 0;
    };
    std::unordered_map<std::string, RangeInfo> var_ranges_;
    std::unordered_map<std::string, Value> index_cache_;

    // Loop-local cache of a list's base pointer, data pointer, and length.
    // Populated only for loops that cannot allocate, rebind a list, or declare
    // a new managed binding; in that case the list header is immutable for the
    // whole loop and reloading it on every iteration is pure overhead.
    struct ListMetaCacheEntry {
        Value base;
        Value data;
        Value len;
    };
    std::unordered_map<std::string, ListMetaCacheEntry> list_meta_cache_;
    // Precomputed element addresses for the fused while-loop fast path.
    // Keyed by the Index node itself so two lists indexed by the same value
    // cannot accidentally share a pointer.
    std::unordered_map<const Expr*, Value> index_addr_cache_;
    struct AffineInfo {
        TypePtr ty;
        std::string slot;
        long long step = 0;
    };

    std::unordered_map<const Expr*, AffineInfo> affine_cache_;

    /// Nested loops advance only the affine entries they introduced.
    std::vector<const Expr*> affine_entries_;

    std::vector<size_t> affine_marks_;
    std::unordered_set<const Expr*> bounds_prechecked_;
    std::unordered_set<const Stmt*> str_builder_decls_;

    std::string new_temp() {
        return "%t" + std::to_string(next_temp_++);
    }

    std::string new_label(const std::string& hint) {
        (void)hint;
        return "@bb" + std::to_string(next_block_++);
    }

    static std::string mangle(const std::string& name) {
        std::string out;
        for (char c : name) {
            unsigned char u = static_cast<unsigned char>(c);
            if (std::isalnum(u) || c == '_' || c == '.' || c == '$')
                out.push_back(c);
            else
                out += '_';
        }
        return out;
    }

    static std::string func_sym(const std::string& name) {
        return name == "main" ? "main" : "haze_" + mangle(name);
    }

    std::string extern_type_symbol(const TypePtr& type) {
        return "haze_c_" + mangle(type->name);
    }

    std::string signature_type(const TypePtr& type) {
        if (!type)
            return "l";
        if (type->kind == Type::Kind::ExternRecord)
            return ":" + extern_type_symbol(type);
        return qbe_type(type);
    }

    std::string c_field_type(const TypePtr& type) {
        switch (type->kind) {
        case Type::Kind::I8:
        case Type::Kind::U8:
            return "b";
        case Type::Kind::I16:
        case Type::Kind::U16:
            return "h";
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::Bool:
            return "w";
        case Type::Kind::I64:
        case Type::Kind::U64:
        case Type::Kind::F64:
        case Type::Kind::Ptr:
        case Type::Kind::CStr:
            return type->kind == Type::Kind::F64 ? "d" : "l";
        default:
            throw Error(Pos{}, "unsupported extern field type");
        }
    }

    std::string c_abi_type(const TypePtr& type) {
        if (!type || type->kind == Type::Kind::Void)
            return "";
        switch (type->kind) {
        case Type::Kind::I8:
            return "sb";
        case Type::Kind::U8:
            return "ub";
        case Type::Kind::I16:
            return "sh";
        case Type::Kind::U16:
            return "uh";
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::Bool:
            return "w";
        case Type::Kind::I64:
        case Type::Kind::U64:
        case Type::Kind::Ptr:
        case Type::Kind::CStr:
            return "l";
        case Type::Kind::F64:
            return "d";
        case Type::Kind::ExternRecord:
            return ":" + extern_type_symbol(type);
        default:
            return qbe_type(type);
        }
    }

    std::string c_load_insn(const TypePtr& type) {
        switch (type->kind) {
        case Type::Kind::I8:
            return "loadsb";
        case Type::Kind::U8:
            return "loadub";
        case Type::Kind::I16:
            return "loadsh";
        case Type::Kind::U16:
            return "loaduh";
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::Bool:
            return "loadw";
        case Type::Kind::F64:
            return "loadd";
        default:
            return "loadl";
        }
    }

    std::string c_store_insn(const TypePtr& type) {
        switch (type->kind) {
        case Type::Kind::I8:
        case Type::Kind::U8:
            return "storeb";
        case Type::Kind::I16:
        case Type::Kind::U16:
            return "storeh";
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::Bool:
            return "storew";
        case Type::Kind::F64:
            return "stored";
        default:
            return "storel";
        }
    }

    Value alloc_stack(size_t size) {
        std::string slot = new_temp();
        size_t aligned = align_up(size == 0 ? 1 : size, 16);
        allocs_.push_back(slot + " =l alloc16 " + std::to_string(aligned));
        return Value{t_ptr(), slot, true};
    }

    Value load_c_field(const Value& base, size_t offset, const TypePtr& type) {
        std::string addr = new_temp();
        emit(addr + " =l add " + base.s + ", " + std::to_string(offset));
        std::string value = new_temp();
        emit(value + " =" + qbe_type(type) + " " + c_load_insn(type) + " " + addr);
        return Value{type, value, true};
    }

    void store_c_field(const Value& base, size_t offset, Value value, const TypePtr& type) {
        std::string addr = new_temp();
        emit(addr + " =l add " + base.s + ", " + std::to_string(offset));
        emit(c_store_insn(type) + " " + value.s + ", " + addr);
    }

    Value copy_extern(Value source, const TypePtr& type) {
        CLayout layout = c_layout(type);
        Value dest = alloc_stack(layout.size);
        for (size_t i = 0; i < type->fields.size(); i++) {
            Value field = load_c_field(source, layout.offsets[i], type->fields[i].type);
            store_c_field(dest, layout.offsets[i], field, type->fields[i].type);
        }
        return dest;
    }

    void emit_extern_types() {
        for (auto& type : program_.types) {
            if (type->kind != Type::Kind::ExternRecord)
                continue;
            type_defs_ << "type :" << extern_type_symbol(type) << " = {";
            for (size_t i = 0; i < type->fields.size(); i++) {
                if (i)
                    type_defs_ << ",";
                type_defs_ << " " << c_field_type(type->fields[i].type);
            }
            type_defs_ << " }\n";
        }
        if (!type_defs_.str().empty())
            type_defs_ << "\n";
    }

    Value global_value(const Global& g) {
        const Expr& e = *g.expr;
        TypePtr ty = g.type ? g.type : e.ty;
        if (e.kind == Expr::Kind::Int) {
            std::string value =
                e.unsigned_literal ? std::to_string(e.uval) : std::to_string(e.ival);
            return Value{ty, value, true};
        }
        if (e.kind == Expr::Kind::Bool)
            return Value{ty, e.bval ? "1" : "0", true};
        if (e.kind == Expr::Kind::String)
            return Value{ty, "$" + intern_string(e.text), true};
        if (e.kind == Expr::Kind::Embed)
            return Value{ty,
                         "$" + (ty->kind == Type::Kind::Bytes ? intern_bytes(e.embedded)
                                                              : intern_string(e.embedded)),
                         true};
        if (e.kind == Expr::Kind::Unary && e.op == "-" && e.lhs && e.lhs->kind == Expr::Kind::Int)
            return Value{ty, std::to_string(-e.lhs->ival), true};
        throw Error(g.pos, "unsupported global initializer for '" + g.name + "'");
    }

    void scan_free_expr(const Expr& e, std::unordered_set<std::string> locals,
                        std::vector<Param>& captures, std::unordered_set<std::string>& seen) {
        auto add_var = [&](const std::string& name, Pos pos) {
            if (locals.count(name) || seen.count(name))
                return;
            Local* outer = lookup_local(name);
            if (!outer)
                return;
            seen.insert(name);
            Param p;
            p.name = name;
            p.type = outer->ty;
            p.pos = pos;
            captures.push_back(std::move(p));
        };

        switch (e.kind) {
        case Expr::Kind::Var:
            add_var(e.text, e.pos);
            break;
        case Expr::Kind::Unary:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            break;
        case Expr::Kind::Cast:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            break;
        case Expr::Kind::Is:
        case Expr::Kind::Try:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    scan_free_expr(*part.expr, locals, captures, seen);
            break;
        case Expr::Kind::Binary:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            if (e.rhs)
                scan_free_expr(*e.rhs, locals, captures, seen);
            break;
        case Expr::Kind::Call:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            for (auto& a : e.args)
                scan_free_expr(*a, locals, captures, seen);
            break;
        case Expr::Kind::If:
            if (e.cond)
                scan_free_expr(*e.cond, locals, captures, seen);
            if (e.then_e)
                scan_free_expr(*e.then_e, locals, captures, seen);
            if (e.else_e)
                scan_free_expr(*e.else_e, locals, captures, seen);
            break;
        case Expr::Kind::Match:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            for (auto& arm : e.arms) {
                auto arm_locals = locals;
                for (auto& b : arm.pat.binders)
                    if (b != "_")
                        arm_locals.insert(b);
                if (arm.body)
                    scan_free_expr(*arm.body, arm_locals, captures, seen);
            }
            break;
        case Expr::Kind::Block:
            if (e.block)
                scan_free_block(*e.block, locals, captures, seen);
            break;
        case Expr::Kind::List:
            for (auto& a : e.args)
                scan_free_expr(*a, locals, captures, seen);
            break;
        case Expr::Kind::RecordLit:
            for (auto& a : e.args)
                scan_free_expr(*a, locals, captures, seen);
            break;
        case Expr::Kind::Field:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            break;
        case Expr::Kind::Index:
            if (e.lhs)
                scan_free_expr(*e.lhs, locals, captures, seen);
            if (e.rhs)
                scan_free_expr(*e.rhs, locals, captures, seen);
            break;
        case Expr::Kind::Lambda: {
            auto inner = locals;
            for (auto& p : e.params)
                inner.insert(p.name);
            if (e.arrow)
                scan_free_expr(*e.arrow, inner, captures, seen);
            if (e.block)
                scan_free_block(*e.block, inner, captures, seen);
            break;
        }
        case Expr::Kind::Int:
        case Expr::Kind::Bool:
        case Expr::Kind::String:
        case Expr::Kind::Embed:
        case Expr::Kind::Assign:
            break;
        }
    }

    void collect_captures(Function& lambda) {
        std::unordered_set<std::string> locals;
        for (auto& p : lambda.params)
            locals.insert(p.name);
        std::vector<Param> captures;
        std::unordered_set<std::string> seen;
        if (lambda.arrow)
            scan_free_expr(*lambda.arrow, locals, captures, seen);
        if (lambda.body)
            scan_free_block(*lambda.body, locals, captures, seen);
        lambda.captures = std::move(captures);
    }

    void scan_free_block(const Block& b, std::unordered_set<std::string> locals,
                         std::vector<Param>& captures, std::unordered_set<std::string>& seen) {
        auto block_locals = locals;
        for (auto& s : b.stmts)
            if (s->kind == Stmt::Kind::Let || s->kind == Stmt::Kind::Var)
                block_locals.insert(s->name);
        for (auto& s : b.stmts) {
            if (s->expr)
                scan_free_expr(*s->expr, block_locals, captures, seen);
            if (s->rhs)
                scan_free_expr(*s->rhs, block_locals, captures, seen);
            if (s->cond)
                scan_free_expr(*s->cond, block_locals, captures, seen);
            if (s->lo)
                scan_free_expr(*s->lo, block_locals, captures, seen);
            if (s->hi)
                scan_free_expr(*s->hi, block_locals, captures, seen);
            if (s->block)
                scan_free_block(*s->block, block_locals, captures, seen);
        }
    }

    void gen_thunk(const std::string& name, const std::string& thunk) {
        auto it = sigs_.find(name);
        if (it == sigs_.end())
            throw Error(Pos{}, "unknown function '" + name + "'");
        const FuncSig& sig = it->second;
        std::ostringstream f;
        f << "function";
        if (sig.ret && sig.ret->kind != Type::Kind::Void)
            f << " " << qbe_type(sig.ret);
        f << " $" << thunk << "(l %env";
        for (size_t i = 0; i < sig.params.size(); i++)
            f << ", " << qbe_type(sig.params[i]) << " %p" << i;
        f << ") {\n@start\n\t";
        if (sig.ret && sig.ret->kind != Type::Kind::Void)
            f << "%r =" << qbe_type(sig.ret) << " ";
        f << "call $" << func_sym(name) << "(";
        for (size_t i = 0; i < sig.params.size(); i++) {
            if (i)
                f << ", ";
            f << qbe_type(sig.params[i]) << " %p" << i;
        }
        f << ")\n";
        if (sig.ret && sig.ret->kind != Type::Kind::Void)
            f << "\tret %r\n";
        else
            f << "\tret\n";
        f << "}\n\n";
        funcs_ << f.str();
    }

    std::string closure_for_function(const std::string& name) {
        auto existing = closure_syms_.find(name);
        if (existing != closure_syms_.end())
            return existing->second;
        std::string closure = "haze_closure_" + mangle(name);
        std::string thunk = "haze_thunk_" + mangle(name);
        data_ << "data $" << closure << " = { l 0, l $" << thunk << " }\n\n";
        gen_thunk(name, thunk);
        closure_syms_[name] = closure;
        return closure;
    }

    void emit(const std::string& line) {
        assert(cur_ >= 0);
        blocks_[cur_].lines.push_back(line);
    }

    void emit_entry(const std::string& line) {
        entry_.push_back(line);
    }

    bool terminated() const {
        return cur_ >= 0 && blocks_[cur_].terminated;
    }

    void start_block(const std::string& label) {
        if (cur_ >= 0 && !blocks_[cur_].terminated) {
            emit("jmp " + label);
            blocks_[cur_].terminated = true;
        }
        index_cache_.clear();
        BlockOut b;
        b.label = label;
        blocks_.push_back(std::move(b));
        cur_ = static_cast<int>(blocks_.size()) - 1;
    }

    void jump(const std::string& label) {
        emit("jmp " + label);
        blocks_[cur_].terminated = true;
    }

    void branch(const Value& cond, const std::string& t, const std::string& f) {
        emit("jnz " + cond.s + ", " + t + ", " + f);
        blocks_[cur_].terminated = true;
    }

    std::string alloc_slot(TypePtr ty) {
        std::string s = "%s" + std::to_string(next_slot_++);
        bool wide = qbe_type(ty) == "l" || qbe_type(ty) == "d";
        allocs_.push_back(s + " =l alloc" + (wide ? "8" : "4") + " " + (wide ? "8" : "4"));
        return s;
    }

    Value load_slot(const std::string& slot, TypePtr ty) {
        std::string t = new_temp();
        emit(t + " =" + qbe_type(ty) + " load" + load_suffix(ty) + " " + slot);
        return Value{ty, t, true};
    }

    static bool trace_slot(const TypePtr& type) {
        return is_managed(type) && type->kind != Type::Kind::Ptr;
    }

    std::vector<size_t> field_pointer_offsets(const std::vector<Field>& fields, size_t start) {
        FieldLayout lay = layout_fields(fields, start);
        std::vector<size_t> offsets;
        for (size_t i = 0; i < fields.size(); i++)
            if (trace_slot(fields[i].type))
                offsets.push_back(kObjectHeader + lay.offsets[i]);
        return offsets;
    }

    std::vector<size_t> sum_pointer_offsets(const TypePtr& sum) {
        std::vector<size_t> offsets;
        for (auto& variant : sum->variants) {
            for (auto offset : field_pointer_offsets(variant.fields, 8)) {
                if (std::find(offsets.begin(), offsets.end(), offset) == offsets.end())
                    offsets.push_back(offset);
            }
        }
        std::sort(offsets.begin(), offsets.end());
        return offsets;
    }

    std::string descriptor_symbol(const std::vector<size_t>& offsets) {
        std::string key;
        for (size_t offset : offsets)
            key += std::to_string(offset) + ",";
        auto existing = descriptor_syms_.find(key);
        if (existing != descriptor_syms_.end())
            return existing->second;
        std::string sym = "haze_offsets_" + std::to_string(descriptor_counter_++);
        data_ << "data $" << sym << " = { ";
        for (size_t i = 0; i < offsets.size(); i++) {
            if (i)
                data_ << ", ";
            data_ << "w " << offsets[i];
        }
        data_ << " }\n\n";
        descriptor_syms_[key] = sym;
        return sym;
    }

    // A stable type id is registered once at program start and then stored in
    // this global.  Inline allocation loads it instead of taking the runtime
    // type-table lock on every object.
    std::string type_id_symbol(size_t total, const std::vector<size_t>& offsets) {
        std::string key = std::to_string(total) + ":";
        for (size_t offset : offsets)
            key += std::to_string(offset) + ",";
        auto existing = type_id_syms_.find(key);
        if (existing != type_id_syms_.end())
            return existing->second;
        std::string offsets_sym = offsets.empty() ? std::string() : descriptor_symbol(offsets);
        std::string sym = "haze_typeid_" + std::to_string(type_inits_.size());
        data_ << "data $" << sym << " = { w 0 }\n\n";
        type_inits_.push_back(TypeInit{total, offsets.size(), offsets_sym, sym});
        type_id_syms_[key] = sym;
        return sym;
    }

    void emit_type_init() {
        std::ostringstream f;
        f << "export function w $haze_type_init() {\n@start\n";
        for (size_t i = 0; i < type_inits_.size(); i++) {
            const TypeInit& t = type_inits_[i];
            f << "\t%tid" << i << " =w call $haze_register_type(w " << t.total << ", w " << t.count
              << ", ";
            if (t.offsets.empty())
                f << "l 0";
            else
                f << "l $" << t.offsets;
            f << ")\n";
            f << "\tstorew %tid" << i << ", $" << t.id_sym << "\n";
        }
        f << "\tret 0\n}\n\n";
        funcs_ << f.str();
    }

    Value alloc_object(size_t payload, const std::vector<size_t>& pointer_offsets = {}) {
        size_t total = align_up(kObjectHeader + payload, 16);
        if (!program_.immix_real || total > 8192) {
            std::string t = new_temp();
            if (pointer_offsets.empty()) {
                emit(t + " =l call $haze_alloc_slow(w " + std::to_string(payload) + ", w 0)");
            } else {
                std::string sym = descriptor_symbol(pointer_offsets);
                emit(t + " =l call $haze_alloc_typed(w " + std::to_string(payload) + ", w " +
                     std::to_string(pointer_offsets.size()) + ", l $" + sym + ")");
            }
            return root_temp(Value{t_ptr(), t, true});
        }

        std::string id_sym = type_id_symbol(total, pointer_offsets);
        std::string slot = alloc_slot(t_ptr());
        std::string slow = new_label("alloc.slow");
        std::string bump = new_label("alloc.bump");
        std::string reg = new_label("alloc.reg");
        std::string call = new_label("alloc.call");
        std::string done = new_label("alloc.done");

        std::string m = new_temp();
        std::string nul = new_temp();
        emit(m + " =l loadl extern thread $haze_tls_mutator");
        emit(nul + " =l ceql " + m + ", 0");
        emit("jnz " + nul + ", " + slow + ", " + bump);
        blocks_[cur_].terminated = true;

        start_block(bump);
        std::string en = new_temp();
        std::string check = new_label("alloc.check");
        emit(en + " =w loadw $haze_gc_inline");
        emit("jnz " + en + ", " + check + ", " + slow);
        blocks_[cur_].terminated = true;

        start_block(check);
        std::string cur = new_temp();
        std::string limaddr = new_temp();
        std::string lim = new_temp();
        std::string nxt = new_temp();
        std::string gt = new_temp();
        emit(cur + " =l loadl " + m);
        emit(limaddr + " =l add " + m + ", 8");
        emit(lim + " =l loadl " + limaddr);
        emit(nxt + " =l add " + cur + ", " + std::to_string(total));
        emit(gt + " =w cugtl " + nxt + ", " + lim);
        std::string tid = new_temp();
        emit(tid + " =w loadw $" + id_sym);
        std::string ok = new_label("alloc.ok");
        emit("jnz " + gt + ", " + slow + ", " + ok);
        blocks_[cur_].terminated = true;

        start_block(ok);
        emit("storel " + nxt + ", " + m);
        std::string fl = new_temp();
        emit(fl + " =l add " + cur + ", 4");
        emit("storew " + tid + ", " + cur);
        std::string obaddr = new_temp();
        std::string ob = new_temp();
        std::string obf = new_temp();
        emit(obaddr + " =l add " + m + ", " + std::to_string(kMutatorOldBlock));
        emit(ob + " =w loadub " + obaddr);
        emit(obf + " =w shl " + ob + ", 15");
        emit("storew " + obf + ", " + fl);
        // Nursery blocks are bump allocated and never contain holes, and the
        // collector re-derives their line marks by tracing.  Only allocations
        // in old blocks have to mark lines eagerly.
        std::string mark_old = new_label("alloc.mark");
        std::string set_slot = new_label("alloc.slot");
        emit("jnz " + ob + ", " + mark_old + ", " + set_slot);
        blocks_[cur_].terminated = true;
        start_block(mark_old);
        // Mark every line the object may intersect.  The start offset is not
        // line-aligned, so the range is conservative by at most one line.
        std::string bbaddr = new_temp();
        std::string bb = new_temp();
        std::string lbaddr = new_temp();
        std::string lb = new_temp();
        std::string off = new_temp();
        std::string ep = new_temp();
        std::string first = new_temp();
        std::string lastoff = new_temp();
        std::string last = new_temp();
        emit(bbaddr + " =l add " + m + ", " + std::to_string(kMutatorBlockBase));
        emit(bb + " =l loadl " + bbaddr);
        emit(lbaddr + " =l add " + m + ", " + std::to_string(kMutatorLineBase));
        emit(lb + " =l loadl " + lbaddr);
        emit(off + " =l sub " + cur + ", " + bb);
        emit(ep + " =w loadub $haze_epoch");
        emit(first + " =l shr " + off + ", 7");
        emit(lastoff + " =l add " + off + ", " + std::to_string(total - 1));
        emit(last + " =l shr " + lastoff + ", 7");
        if (total <= 128) {
            std::string a1 = new_temp();
            std::string a2 = new_temp();
            emit(a1 + " =l add " + lb + ", " + first);
            emit(a2 + " =l add " + lb + ", " + last);
            emit("storeb " + ep + ", " + a1);
            emit("storeb " + ep + ", " + a2);
        } else {
            std::string counter = alloc_slot(t_i64());
            std::string cond = new_label("line.cond");
            std::string body = new_label("line.body");
            std::string end = new_label("line.done");
            emit("storel " + first + ", " + counter);
            jump(cond);
            start_block(cond);
            std::string i = new_temp();
            std::string over = new_temp();
            emit(i + " =l loadl " + counter);
            emit(over + " =w cugtl " + i + ", " + last);
            emit("jnz " + over + ", " + end + ", " + body);
            blocks_[cur_].terminated = true;
            start_block(body);
            std::string a = new_temp();
            std::string next = new_temp();
            emit(a + " =l add " + lb + ", " + i);
            emit("storeb " + ep + ", " + a);
            emit(next + " =l add " + i + ", 1");
            emit("storel " + next + ", " + counter);
            jump(cond);
            start_block(end);
        }
        start_block(set_slot);
        emit("storel " + cur + ", " + slot);
        jump(done);

        start_block(slow);
        std::string tid2 = new_temp();
        std::string z = new_temp();
        emit(tid2 + " =w loadw $" + id_sym);
        emit(z + " =w ceqw " + tid2 + ", 0");
        emit("jnz " + z + ", " + reg + ", " + call);
        blocks_[cur_].terminated = true;

        start_block(call);
        std::string p2 = new_temp();
        emit(p2 + " =l call $haze_alloc_slow(w " + std::to_string(payload) + ", w " + tid2 + ")");
        emit("storel " + p2 + ", " + slot);
        jump(done);

        start_block(reg);
        std::string nid = new_temp();
        std::string p3 = new_temp();
        std::string regline = nid + " =w call $haze_register_type(w " + std::to_string(total) +
                              ", w " + std::to_string(pointer_offsets.size()) + ", ";
        if (pointer_offsets.empty())
            regline += "l 0)";
        else
            regline += "l $" + descriptor_symbol(pointer_offsets) + ")";
        emit(regline);
        emit("storew " + nid + ", $" + id_sym);
        emit(p3 + " =l call $haze_alloc_slow(w " + std::to_string(payload) + ", w " + nid + ")");
        emit("storel " + p3 + ", " + slot);
        jump(done);

        start_block(done);
        std::string res = new_temp();
        emit(res + " =l loadl " + slot);
        return root_temp(Value{t_ptr(), res, true});
    }

    void store_at(const Value& base, size_t offset, Value v, const TypePtr& ty) {
        v = coerce(std::move(v), ty);
        std::string addr = new_temp();
        emit(addr + " =l add " + base.s + ", " + std::to_string(offset));
        emit("store" + store_suffix(ty) + " " + v.s + ", " + addr);
    }

    Value load_at(const Value& base, size_t offset, const TypePtr& ty) {
        std::string addr = new_temp();
        emit(addr + " =l add " + base.s + ", " + std::to_string(offset));
        std::string t = new_temp();
        emit(t + " =" + qbe_type(ty) + " load" + load_suffix(ty) + " " + addr);
        return Value{ty, t, true};
    }

    // Mark a freshly allocated list as pointer-scanned and record that its
    // elements are pointer sized.
    void mark_list_scan(const Value& obj) {
        std::string faddr = new_temp();
        emit(faddr + " =l add " + obj.s + ", 5");
        std::string f = new_temp();
        emit(f + " =w loadub " + faddr);
        std::string f2 = new_temp();
        emit(f2 + " =w or " + f + ", " + std::to_string(1u << 3));
        emit("storeb " + f2 + ", " + faddr);
        std::string aaddr = new_temp();
        emit(aaddr + " =l add " + obj.s + ", 6");
        emit("storeb 8, " + aaddr);
    }

    // Sum variants share a payload; clear slots a different variant could
    // leave uninitialized, since the collector traces the union.
    void zero_object_payload(const Value& obj, size_t payload) {
        for (size_t off = 0; off + 8 <= payload; off += 8) {
            std::string addr = new_temp();
            emit(addr + " =l add " + obj.s + ", " + std::to_string(kObjectHeader + off));
            emit("storel 0, " + addr);
        }
    }

    // Managed stores test the owner's old-generation bit inline and only call
    // the runtime barrier for old owners, which is the uncommon case.
    void emit_store_with_barrier(const Value& owner, const std::string& addr,
                                 const std::string& value, const std::string& store) {
        std::string fast = new_label("wb.fast");
        std::string slow = new_label("wb.slow");
        std::string done = new_label("wb.done");
        std::string faddr = new_temp();
        emit(faddr + " =l add " + owner.s + ", 5");
        std::string f = new_temp();
        emit(f + " =w loadub " + faddr);
        std::string oldbit = new_temp();
        emit(oldbit + " =w and " + f + ", " + std::to_string(kHeaderOld));
        emit("jnz " + oldbit + ", " + slow + ", " + fast);
        blocks_[cur_].terminated = true;
        start_block(slow);
        emit("call $haze_wb(l " + owner.s + ", l " + addr + ", l " + value + ")");
        jump(done);
        start_block(fast);
        emit(store + " " + value + ", " + addr);
        start_block(done);
    }

    Value coerce(Value v, TypePtr to) {
        if (!v.valid || !to || same_type(v.ty, to))
            return v;
        if (is_int(v.ty) && is_int(to)) {
            if ((to->kind == Type::Kind::I64 || to->kind == Type::Kind::U64) &&
                int_rank(v.ty) < 4) {
                std::string t = new_temp();
                emit(t + " =l " + (is_signed_int(v.ty) ? "extsw " : "extuw ") + v.s);
                return Value{to, t, true};
            }
            return Value{to, v.s, true};
        }
        if (assignable(to, v.ty))
            return Value{to, v.s, true};
        return v;
    }

    std::string store_suffix(TypePtr ty) {
        std::string q = qbe_type(ty);
        return q == "l" ? "l" : (q == "d" ? "d" : "w");
    }

    std::string load_suffix(TypePtr ty) {
        return store_suffix(ty);
    }

    std::string list_store_suffix(const TypePtr& elem) {
        return byte_list_element(elem) ? "b" : store_suffix(elem);
    }

    Value load_list_element(const std::string& addr, const TypePtr& elem) {
        std::string t = new_temp();
        if (byte_list_element(elem))
            emit(t + " =w loadub " + addr);
        else
            emit(t + " =" + qbe_type(elem) + " load" + load_suffix(elem) + " " + addr);
        return Value{elem, t, true};
    }

    void store_local(const Local& l, Value v) {
        v = coerce(v, l.ty);
        if (l.ty && l.ty->kind == Type::Kind::ExternRecord && v.valid)
            v = copy_extern(v, l.ty);
        emit("store" + store_suffix(l.ty) + " " + v.s + ", " + l.slot);
        if (l.root_index >= 0)
            store_root(root_slots_, l.root_index, v);
    }

    void store_root(const std::string& base, int index, const Value& v) {
        std::string addr = new_temp();
        emit(addr + " =l add " + base + ", " + std::to_string(index * 8));
        emit("storel " + v.s + ", " + addr);
    }

    int root_slot_count() const {
        return root_count_ + temp_root_high_;
    }

    // Keep a freshly produced heap value reachable from the shadow stack.  The
    // collector can run inside any allocation, so a managed temporary that is
    // not stored into a rooted local yet must have a root of its own.
    Value root_temp(Value v) {
        if (!has_root_frame_ || !v.valid || !v.ty || !is_managed(v.ty) || qbe_type(v.ty) != "l")
            return v;
        if (temp_root_high_ >= kTempRootSlots)
            throw Error(fn_->pos, "function has too many managed temporaries");
        int index = temp_root_high_++;
        store_root(temp_root_slots_, index, v);
        return v;
    }

    Local* lookup_local(const std::string& name) {
        for (size_t i = scopes_.size(); i-- > 0;) {
            if (!lookup_floors_.empty() && i < lookup_floors_.back())
                break;
            auto f = scopes_[i].find(name);
            if (f != scopes_[i].end())
                return &f->second;
        }
        return nullptr;
    }

    void push_scope() {
        scopes_.emplace_back();
        defer_scopes_.emplace_back();
    }
    void pop_scope() {
        scopes_.pop_back();
        defer_scopes_.pop_back();
    }

    Local& declare_local(const std::string& name, TypePtr ty, Value init) {
        Local l;
        l.ty = ty;
        l.slot = alloc_slot(ty);
        if (is_managed(ty))
            l.root_index = root_count_++;
        scopes_.back()[name] = l;
        store_local(scopes_.back()[name], std::move(init));
        return scopes_.back()[name];
    }

    // A shared zero byte kept in a register.  QBE rematerializes an immediate
    // zero before every store, but a value loaded from a global stays in a
    // register across loops, so clearing flag arrays costs one instruction per
    // element instead of two.
    std::string zero_byte_temp() {
        if (zero_byte_temp_.empty()) {
            if (!zero_byte_sym_) {
                zero_byte_sym_ = true;
                data_ << "data $haze_zero_byte = { b 0 }\n\n";
            }
            zero_byte_temp_ = new_temp();
            pre_entry_.push_back(zero_byte_temp_ + " =w loadub $haze_zero_byte");
        }
        return zero_byte_temp_;
    }

    std::string intern_string(const std::string& s) {
        auto it = string_syms_.find(s);
        if (it != string_syms_.end())
            return it->second;
        std::string sym = "haze_str_" + std::to_string(string_counter_++);
        data_ << "data $" << sym << " = { l 0, l " << s.size() << ", b";
        if (s.empty()) {
            data_ << " 0";
        } else {
            for (unsigned char c : s)
                data_ << " " << static_cast<unsigned>(c);
            data_ << " 0";
        }
        data_ << " }\n\n";
        string_syms_[s] = sym;
        return sym;
    }

    std::string intern_bytes(const std::string& s) {
        auto it = bytes_syms_.find(s);
        if (it != bytes_syms_.end())
            return it->second;
        std::string sym = "haze_bytes_" + std::to_string(bytes_counter_++);
        data_ << "data $" << sym << " = { l 0, l " << s.size() << ", l " << s.size();
        for (unsigned char c : s)
            data_ << ", b " << static_cast<unsigned>(c);
        data_ << " }\n\n";
        bytes_syms_[s] = sym;
        return sym;
    }

    void panic_block(const std::string& message) {
        std::string sym = intern_string(message);
        emit("call $haze_panic_str(l $" + sym + ")");
        emit("hlt");
        blocks_[cur_].terminated = true;
    }

    // Emit an abort when `cond` is false. Contracts are compile-time proofs by
    // default; only clauses marked `runtime` reach codegen and are checked
    // here. `-release` removes these runtime checks.
    void guard_runtime_contract(Expr& cond, const char* kind, const Pos& pos) {
        std::string ok = new_label("contract.ok");
        std::string fail = new_label("contract.fail");
        Value c = gen_expr(cond);
        branch(c, ok, fail);
        start_block(fail);
        std::string message = std::string(kind) + " failed (" + source_name_ + ":" +
                              std::to_string(pos.line) + ")";
        panic_block(message);
        start_block(ok);
    }

    // Preconditions are proven at compile time by the verifier; only clauses
    // prefixed with `runtime` are checked here.
    void gen_pre_checks() {
        if (program_.release)
            return;
        for (auto& c : fn_->contracts) {
            if (!c.runtime || c.kind != Contract::Kind::Pre || !c.expr)
                continue;
            guard_runtime_contract(*c.expr, "precondition", c.expr->pos);
        }
    }

    // Postconditions are proven at compile time by the verifier; only clauses
    // prefixed with `runtime` are checked here.
    void gen_post_checks(Value v) {
        if (program_.release)
            return;
        bool any = false;
        for (auto& c : fn_->contracts)
            if (c.runtime && c.kind == Contract::Kind::Post && c.expr)
                any = true;
        if (!any)
            return;
        for (auto& entry : post_slots_)
            emit("store" + store_suffix(fn_->ret) + " " + v.s + ", " + entry.second);
        for (auto& c : fn_->contracts) {
            if (!c.runtime || c.kind != Contract::Kind::Post || !c.expr)
                continue;
            guard_runtime_contract(*c.expr, "postcondition", c.expr->pos);
        }
    }


    std::unordered_map<std::string, Local> capture_visible_locals() {
        std::unordered_map<std::string, Local> captured;
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope)
            for (auto& entry : *scope)
                captured.emplace(entry.first, entry.second);
        return captured;
    }

    std::string alloc_defer_flag() {
        std::string slot = alloc_slot(t_bool());
        entry_.push_back("storew 0, " + slot);
        return slot;
    }

    void emit_defer_entry(const DeferEntry& defer) {
        std::string run = new_label("defer.run");
        std::string skip = new_label("defer.skip");
        branch(load_slot(defer.flag_slot, t_bool()), run, skip);

        start_block(run);
        emit("storew 0, " + defer.flag_slot);
        scopes_.push_back(defer.locals);
        defer_scopes_.emplace_back();
        lookup_floors_.push_back(scopes_.size() - 1);
        if (defer.expr)
            gen_expr(*defer.expr);
        else if (defer.block)
            gen_block_stmt(*defer.block);
        lookup_floors_.pop_back();
        defer_scopes_.pop_back();
        scopes_.pop_back();
        if (!terminated())
            jump(skip);

        start_block(skip);
    }

    void emit_defers_down_to(size_t from_depth) {
        if (defer_scopes_.empty() || from_depth >= defer_scopes_.size())
            return;
        for (size_t depth = defer_scopes_.size(); depth-- > from_depth;) {
            std::vector<DeferEntry> entries = defer_scopes_[depth];
            for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
                if (terminated())
                    return;
                emit_defer_entry(*it);
            }
        }
    }

    Value memo_bits(Value v) {
        if (v.ty && qbe_type(v.ty) == "l")
            return v;
        std::string t = new_temp();
        emit(t + " =l extuw " + v.s);
        return Value{t_i64(), t, true};
    }

    void emit_memo_store(const Value& v) {
        Value bits = memo_bits(v);
        Value key = load_slot(memo_key_slot_, t_i64());
        std::string addr = new_temp();
        emit(addr + " =l copy $" + memo_sym_);
        emit("call $haze_memo_put(l " + addr + ", l " + key.s + ", l " + bits.s + ")");
    }

    void emit_ret(Value v, bool has_value) {
        if (!inline_frames_.empty()) {
            InlineFrame& frame = inline_frames_.back();
            if (has_value && !frame.ret_slot.empty())
                emit("store" + store_suffix(frame.ret_type) + " " + v.s + ", " + frame.ret_slot);
            jump(frame.ret_label);
            return;
        }
        if (!checking_post_) {
            emit_defers_down_to(0);
            if (terminated())
                return;
        }
        if (has_value && has_post_ && !checking_post_) {
            checking_post_ = true;
            gen_post_checks(v);
            checking_post_ = false;
        }
        if (memoized_ && memo_store_ && has_value)
            emit_memo_store(v);
        if (has_root_frame_)
            emit("call $haze_root_leave(l " + root_frame_ + ")");
        if (program_.profile && inline_frames_.empty() && prof_id_ >= 0)
            emit("call $haze_prof_leave(w " + std::to_string(prof_id_) + ")");
        if (has_value)
            emit("ret " + v.s);
        else
            emit("ret");
        blocks_[cur_].terminated = true;
    }

    void emit_ret_void() {
        if (word_return_)
            emit_ret(Value{t_i32(), "0", true}, true);
        else
            emit_ret(Value{}, false);
    }

    bool function_may_allocate(const Function& f) {
        auto it = alloc_summary_.find(f.name);
        if (it != alloc_summary_.end())
            return it->second != 2;
        alloc_summary_[f.name] = 0;
        bool alloc = f.is_extern || !f.type_params.empty();
        if (!alloc && !f.contracts.empty())
            alloc = true;
        if (!alloc && f.arrow)
            alloc = expr_may_alloc(*f.arrow, f.name);
        if (!alloc && f.body)
            alloc = block_may_alloc(*f.body, f.name);
        alloc_summary_[f.name] = alloc ? 1 : 2;
        return alloc;
    }

    bool expr_may_alloc(const Expr& e, const std::string& self) {
        switch (e.kind) {
        case Expr::Kind::List:
        case Expr::Kind::RecordLit:
        case Expr::Kind::Lambda:
        case Expr::Kind::Interp:
            return true;
        case Expr::Kind::Binary:
            // String/byte concatenation calls into the runtime allocator even
            // though the result type itself is not a GC-managed type.
            if (e.op == "+" && e.ty &&
                (e.ty->kind == Type::Kind::Str || e.ty->kind == Type::Kind::Bytes))
                return true;
            break;
        case Expr::Kind::Var:
            if (e.ctor_type)
                return true;
            if (e.text == "None" && !ctors_.count("None"))
                return true;
            break;
        case Expr::Kind::Call:
            if (!e.lhs || e.lhs->kind != Expr::Kind::Var)
                return true;
            if (e.lhs->text != self) {
                auto callee = functions_by_name_.find(e.lhs->text);
                if (callee == functions_by_name_.end() || function_may_allocate(*callee->second))
                    return true;
            }
            break;
        default:
            break;
        }
        if (e.lhs && expr_may_alloc(*e.lhs, self))
            return true;
        if (e.rhs && expr_may_alloc(*e.rhs, self))
            return true;
        if (e.cond && expr_may_alloc(*e.cond, self))
            return true;
        if (e.then_e && expr_may_alloc(*e.then_e, self))
            return true;
        if (e.else_e && expr_may_alloc(*e.else_e, self))
            return true;
        for (auto& a : e.args)
            if (a && expr_may_alloc(*a, self))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_may_alloc(*arm.body, self))
                return true;
        if (e.block && block_may_alloc(*e.block, self))
            return true;
        return false;
    }

    bool block_may_alloc(const Block& b, const std::string& self) {
        for (auto& s : b.stmts) {
            if (s->expr && expr_may_alloc(*s->expr, self))
                return true;
            if (s->rhs && expr_may_alloc(*s->rhs, self))
                return true;
            if (s->cond && expr_may_alloc(*s->cond, self))
                return true;
            if (s->lo && expr_may_alloc(*s->lo, self))
                return true;
            if (s->hi && expr_may_alloc(*s->hi, self))
                return true;
            if (s->block && block_may_alloc(*s->block, self))
                return true;
        }
        return false;
    }

    struct StrBuilderState {
        bool append = false;
        bool unsafe = false;
    };

    using StrBuilderEnv = std::vector<std::unordered_map<std::string, const Stmt*>>;
    using StrBuilderStates = std::unordered_map<const Stmt*, StrBuilderState>;

    static bool is_str_var_decl(const Stmt& s) {
        if (s.kind != Stmt::Kind::Var)
            return false;
        TypePtr t = s.decl_type ? s.decl_type : (s.expr ? s.expr->ty : nullptr);
        return t && t->kind == Type::Kind::Str;
    }

    static const Stmt* str_builder_lookup(const StrBuilderEnv& env, const std::string& name) {
        for (auto it = env.rbegin(); it != env.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end())
                return found->second;
        }
        return nullptr;
    }

    void scan_str_builder_expr(const Expr& e, StrBuilderEnv& env, StrBuilderStates& states,
                               bool escaping, bool force_escape = false) {
        bool escape = escaping || force_escape;
        switch (e.kind) {
        case Expr::Kind::Var: {
            const Stmt* decl = str_builder_lookup(env, e.text);
            auto it = states.find(decl);
            if (it != states.end() && escape)
                it->second.unsafe = true;
            break;
        }
        case Expr::Kind::Unary:
        case Expr::Kind::Field:
        case Expr::Kind::Index:
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, force_escape, force_escape);
            if (e.rhs)
                scan_str_builder_expr(*e.rhs, env, states, false, force_escape);
            break;
        case Expr::Kind::Binary:
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, false, force_escape);
            if (e.rhs)
                scan_str_builder_expr(*e.rhs, env, states, false, force_escape);
            break;
        case Expr::Kind::Call: {
            bool pure_builtin = e.lhs && e.lhs->kind == Expr::Kind::Var && e.lhs->text == "print";
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, false, force_escape);
            for (auto& arg : e.args)
                if (arg)
                    scan_str_builder_expr(*arg, env, states, !pure_builtin, force_escape);
            break;
        }
        case Expr::Kind::If:
            if (e.cond)
                scan_str_builder_expr(*e.cond, env, states, false, force_escape);
            if (e.then_e)
                scan_str_builder_expr(*e.then_e, env, states, escaping, force_escape);
            if (e.else_e)
                scan_str_builder_expr(*e.else_e, env, states, escaping, force_escape);
            break;
        case Expr::Kind::Match:
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, false, force_escape);
            for (auto& arm : e.arms) {
                env.emplace_back();
                for (auto& binder : arm.pat.binders)
                    env.back()[binder] = nullptr;
                if (arm.body)
                    scan_str_builder_expr(*arm.body, env, states, escaping, force_escape);
                env.pop_back();
            }
            break;
        case Expr::Kind::Block:
            if (e.block)
                scan_str_builder_block(*e.block, env, states, escaping, force_escape);
            break;
        case Expr::Kind::List:
        case Expr::Kind::RecordLit:
            for (auto& arg : e.args)
                if (arg)
                    scan_str_builder_expr(*arg, env, states, true, force_escape);
            break;
        case Expr::Kind::Lambda:
            env.emplace_back();
            for (auto& param : e.params)
                env.back()[param.name] = nullptr;
            if (e.block)
                scan_str_builder_block(*e.block, env, states, false, true);
            if (e.arrow)
                scan_str_builder_expr(*e.arrow, env, states, false, true);
            env.pop_back();
            break;
        case Expr::Kind::Cast:
        case Expr::Kind::Try:
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, e.kind == Expr::Kind::Try || escaping,
                                      force_escape);
            break;
        case Expr::Kind::Is:
            if (e.lhs)
                scan_str_builder_expr(*e.lhs, env, states, false, force_escape);
            break;
        case Expr::Kind::Interp:
            for (auto& part : e.interp)
                if (part.expr)
                    scan_str_builder_expr(*part.expr, env, states, false, force_escape);
            break;
        default:
            break;
        }
    }

    void scan_str_builder_stmt(const Stmt& s, StrBuilderEnv& env, StrBuilderStates& states,
                               bool tail_escape, bool force_escape = false) {
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var:
            if (s.expr)
                scan_str_builder_expr(*s.expr, env, states, true, force_escape);
            if (is_str_var_decl(s)) {
                states.try_emplace(&s);
                env.back()[s.name] = &s;
            } else {
                env.back()[s.name] = nullptr;
            }
            break;
        case Stmt::Kind::Assign: {
            bool append = s.op == "+=";
            if (s.rhs)
                scan_str_builder_expr(*s.rhs, env, states, !append, force_escape);
            if (!s.expr)
                break;
            if (s.expr->kind == Expr::Kind::Var) {
                const Stmt* decl = str_builder_lookup(env, s.expr->text);
                auto it = states.find(decl);
                if (append && it != states.end())
                    it->second.append = true;
            } else {
                scan_str_builder_expr(*s.expr, env, states, false, force_escape);
            }
            break;
        }
        case Stmt::Kind::Return:
        case Stmt::Kind::Assert:
        case Stmt::Kind::Expr:
            if (s.expr)
                scan_str_builder_expr(*s.expr, env, states,
                                      s.kind == Stmt::Kind::Expr ? tail_escape : false,
                                      force_escape);
            break;
        case Stmt::Kind::ForRange:
            if (s.lo)
                scan_str_builder_expr(*s.lo, env, states, false, force_escape);
            if (s.hi)
                scan_str_builder_expr(*s.hi, env, states, false, force_escape);
            for (auto& inv : s.invariants)
                scan_str_builder_expr(*inv, env, states, false, force_escape);
            env.emplace_back();
            env.back()[s.name] = nullptr;
            if (s.block)
                scan_str_builder_block(*s.block, env, states, false, force_escape);
            env.pop_back();
            break;
        case Stmt::Kind::ForIn:
            if (s.expr)
                scan_str_builder_expr(*s.expr, env, states, false, force_escape);
            for (auto& inv : s.invariants)
                scan_str_builder_expr(*inv, env, states, false, force_escape);
            env.emplace_back();
            env.back()[s.name] = nullptr;
            if (s.block)
                scan_str_builder_block(*s.block, env, states, false, force_escape);
            env.pop_back();
            break;
        case Stmt::Kind::ForCond:
            if (s.cond)
                scan_str_builder_expr(*s.cond, env, states, false, force_escape);
            if (s.block)
                scan_str_builder_block(*s.block, env, states, false, force_escape);
            break;
        case Stmt::Kind::Block:
            if (s.block)
                scan_str_builder_block(*s.block, env, states, tail_escape, force_escape);
            break;
        case Stmt::Kind::Defer:
            if (s.expr)
                scan_str_builder_expr(*s.expr, env, states, true, true);
            if (s.block)
                scan_str_builder_block(*s.block, env, states, false, true);
            break;
        case Stmt::Kind::Break:
        case Stmt::Kind::Continue:
            break;
        }
    }

    void scan_str_builder_block(const Block& b, StrBuilderEnv& env, StrBuilderStates& states,
                                bool tail_escape, bool force_escape = false) {
        env.emplace_back();
        for (size_t i = 0; i < b.stmts.size(); i++)
            scan_str_builder_stmt(*b.stmts[i], env, states, tail_escape && i + 1 == b.stmts.size(),
                                  force_escape);
        env.pop_back();
    }

    std::unordered_set<const Stmt*> find_str_builder_decls(const Function& fn) {
        std::unordered_set<const Stmt*> result;
        if (!fn.body)
            return result;
        StrBuilderEnv env;
        env.emplace_back();
        for (auto& param : fn.params)
            env.back()[param.name] = nullptr;
        StrBuilderStates states;
        scan_str_builder_block(*fn.body, env, states, false);
        for (auto& [decl, state] : states)
            if (state.append && !state.unsafe)
                result.insert(decl);
        return result;
    }

    bool block_has_loop(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForIn ||
                s->kind == Stmt::Kind::ForCond)
                return true;
            if (s->block && block_has_loop(*s->block))
                return true;
        }
        return false;
    }

    bool block_has_defer(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Defer)
                return true;
            if (s->block && block_has_defer(*s->block))
                return true;
        }
        return false;
    }

    bool expr_has_var_assignment(const Expr& e) {
        if (e.kind == Expr::Kind::If) {
            if (e.then_e && e.then_e->kind == Expr::Kind::Block && e.then_e->block &&
                block_has_var_assignment(*e.then_e->block))
                return true;
            if (e.else_e && expr_has_var_assignment(*e.else_e))
                return true;
        }
        if (e.kind == Expr::Kind::Match) {
            for (auto& arm : e.arms)
                if (arm.body && expr_has_var_assignment(*arm.body))
                    return true;
        }
        if (e.kind == Expr::Kind::Block && e.block && block_has_var_assignment(*e.block))
            return true;
        if (e.lhs && expr_has_var_assignment(*e.lhs))
            return true;
        if (e.rhs && expr_has_var_assignment(*e.rhs))
            return true;
        if (e.cond && expr_has_var_assignment(*e.cond))
            return true;
        if (e.then_e && expr_has_var_assignment(*e.then_e))
            return true;
        if (e.else_e && expr_has_var_assignment(*e.else_e))
            return true;
        for (auto& a : e.args)
            if (a && expr_has_var_assignment(*a))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_has_var_assignment(*arm.body))
                return true;
        return false;
    }

    bool block_has_var_assignment(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Assign && s->expr && s->expr->kind == Expr::Kind::Var)
                return true;
            if (s->expr && expr_has_var_assignment(*s->expr))
                return true;
            if (s->rhs && expr_has_var_assignment(*s->rhs))
                return true;
            if (s->cond && expr_has_var_assignment(*s->cond))
                return true;
            if (s->lo && expr_has_var_assignment(*s->lo))
                return true;
            if (s->hi && expr_has_var_assignment(*s->hi))
                return true;
            if (s->block && block_has_var_assignment(*s->block))
                return true;
        }
        return false;
    }

    bool expr_assigns_name(const Expr& e, const std::string& name) {
        if (e.kind == Expr::Kind::Assign && e.lhs && e.lhs->kind == Expr::Kind::Var &&
            e.lhs->text == name)
            return true;
        if (e.kind == Expr::Kind::Lambda)
            return false;
        if (e.lhs && expr_assigns_name(*e.lhs, name))
            return true;
        if (e.rhs && expr_assigns_name(*e.rhs, name))
            return true;
        if (e.cond && expr_assigns_name(*e.cond, name))
            return true;
        if (e.then_e && expr_assigns_name(*e.then_e, name))
            return true;
        if (e.else_e && expr_assigns_name(*e.else_e, name))
            return true;
        if (e.arrow && expr_assigns_name(*e.arrow, name))
            return true;
        for (auto& a : e.args)
            if (a && expr_assigns_name(*a, name))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_assigns_name(*arm.body, name))
                return true;
        if (e.block && block_assigns_name(*e.block, name))
            return true;
        return false;
    }

    bool block_assigns_name(const Block& b, const std::string& name) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Assign && s->expr && s->expr->kind == Expr::Kind::Var &&
                s->expr->text == name)
                return true;
            if (s->expr && expr_assigns_name(*s->expr, name))
                return true;
            if (s->rhs && expr_assigns_name(*s->rhs, name))
                return true;
            if (s->cond && expr_assigns_name(*s->cond, name))
                return true;
            if (s->lo && expr_assigns_name(*s->lo, name))
                return true;
            if (s->hi && expr_assigns_name(*s->hi, name))
                return true;
            if (s->block && block_assigns_name(*s->block, name))
                return true;
        }
        return false;
    }

    long long max_signed_value(const TypePtr& t) {
        switch (t->kind) {
        case Type::Kind::I8:
            return 127;
        case Type::Kind::I16:
            return 32767;
        case Type::Kind::I32:
            return 2147483647LL;
        case Type::Kind::I64:
            return 9223372036854775807LL;
        default:
            return -1;
        }
    }

    bool expr_provably_nonnegative(const Expr& e, const TypePtr& t) {
        if (!t || !is_signed_int(t))
            return false;
        long long max = max_signed_value(t);
        RangeInfo r = analyze_range(e);
        if (max < 0 || !r.lower_known || r.lower < 0 || !r.upper_known || r.upper_coeff != 0 ||
            r.upper_offset > max)
            return false;
        if (e.kind == Expr::Kind::Int || e.kind == Expr::Kind::Var)
            return true;
        if (e.kind == Expr::Kind::Cast)
            return e.lhs && e.lhs->ty && expr_provably_nonnegative(*e.lhs, e.lhs->ty);
        if (e.kind != Expr::Kind::Binary || !e.lhs || !e.rhs ||
            (e.op != "+" && e.op != "-" && e.op != "*"))
            return false;
        TypePtr op_t = e.operand_type ? e.operand_type : t;
        if (!is_signed_int(op_t))
            return false;
        RangeInfo a = analyze_range(*e.lhs);
        RangeInfo b = analyze_range(*e.rhs);
        if (!a.lower_known || !a.upper_known || a.upper_coeff != 0 || !b.lower_known ||
            !b.upper_known || b.upper_coeff != 0)
            return false;
        if (!expr_provably_nonnegative(*e.lhs, op_t) || !expr_provably_nonnegative(*e.rhs, op_t))
            return false;
        long long max_op = max_signed_value(op_t);
        if (e.op == "+")
            return a.upper_offset <= max_op - b.upper_offset;
        if (e.op == "-")
            return a.lower >= b.upper_offset && a.upper_offset - b.lower <= max_op;
        long long product = 0;
        return !__builtin_mul_overflow(a.upper_offset, b.upper_offset, &product) &&
               product <= max_op;
    }

    bool expr_calls_name(const Expr& e, const std::string& name) {
        if (e.kind == Expr::Kind::Call && e.lhs && e.lhs->kind == Expr::Kind::Var &&
            e.lhs->text == name)
            return true;
        if (e.lhs && expr_calls_name(*e.lhs, name))
            return true;
        if (e.rhs && expr_calls_name(*e.rhs, name))
            return true;
        if (e.cond && expr_calls_name(*e.cond, name))
            return true;
        if (e.then_e && expr_calls_name(*e.then_e, name))
            return true;
        if (e.else_e && expr_calls_name(*e.else_e, name))
            return true;
        for (auto& a : e.args)
            if (a && expr_calls_name(*a, name))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_calls_name(*arm.body, name))
                return true;
        if (e.block && block_calls_name(*e.block, name))
            return true;
        return false;
    }

    bool block_calls_name(const Block& b, const std::string& name) {
        for (auto& s : b.stmts) {
            if (s->expr && expr_calls_name(*s->expr, name))
                return true;
            if (s->rhs && expr_calls_name(*s->rhs, name))
                return true;
            if (s->cond && expr_calls_name(*s->cond, name))
                return true;
            if (s->lo && expr_calls_name(*s->lo, name))
                return true;
            if (s->hi && expr_calls_name(*s->hi, name))
                return true;
            if (s->block && block_calls_name(*s->block, name))
                return true;
        }
        return false;
    }

    int expr_calls_count(const Expr& e, const std::string& name) {
        int count = 0;
        if (e.kind == Expr::Kind::Call && e.lhs && e.lhs->kind == Expr::Kind::Var &&
            (name.empty() || e.lhs->text == name))
            count++;
        if (e.lhs)
            count += expr_calls_count(*e.lhs, name);
        if (e.rhs)
            count += expr_calls_count(*e.rhs, name);
        if (e.cond)
            count += expr_calls_count(*e.cond, name);
        if (e.then_e)
            count += expr_calls_count(*e.then_e, name);
        if (e.else_e)
            count += expr_calls_count(*e.else_e, name);
        for (auto& a : e.args)
            if (a)
                count += expr_calls_count(*a, name);
        for (auto& arm : e.arms)
            if (arm.body)
                count += expr_calls_count(*arm.body, name);
        if (e.block)
            count += block_calls_count(*e.block, name);
        return count;
    }

    int block_calls_count(const Block& b, const std::string& name) {
        int count = 0;
        for (auto& s : b.stmts) {
            if (s->expr)
                count += expr_calls_count(*s->expr, name);
            if (s->rhs)
                count += expr_calls_count(*s->rhs, name);
            if (s->cond)
                count += expr_calls_count(*s->cond, name);
            if (s->lo)
                count += expr_calls_count(*s->lo, name);
            if (s->hi)
                count += expr_calls_count(*s->hi, name);
            if (s->block)
                count += block_calls_count(*s->block, name);
        }
        return count;
    }

    bool expr_fits(const Expr& e, int& budget) {
        if (--budget < 0)
            return false;
        if (e.lhs && !expr_fits(*e.lhs, budget))
            return false;
        if (e.rhs && !expr_fits(*e.rhs, budget))
            return false;
        if (e.cond && !expr_fits(*e.cond, budget))
            return false;
        if (e.then_e && !expr_fits(*e.then_e, budget))
            return false;
        if (e.else_e && !expr_fits(*e.else_e, budget))
            return false;
        for (auto& a : e.args)
            if (a && !expr_fits(*a, budget))
                return false;
        for (auto& arm : e.arms)
            if (arm.body && !expr_fits(*arm.body, budget))
                return false;
        if (e.block && !block_fits(*e.block, budget))
            return false;
        return true;
    }

    bool block_fits(const Block& b, int& budget) {
        if (--budget < 0)
            return false;
        for (auto& s : b.stmts) {
            if (s->expr && !expr_fits(*s->expr, budget))
                return false;
            if (s->rhs && !expr_fits(*s->rhs, budget))
                return false;
            if (s->cond && !expr_fits(*s->cond, budget))
                return false;
            if (s->lo && !expr_fits(*s->lo, budget))
                return false;
            if (s->hi && !expr_fits(*s->hi, budget))
                return false;
            if (s->block && !block_fits(*s->block, budget))
                return false;
        }
        return true;
    }

    bool can_inline_self(const Function& f) {
        if (program_.profile)
            return false;
        static const bool disabled = std::getenv("HAZE_NO_RECURSIVE_INLINE") != nullptr;
        if (disabled)
            return false;
        if (f.is_lambda || f.name == "main" || !f.ret || f.ret->kind == Type::Kind::Void ||
            !f.contracts.empty() || function_has_managed(f) || !f.body ||
            block_has_defer(*f.body) || block_may_alloc(*f.body, f.name) ||
            block_calls_count(*f.body, "") > 0)
            return false;
        int budget = 32;
        return block_fits(*f.body, budget);
    }

    static bool memo_word_type(const TypePtr& t) {
        return t && (is_int(t) || t->kind == Type::Kind::Bool);
    }

    bool memoizable_function(const Function& f) {
        if (program_.profile)
            return false;
        static const bool disabled = std::getenv("HAZE_NO_MEMOIZE") != nullptr;
        if (disabled)
            return false;
        if (f.is_lambda || f.is_extern || f.name == "main" || !f.type_params.empty())
            return false;
        if (!f.ret || !memo_word_type(f.ret) || f.params.size() != 1 ||
            !memo_word_type(f.params[0].type))
            return false;
        if (!f.contracts.empty() || (!f.body && !f.arrow))
            return false;
        if (function_has_managed(f) || (f.body && block_has_defer(*f.body)))
            return false;
        if (f.body ? block_may_alloc(*f.body, f.name) : expr_may_alloc(*f.arrow, f.name))
            return false;
        int calls =
            f.body ? block_calls_count(*f.body, f.name) : expr_calls_count(*f.arrow, f.name);
        return calls >= 2;
    }

    bool can_inline_function(const Function& f) {
        if (program_.profile)
            return false;
        static const bool disabled = std::getenv("HAZE_NO_FUNCTION_INLINE") != nullptr;
        if (disabled || &f == fn_)
            return false;
        if (f.is_lambda || f.is_extern || f.name == "main" || !f.type_params.empty())
            return false;
        if (!f.ret || f.ret->kind == Type::Kind::Void || !f.contracts.empty() ||
            function_has_managed(f))
            return false;
        if (inline_depth_ >= 6)
            return false;
        for (auto& name : inline_stack_)
            if (name == f.name)
                return false;
        int budget = 64;
        if (f.body) {
            // Do not turn a recursive function into one expanded copy followed
            // by non-inlined calls: the existing self-inline path is better.
            if (block_has_defer(*f.body) || block_calls_count(*f.body, "") > 0 ||
                block_may_alloc(*f.body, f.name) || !block_fits(*f.body, budget))
                return false;
        } else if (f.arrow) {
            if (expr_calls_count(*f.arrow, "") > 0 || expr_may_alloc(*f.arrow, f.name) ||
                !expr_fits(*f.arrow, budget))
                return false;
        } else {
            return false;
        }
        return true;
    }

    Value gen_inline_call(Function& f, std::vector<Value>& args) {
        Function* saved_fn = fn_;
        fn_ = &f;
        inline_stack_.push_back(f.name);
        bool want = f.ret && f.ret->kind != Type::Kind::Void;
        InlineFrame frame;
        frame.ret_type = f.ret;
        frame.ret_label = new_label("inline.ret");
        if (want)
            frame.ret_slot = alloc_slot(f.ret);
        inline_frames_.push_back(frame);
        inline_depth_++;
        push_scope();
        for (size_t i = 0; i < f.params.size() && i < args.size(); i++) {
            Value v = coerce(args[i], f.params[i].type);
            declare_local(f.params[i].name, f.params[i].type, v);
        }
        if (f.body) {
            if (!want) {
                gen_block_stmt(*f.body);
                if (!terminated())
                    emit_ret(Value{}, false);
            } else {
                Value v = gen_block_value(*f.body);
                if (!terminated()) {
                    if (v.valid) {
                        v = coerce(v, f.ret);
                        emit_ret(v, true);
                    } else {
                        emit_ret(Value{f.ret, "0", true}, true);
                    }
                }
            }
        } else {
            Value v = coerce(gen_expr(*f.arrow), f.ret);
            emit_ret(v, true);
        }
        pop_scope();
        inline_depth_--;
        inline_frames_.pop_back();
        inline_stack_.pop_back();
        fn_ = saved_fn;
        start_block(frame.ret_label);
        if (want)
            return load_slot(frame.ret_slot, f.ret);
        return Value{};
    }

    bool expr_has_managed(const Expr& e) {
        if (e.kind == Expr::Kind::Var && e.ty && e.ty->kind == Type::Kind::Function)
            return false;
        if (is_managed(e.ty))
            return true;
        // Managed values can hide in a scalar or void expression: a call may
        // return a list that is passed straight to another call, and `len(…)`
        // may create a temporary list even though the result is an integer.
        // Every subexpression must be inspected so the enclosing function
        // gets a root frame for those temporaries.
        if (e.lhs && expr_has_managed(*e.lhs))
            return true;
        if (e.rhs && expr_has_managed(*e.rhs))
            return true;
        if (e.cond && expr_has_managed(*e.cond))
            return true;
        if (e.then_e && expr_has_managed(*e.then_e))
            return true;
        if (e.else_e && expr_has_managed(*e.else_e))
            return true;
        if (e.arrow && expr_has_managed(*e.arrow))
            return true;
        for (auto& arg : e.args)
            if (arg && expr_has_managed(*arg))
                return true;
        for (auto& arm : e.arms) {
            for (auto& type : arm.pat.binder_types)
                if (is_managed(type))
                    return true;
            if (arm.body && expr_has_managed(*arm.body))
                return true;
        }
        if (e.block && block_has_managed(*e.block))
            return true;
        return false;
    }

    bool block_has_managed(const Block& b) {
        for (auto& s : b.stmts) {
            if ((s->kind == Stmt::Kind::Let || s->kind == Stmt::Kind::Var) && s->decl_type &&
                is_managed(s->decl_type))
                return true;
            if (s->expr && expr_has_managed(*s->expr))
                return true;
            if (s->rhs && expr_has_managed(*s->rhs))
                return true;
            if (s->cond && expr_has_managed(*s->cond))
                return true;
            if (s->lo && expr_has_managed(*s->lo))
                return true;
            if (s->hi && expr_has_managed(*s->hi))
                return true;
            for (auto& invariant : s->invariants)
                if (invariant && expr_has_managed(*invariant))
                    return true;
            if (s->block && block_has_managed(*s->block))
                return true;
        }
        return false;
    }

    bool block_declares_managed(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Let || s->kind == Stmt::Kind::Var) {
                TypePtr type = s->decl_type ? s->decl_type : (s->expr ? s->expr->ty : nullptr);
                if (is_managed(type))
                    return true;
            }
            if (s->block && block_declares_managed(*s->block))
                return true;
        }
        return false;
    }

    bool function_has_managed(const Function& fn) {
        for (auto& p : fn.params)
            if (is_managed(p.type))
                return true;
        for (auto& c : fn.captures)
            if (is_managed(c.type))
                return true;
        if (is_managed(fn.ret))
            return true;
        if (fn.arrow && expr_has_managed(*fn.arrow))
            return true;
        if (fn.body && block_has_managed(*fn.body))
            return true;
        for (auto& contract : fn.contracts) {
            if (contract.expr && expr_has_managed(*contract.expr))
                return true;
            for (auto& arg : contract.args)
                if (arg && expr_has_managed(*arg))
                    return true;
        }
        return false;
    }

    void emit_root_frame_init() {
        root_frame_ = new_temp();
        root_slots_ = new_temp();
        temp_root_slots_ = new_temp();
        rootmap_sym_ = "haze_rootmap_" + std::to_string(rootmap_counter_++);
        rootoffs_sym_ = "haze_rootoffs_" + std::to_string(rootmap_counter_ - 1);

        allocs_.push_back(root_frame_ + " =l alloc16 24");
        root_alloc_index_ = allocs_.size();
        allocs_.push_back(root_slots_ + " =l alloc16 8");

        std::string a = new_temp();
        emit_entry(a + " =l add " + root_frame_ + ", 0");
        emit_entry("storel 0, " + a);

        a = new_temp();
        emit_entry(a + " =l add " + root_frame_ + ", 8");
        emit_entry("storel $" + rootmap_sym_ + ", " + a);

        a = new_temp();
        emit_entry(a + " =l add " + root_frame_ + ", 16");
        emit_entry("storel " + root_slots_ + ", " + a);

        emit_entry("call $haze_root_enter(l " + root_frame_ + ")");
    }

    // Zero the root slots that the root map actually exposes.  This runs after
    // code generation, once the number of used slots is known.
    void emit_root_frame_zero() {
        int count = root_slot_count();
        for (int i = 0; i < count; i++) {
            std::string a = new_temp();
            pre_entry_.push_back(a + " =l add " + root_slots_ + ", " + std::to_string(i * 8));
            pre_entry_.push_back("storel 0, " + a);
        }
    }

    void emit_root_map() {
        int count = root_slot_count();
        data_ << "data $" << rootmap_sym_ << " = { w " << count << ", w 24, l $" << rootoffs_sym_
              << " }\n";
        data_ << "data $" << rootoffs_sym_ << " = { w";
        if (count == 0)
            data_ << " 0";
        else
            for (int i = 0; i < count; i++)
                data_ << " " << (i * 8);
        data_ << " }\n\n";
    }

    void gen_function(Function& fn) {
        fn_ = &fn;
        blocks_.clear();
        cur_ = -1;
        next_temp_ = 0;
        next_slot_ = 0;
        next_block_ = 1;
        allocs_.clear();
        pre_entry_.clear();
        entry_.clear();
        scopes_.clear();
        defer_scopes_.clear();
        lookup_floors_.clear();
        loops_.clear();
        root_count_ = 0;
        temp_root_high_ = 0;
        inline_frames_.clear();
        inline_depth_ = 0;
        memoized_ = memoizable_function(fn);
        memo_store_ = true;
        memo_sym_.clear();
        memo_param_slot_.clear();
        memo_key_slot_.clear();
        memo_val_slot_.clear();
        memo_param_type_ = nullptr;
        gc_pending_addr_.clear();
        zero_byte_temp_.clear();
        suppress_advance_stmt_ = nullptr;
        has_post_ = false;
        checking_post_ = false;
        post_slots_.clear();
        prof_id_ = -1;
        if (program_.profile) {
            auto prof = prof_ids_.find(fn.name);
            if (prof != prof_ids_.end())
                prof_id_ = prof->second;
        }
        var_ranges_.clear();
        index_cache_.clear();
        index_addr_cache_.clear();
        affine_cache_.clear();
        affine_entries_.clear();
        affine_marks_.clear();
        has_root_frame_ = function_has_managed(fn);
        // A function only needs safepoint polling if it can hold managed
        // roots or can put new objects on the heap.  Pure scalar code (the
        // hot path in recursive benchmarks) skips the check entirely.
        gc_poll_ = has_root_frame_ || (!program_.release && !fn.contracts.empty());
        if (!gc_poll_ && fn.body)
            gc_poll_ = block_may_alloc(*fn.body, fn.name);
        if (!gc_poll_ && fn.arrow)
            gc_poll_ = expr_may_alloc(*fn.arrow, fn.name);
        word_return_ = (fn.name == "main") || (fn.ret && fn.ret->kind != Type::Kind::Void);

        if (fn.name == "main" && !fn.params.empty())
            throw Error(fn.pos, "main cannot take arguments");
        if (fn.body == nullptr && fn.arrow == nullptr)
            throw Error(fn.pos, "function has no body");

        str_builder_decls_ = find_str_builder_decls(fn);

        push_scope();
        start_block("@start");

        if (program_.profile && fn.name != "main" && prof_id_ >= 0)
            emit("call $haze_prof_enter(w " + std::to_string(prof_id_) + ")");

        if (fn.name == "main") {
            emit("call $haze_gc_configure(w " + std::string(program_.immix_real ? "1" : "0") + ")");
            emit("call $haze_runtime_init()");
            emit("call $haze_type_init()");
            emit("call $haze_set_args(w %argc, l %argv)");
            for (auto& define : program_.defines) {
                std::string name = intern_string(define.first);
                std::string value = intern_string(define.second);
                emit("call $haze_define(l $" + name + ", l $" + value + ")");
            }
            if (program_.profile) {
                std::string path = intern_string(program_.profile_output);
                emit("call $haze_prof_start(l $" + path + ")");
                for (size_t i = 0; i < prof_names_.size(); i++) {
                    std::string name = intern_string(prof_names_[i]);
                    emit("call $haze_prof_register(w " + std::to_string(i) + ", l $" + name + ")");
                }
                if (prof_id_ >= 0)
                    emit("call $haze_prof_enter(w " + std::to_string(prof_id_) + ")");
            }
        }

        if (has_root_frame_)
            emit_root_frame_init();

        if (fn.is_lambda) {
            for (size_t i = 0; i < fn.captures.size(); i++) {
                const Param& c = fn.captures[i];
                std::string addr = new_temp();
                emit(addr + " =l add %env, " + std::to_string(kObjectHeader + 8 + i * 8));
                std::string v = new_temp();
                emit(v + " =" + qbe_type(c.type) + " load" + load_suffix(c.type) + " " + addr);
                declare_local(c.name, c.type, Value{c.type, v, true});
            }
        }

        for (size_t i = 0; i < fn.params.size(); i++) {
            const Param& p = fn.params[i];
            Local l;
            l.ty = p.type;
            l.slot = alloc_slot(p.type);
            if (is_managed(p.type))
                l.root_index = root_count_++;
            scopes_.back()[p.name] = l;
            std::string pv = "%p" + std::to_string(i);
            entry_.push_back("store" + store_suffix(p.type) + " " + pv + ", " + l.slot);
            if (l.root_index >= 0) {
                std::string a = new_temp();
                entry_.push_back(a + " =l add " + root_slots_ + ", " +
                                 std::to_string(l.root_index * 8));
                entry_.push_back("storel " + pv + ", " + a);
            }
        }

        for (auto& p : fn.params) {
            if (p.type && p.type->kind == Type::Kind::ExternRecord) {
                Local* local = lookup_local(p.name);
                Value source = load_slot(local->slot, p.type);
                Value copy = copy_extern(source, p.type);
                emit("storel " + copy.s + ", " + local->slot);
            }
        }

        if (memoized_ && fn.params.size() == 1) {
            memo_param_slot_ = scopes_.back()[fn.params[0].name].slot;
            memo_param_type_ = fn.params[0].type;
            memo_sym_ = func_sym(fn.name) + "_memo";
            data_ << "data $" << memo_sym_ << " = { l 0 }\n\n";

            Value key = memo_bits(load_slot(memo_param_slot_, memo_param_type_));
            std::string found = alloc_slot(t_i32());
            memo_key_slot_ = alloc_slot(t_i64());
            memo_val_slot_ = alloc_slot(t_i64());
            emit("storel " + key.s + ", " + memo_key_slot_);
            emit("storew 0, " + found);
            std::string addr = new_temp();
            emit(addr + " =l copy $" + memo_sym_);
            std::string val = new_temp();
            emit(val + " =l call $haze_memo_get(l " + addr + ", l " + key.s + ", l " + found + ")");
            std::string flag = new_temp();
            emit(flag + " =w loadw " + found);
            std::string hit = new_label("memo.hit");
            std::string miss = new_label("memo.miss");
            branch(Value{t_bool(), flag, true}, hit, miss);
            start_block(hit);
            emit("storel " + val + ", " + memo_val_slot_);
            memo_store_ = false;
            emit_ret(load_slot(memo_val_slot_, fn.ret), true);
            memo_store_ = true;
            start_block(miss);
        }

        gen_gc_poll();

        for (auto& c : fn.contracts) {
            if (c.kind != Contract::Kind::Post)
                continue;
            // Only `runtime` postconditions need the result bound to a slot;
            // compile-time ones are discharged by the verifier.
            if (!c.runtime || c.result_name.empty())
                continue;
            has_post_ = true;
            if (!c.result_name.empty() && !post_slots_.count(c.result_name)) {
                std::string slot = alloc_slot(fn.ret);
                Local l;
                l.ty = fn.ret;
                l.slot = slot;
                if (is_managed(fn.ret)) {
                    if (!has_root_frame_)
                        throw Error(fn.pos, "managed contract result needs a root frame");
                    l.root_index = root_count_++;
                }
                scopes_.back()[c.result_name] = l;
                post_slots_[c.result_name] = slot;
            }
        }

        gen_pre_checks();

        if (fn.arrow) {
            Value v = gen_expr(*fn.arrow);
            v = coerce(v, fn.ret);
            emit_ret(v, true);
        } else {
            if (fn.ret->kind == Type::Kind::Void) {
                gen_block_stmt(*fn.body);
                if (!terminated())
                    emit_ret_void();
            } else {
                Value v = gen_block_value(*fn.body);
                if (!terminated()) {
                    if (v.valid) {
                        v = coerce(v, fn.ret);
                        emit_ret(v, true);
                    } else {
                        emit_ret(Value{fn.ret, "0", true}, true);
                    }
                }
            }
        }

        pop_scope();

        if (has_root_frame_) {
            const int slots = std::max(1, root_slot_count());
            allocs_[root_alloc_index_] = root_slots_ + " =l alloc16 " + std::to_string(slots * 8);
            entry_.push_back(temp_root_slots_ + " =l add " + root_slots_ + ", " +
                             std::to_string(root_count_ * 8));
            emit_root_frame_zero();
            emit_root_map();
        }

        std::ostringstream f;
        bool first_param = true;
        if (fn.name == "main")
            f << "export function w $main(";
        else {
            f << "function";
            if (fn.ret && fn.ret->kind != Type::Kind::Void)
                f << " " << (fn.c_abi ? c_abi_type(fn.ret) : signature_type(fn.ret));
            f << " $" << func_sym(fn.name) << "(";
            if (fn.is_lambda) {
                f << "l %env";
                first_param = false;
            }
        }
        if (fn.name == "main") {
            f << "w %argc, l %argv";
            first_param = false;
        }
        for (size_t i = 0; i < fn.params.size(); i++) {
            if (!first_param)
                f << ", ";
            first_param = false;
            f << (fn.c_abi ? c_abi_type(fn.params[i].type) : signature_type(fn.params[i].type))
              << " %p" << i;
        }
        f << ") {\n";

        auto write_block = [&](const BlockOut& b, bool first) {
            f << b.label << "\n";
            if (first) {
                for (auto& a : allocs_)
                    f << "\t" << a << "\n";
                for (auto& a : pre_entry_)
                    f << "\t" << a << "\n";
                for (auto& a : entry_)
                    f << "\t" << a << "\n";
            }
            for (auto& line : b.lines)
                f << "\t" << line << "\n";
        };

        if (blocks_.empty()) {
            /* Unreachable: every function has @start. */
            f << "@start\n\tret\n";
        } else {
            write_block(blocks_[0], true);
            for (size_t i = 1; i < blocks_.size(); i++)
                write_block(blocks_[i], false);
        }
        f << "}\n\n";
        funcs_ << f.str();
    }

    Value gen_block_value(Block& b, bool want_result = true) {
        push_scope();
        Value result;
        for (size_t i = 0; i < b.stmts.size(); i++) {
            if (terminated())
                break;
            if (i + 1 == b.stmts.size() && b.stmts[i]->kind == Stmt::Kind::Expr) {
                if (!want_result && gen_discard_expr(*b.stmts[i]->expr))
                    result = Value{};
                else
                    result = gen_expr(*b.stmts[i]->expr);
            } else {
                gen_stmt(*b.stmts[i]);
            }
        }
        if (!terminated() && !defer_scopes_.empty())
            emit_defers_down_to(defer_scopes_.size() - 1);
        pop_scope();
        return result;
    }

    void gen_block_stmt(Block& b) {
        push_scope();
        for (auto& s : b.stmts) {
            if (terminated())
                break;
            gen_stmt(*s);
        }
        if (!terminated() && !defer_scopes_.empty())
            emit_defers_down_to(defer_scopes_.size() - 1);
        pop_scope();
    }

    std::string fmt_spec_symbol(const std::string& spec) {
        return spec.empty() ? "0" : "$" + intern_string(spec);
    }

    void emit_fmt_text(const std::string& builder, const std::string& text) {
        std::string sym = intern_string(text);
        emit("call $haze_fmt_text(l " + builder + ", l $" + sym + ", l " +
             std::to_string(text.size()) + ")");
    }

    std::string enum_format_table(const TypePtr& type) {
        auto existing = enum_fmt_tables_.find(type->name);
        if (existing != enum_fmt_tables_.end())
            return existing->second;
        std::string sym = "haze_enum_names_" + std::to_string(fmt_table_counter_++);
        std::vector<std::string> names;
        for (auto& variant : type->variants)
            names.push_back(intern_string(variant.name));
        data_ << "data $" << sym << " = {";
        for (size_t i = 0; i < names.size(); i++) {
            if (i)
                data_ << ",";
            data_ << " l $" << names[i];
        }
        if (type->variants.empty())
            data_ << " l 0";
        data_ << " }\n\n";
        enum_fmt_tables_[type->name] = sym;
        return sym;
    }

    void emit_format_value(const std::string& builder, Value value, TypePtr type,
                           const std::string& spec) {
        if (type->kind == Type::Kind::Option) {
            if (type->elem->kind == Type::Kind::Unknown) {
                emit_fmt_text(builder, "None");
                return;
            }
            Value tag = load_at(value, kObjectHeader, t_i32());
            std::string some = new_temp();
            emit(some + " =w ceqw " + tag.s + ", 1");
            std::string some_label = new_label("fmt.some");
            std::string none_label = new_label("fmt.none");
            std::string done_label = new_label("fmt.done");
            branch(Value{t_bool(), some, true}, some_label, none_label);
            start_block(some_label);
            emit_fmt_text(builder, "Some(");
            Value payload = load_at(value, kObjectHeader + 8, type->elem);
            emit_format_value(builder, payload, type->elem, "");
            emit_fmt_text(builder, ")");
            jump(done_label);
            start_block(none_label);
            emit_fmt_text(builder, "None");
            jump(done_label);
            start_block(done_label);
            return;
        }
        if (type->kind == Type::Kind::Result) {
            emit_fmt_text(builder, "");
            Value tag = load_at(value, kObjectHeader, t_i32());
            std::string ok = new_temp();
            emit(ok + " =w ceqw " + tag.s + ", 0");
            std::string ok_label = new_label("fmt.ok");
            std::string err_label = new_label("fmt.err");
            std::string done_label = new_label("fmt.done");
            branch(Value{t_bool(), ok, true}, ok_label, err_label);
            start_block(ok_label);
            emit_fmt_text(builder, "Success(");
            if (type->elem->kind == Type::Kind::Unknown)
                emit_fmt_text(builder, "?");
            else
                emit_format_value(builder, load_at(value, kObjectHeader + 8, type->elem),
                                  type->elem, "");
            emit_fmt_text(builder, ")");
            jump(done_label);
            start_block(err_label);
            emit_fmt_text(builder, "Error(");
            if (type->err->kind == Type::Kind::Unknown)
                emit_fmt_text(builder, "?");
            else
                emit_format_value(builder, load_at(value, kObjectHeader + 8, type->err), type->err,
                                  "");
            emit_fmt_text(builder, ")");
            jump(done_label);
            start_block(done_label);
            return;
        }
        if (type->kind == Type::Kind::Enum) {
            std::string table = enum_format_table(type);
            emit("call $haze_fmt_enum(l " + builder + ", w " + value.s + ", l $" + table + ", w " +
                 std::to_string(type->variants.size()) + ", l " + fmt_spec_symbol(spec) + ")");
            return;
        }
        if (is_int(type)) {
            Value converted = is_signed_int(type) ? coerce(value, t_i64()) : coerce(value, t_u64());
            emit("call $" + std::string(is_signed_int(type) ? "haze_fmt_i64" : "haze_fmt_u64") +
                 "(l " + builder + ", l " + converted.s + ", l " + fmt_spec_symbol(spec) + ")");
            return;
        }
        if (is_float(type)) {
            emit("call $haze_fmt_f64(l " + builder + ", d " + value.s + ", l " +
                 fmt_spec_symbol(spec) + ")");
            return;
        }
        if (type->kind == Type::Kind::Bool) {
            emit("call $haze_fmt_bool(l " + builder + ", w " + value.s + ", l " +
                 fmt_spec_symbol(spec) + ")");
            return;
        }
        if (type->kind == Type::Kind::Str) {
            emit("call $haze_fmt_str(l " + builder + ", l " + value.s + ", l " +
                 fmt_spec_symbol(spec) + ")");
            return;
        }
        if (is_rune(type)) {
            emit("call $haze_fmt_rune(l " + builder + ", w " + value.s + ", l " +
                 fmt_spec_symbol(spec) + ")");
            return;
        }
        throw Error(Pos{}, "cannot interpolate " + type_name(type));
    }

    Value gen_interp(Expr& e) {
        std::string builder = new_temp();
        emit(builder + " =l call $haze_fmt_new()");
        for (auto& part : e.interp) {
            if (part.expr) {
                Value value = gen_expr(*part.expr);
                emit_format_value(builder, value, part.type, part.spec);
            } else {
                emit_fmt_text(builder, part.text);
            }
        }
        std::string result = new_temp();
        emit(result + " =l call $haze_fmt_finish(l " + builder + ")");
        return root_temp(Value{t_str(), result, true});
    }

    Value gen_expr(Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Int: {
            std::string text = e.unsigned_literal ? std::to_string(e.uval) : std::to_string(e.ival);
            return Value{e.ty, text, true};
        }
        case Expr::Kind::Float:
            return Value{e.ty, double_literal(e.fval), true};
        case Expr::Kind::Bool:
            return Value{e.ty, e.bval ? "1" : "0", true};
        case Expr::Kind::String: {
            std::string sym = intern_string(e.text);
            return Value{e.ty, "$" + sym, true};
        }
        case Expr::Kind::Embed: {
            if (e.ty && e.ty->kind == Type::Kind::Bytes)
                return Value{e.ty, "$" + intern_bytes(e.embedded), true};
            return Value{e.ty, "$" + intern_string(e.embedded), true};
        }
        case Expr::Kind::Var: {
            if (e.ctor_type) {
                if (e.ctor_type->kind == Type::Kind::Enum)
                    return Value{e.ctor_type, std::to_string(e.ctor_index), true};
                return gen_construct_expr(e, {});
            }            if (e.text == "None" && !ctors_.count("None")) {
                Value obj = alloc_object(16);
                store_at(obj, kObjectHeader, Value{t_i32(), "0", true}, t_i32());
                return Value{e.ty, obj.s, true};
            }
            Local* l = lookup_local(e.text);
            if (l) {
                // Cached values that live in a QBE temporary are caller-clobbered
                // by any intervening call.  Only literals/globals are safe to
                // reuse; everything else must be reloaded from its stack slot.
                if (l->cached_value && !l->cached.s.empty() && l->cached.s[0] != '%')
                    return l->cached;
                return load_slot(l->slot, l->ty);
            }
            auto c = ctors_.find(e.text);
            if (c != ctors_.end())
                return gen_construct(e.text, {});
            auto g = globals_.find(e.text);
            if (g != globals_.end()) {
                if (g->second->expr && g->second->expr->kind == Expr::Kind::RecordLit)
                    return gen_record_lit(*g->second->expr);
                if (g->second->expr && g->second->expr->kind == Expr::Kind::List)
                    return gen_list_lit(*g->second->expr);
                return global_value(*g->second);
            }
            auto f = sigs_.find(e.text);
            if (f != sigs_.end()) {
                if (f->second.c_abi)
                    return Value{e.ty, "$" + func_sym(e.text), true};
                return Value{e.ty, "$" + closure_for_function(e.text), true};
            }
            throw Error(e.pos, "undefined variable '" + e.text + "'");
        }
        case Expr::Kind::Lambda: {
            auto it = functions_by_name_.find(e.text);
            if (it == functions_by_name_.end())
                throw Error(e.pos, "unknown lambda");
            Function& lambda = *it->second;
            collect_captures(lambda);
            size_t payload = align_up(8 + lambda.captures.size() * 8, 8);
            std::vector<size_t> offsets;
            for (size_t i = 0; i < lambda.captures.size(); i++)
                if (trace_slot(lambda.captures[i].type))
                    offsets.push_back(kObjectHeader + 8 + i * 8);
            Value obj = alloc_object(payload, offsets);
            store_at(obj, kObjectHeader, Value{t_ptr(), "$" + func_sym(lambda.name), true},
                     t_ptr());
            for (size_t i = 0; i < lambda.captures.size(); i++) {
                Local* captured = lookup_local(lambda.captures[i].name);
                if (!captured)
                    throw Error(lambda.captures[i].pos,
                                "cannot capture '" + lambda.captures[i].name + "'");
                Value v = load_slot(captured->slot, captured->ty);
                Value wide = coerce(v, t_i64());
                store_at(obj, kObjectHeader + 8 + i * 8, wide, t_i64());
            }
            return Value{e.ty, obj.s, true};
        }
        case Expr::Kind::Unary:
            return gen_unary(e);
        case Expr::Kind::Cast:
            return gen_cast(e);
        case Expr::Kind::Is:
            return gen_is_value(e);
        case Expr::Kind::Try:
            return gen_try(e);
        case Expr::Kind::Interp:
            return gen_interp(e);
        case Expr::Kind::Binary:
            return gen_binary(e);
        case Expr::Kind::Call:
            return gen_call(e);
        case Expr::Kind::If:
            return gen_if(e);
        case Expr::Kind::Match:
            return gen_match(e);
        case Expr::Kind::Block:
            return gen_block_value(*e.block, !e.ty || e.ty->kind != Type::Kind::Void);
        case Expr::Kind::List:
            return e.map_literal ? gen_map_literal(e) : gen_list_lit(e);
        case Expr::Kind::RecordLit:
            return gen_record_lit(e);
        case Expr::Kind::Field:
            return gen_field(e);
        case Expr::Kind::Index:
            return gen_index(e);
        default:
            throw Error(e.pos, "unsupported expression");
        }
    }

    static std::string pattern_variant_name(const Pattern& p) {
        size_t dot = p.ctor.rfind('.');
        return dot == std::string::npos ? p.ctor : p.ctor.substr(dot + 1);
    }

    size_t builtin_pattern_tag(const TypePtr& s, const Pattern& p) {
        if (s->kind == Type::Kind::Option)
            return p.ctor == "Some" ? 1 : 0;
        if (s->kind == Type::Kind::Result)
            return p.ctor == "Error" ? 1 : 0;
        if (s->kind == Type::Kind::Enum) {
            std::string name = pattern_variant_name(p);
            for (size_t i = 0; i < s->variants.size(); i++)
                if (s->variants[i].name == name)
                    return i;
            return 0;
        }
        if (s->kind == Type::Kind::Sum) {
            std::string name = pattern_variant_name(p);
            for (size_t i = 0; i < s->variants.size(); i++)
                if (s->variants[i].name == name)
                    return i;
        }
        return 0;
    }

    TypePtr resolve_literal_type(Expr& e) {
        TypePtr rt = e.ty;
        if (!rt || (!rt->refinement && rt->kind != Type::Kind::Record &&
                    rt->kind != Type::Kind::ExternRecord)) {
            auto it = types_.find(e.text);
            if (it == types_.end())
                throw Error(e.pos, "unknown record type '" + e.text + "'");
            rt = it->second;
        }
        return rt;
    }

    Value make_error(const std::string& message) {
        Value obj = alloc_object(16);
        store_at(obj, kObjectHeader, Value{t_i32(), "1", true}, t_i32());
        Value text{t_str(), "$" + intern_string(message), true};
        store_at(obj, kObjectHeader + 8, text, t_str());
        return Value{t_result(t_unknown(""), t_str()), obj.s, true};
    }

    Value gen_type_invariants(const TypePtr& type,
                              const std::vector<std::pair<std::string, Value>>& bindings) {
        push_scope();
        for (auto& entry : bindings)
            declare_local(entry.first, entry.second.ty, entry.second);
        Value result{t_bool(), "1", true};
        for (auto& inv : type->invariants) {
            Value v = gen_expr(*inv);
            std::string t = new_temp();
            emit(t + " =w and " + result.s + ", " + v.s);
            result = Value{t_bool(), t, true};
        }
        pop_scope();
        return result;
    }

    Value finish_invariant_check(Value value, Value cond, const TypePtr& type) {
        std::string ok = new_label("invariant.ok");
        std::string fail = new_label("invariant.fail");
        branch(cond, ok, fail);
        start_block(fail);
        emit_ret(make_error("invariant failed for '" + type_name(type) + "'"), true);        start_block(ok);
        return value;
    }

    Value gen_checked_construction(Expr& e) {
        TypePtr rt = resolve_literal_type(e);
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(gen_expr(*a));
        Value built = gen_record_lit(e, args);
        if (program_.release || e.const_verified || !e.needs_runtime_check)
            return built;

        if (rt->refinement) {
            if (args.size() != 1)
                throw Error(e.pos,
                            "refinement type '" + type_name(rt) + "' expects exactly one value");
            Value self = coerce(args[0], unrefined(rt));
            Value cond = gen_type_invariants(rt, {{"self", self}});
            return finish_invariant_check(built, cond, rt);
        }

        Value cond{t_bool(), "1", true};
        for (size_t i = 0; i < e.args.size(); i++) {
            const Field* field = nullptr;
            for (auto& f : rt->fields)
                if (f.name == e.names[i])
                    field = &f;
            if (!field || !field->type->has_invariants())
                continue;
            if (args[i].ty && same_type(field->type, args[i].ty))
                continue;
            Value self = coerce(args[i], unrefined(field->type));
            Value c = gen_type_invariants(field->type, {{"self", self}});
            std::string t = new_temp();
            emit(t + " =w and " + cond.s + ", " + c.s);
            cond = Value{t_bool(), t, true};
        }
        if (rt->has_invariants()) {
            std::vector<std::pair<std::string, Value>> bindings;
            for (auto& f : rt->fields) {
                for (size_t i = 0; i < e.names.size(); i++) {
                    if (e.names[i] != f.name)
                        continue;
                    Value v = args[i];
                    if (!v.ty || !same_type(v.ty, f.type))
                        v = coerce(v, f.type);
                    bindings.push_back({f.name, v});
                    break;
                }
            }
            Value c = gen_type_invariants(rt, bindings);
            std::string t = new_temp();
            emit(t + " =w and " + cond.s + ", " + c.s);
            cond = Value{t_bool(), t, true};
        }
        return finish_invariant_check(built, cond, rt);
    }

    Value gen_wrapped(Expr& e, const std::string& name, std::vector<Value> args) {
        Value arg = args[0];
        std::vector<size_t> offsets;
        if (trace_slot(arg.ty))
            offsets.push_back(kObjectHeader + 8);
        Value obj = alloc_object(16, offsets);
        int tag = name == "Success" ? 0 : 1;
        store_at(obj, kObjectHeader, Value{t_i32(), std::to_string(tag), true}, t_i32());
        store_at(obj, kObjectHeader + 8, arg, arg.ty);
        return Value{e.ty, obj.s, true};
    }

    TypePtr refined_pattern_type(const Pattern& p) {
        auto it = types_.find(p.ctor);
        if (it != types_.end() && it->second->refinement)
            return it->second;
        return nullptr;
    }

    Value gen_refinement_test(TypePtr refinement, Value subject) {
        Value self = coerce(std::move(subject), unrefined(refinement));
        return gen_type_invariants(refinement, {{"self", self}});
    }

    Value gen_pattern_literal_test(const Value& subject, const TypePtr& subject_type,
                                   const Pattern& pattern, Value condition) {
        for (size_t i = 0; i < pattern.literals.size() && i < pattern.binders.size(); i++) {
            const PatternLiteral& literal = pattern.literals[i];
            if (literal.kind == 0)
                continue;
            TypePtr field_type;
            size_t offset = 0;
            if (subject_type->kind == Type::Kind::Option) {
                field_type = subject_type->elem;
                offset = kObjectHeader + 8;
            } else if (subject_type->kind == Type::Kind::Result) {
                field_type = pattern.ctor == "Success" ? subject_type->elem : subject_type->err;
                offset = kObjectHeader + 8;
            } else if (subject_type->kind == Type::Kind::Sum) {
                const Variant* variant = nullptr;
                std::string pattern_name = pattern_variant_name(pattern);
                for (auto& candidate : subject_type->variants)
                    if (candidate.name == pattern_name)
                        variant = &candidate;
                if (!variant || i >= variant->fields.size())
                    continue;
                FieldLayout layout = layout_fields(variant->fields, 8);
                field_type = variant->fields[i].type;
                offset = kObjectHeader + layout.offsets[i];
            } else {
                continue;
            }

            Value value = load_at(subject, offset, field_type);
            Value literal_value;
            if (literal.kind == 1)
                literal_value = Value{t_i32(), std::to_string(literal.integer), true};
            else if (literal.kind == 2)
                literal_value = Value{t_bool(), literal.boolean ? "1" : "0", true};
            else if (literal.kind == 3)
                literal_value = Value{t_str(), "$" + intern_string(literal.string), true};
            else
                literal_value = Value{t_f64(), double_literal(literal.floating), true};
            literal_value = coerce(literal_value, field_type);

            std::string equal = new_temp();
            if (field_type->kind == Type::Kind::Str) {
                std::string ordering = new_temp();
                emit(ordering + " =w call $haze_str_cmp(l " + value.s + ", l " + literal_value.s +
                     ")");
                emit(equal + " =w ceqw " + ordering + ", 0");
            } else if (field_type->kind == Type::Kind::F64) {
                emit(equal + " =w ceqd " + value.s + ", " + literal_value.s);
            } else {
                emit(equal + " =w ceq" + qbe_type(field_type) + " " + value.s + ", " +
                     literal_value.s);
            }
            std::string combined = new_temp();
            emit(combined + " =w and " + condition.s + ", " + equal);
            condition = Value{t_bool(), combined, true};
        }
        return condition;
    }

    Value gen_is_value(Expr& e) {
        DirectOption direct;
        bool use_direct = !e.pattern.wildcard && !pattern_has_literals(e.pattern) && e.lhs &&
                          gen_direct_option(*e.lhs, direct);
        if (use_direct) {
            std::string cmp = new_temp();
            emit(cmp + " =w ceqw " + direct.tag + ", " +
                 std::to_string(builtin_pattern_tag(e.lhs->ty, e.pattern)));
            return Value{t_bool(), cmp, true};
        }
        Value subject = gen_expr(*e.lhs);
        if (e.pattern.wildcard)
            return Value{t_bool(), "1", true};
        if (TypePtr refinement = refined_pattern_type(e.pattern))
            return gen_refinement_test(refinement, subject);
        Value tag = subject.ty && subject.ty->kind == Type::Kind::Enum
                        ? subject
                        : load_at(subject, kObjectHeader, t_i32());
        std::string cmp = new_temp();
        emit(cmp + " =w ceqw " + tag.s + ", " +
             std::to_string(builtin_pattern_tag(subject.ty, e.pattern)));
        return gen_pattern_literal_test(subject, subject.ty, e.pattern, Value{t_bool(), cmp, true});
    }

    Value gen_try(Expr& e) {
        if (e.lhs->kind == Expr::Kind::RecordLit)
            return gen_checked_construction(*e.lhs);
        Value result = gen_expr(*e.lhs);
        Value tag = load_at(result, kObjectHeader, t_i32());
        std::string is_ok = new_temp();
        emit(is_ok + " =w ceqw " + tag.s + ", 0");
        std::string ok_label = new_label("try.ok");
        std::string error_label = new_label("try.error");
        branch(Value{t_bool(), is_ok, true}, ok_label, error_label);
        start_block(error_label);
        emit_ret(result, true);
        start_block(ok_label);
        return load_at(result, kObjectHeader + 8, e.ty);
    }

    Value gen_lvalue(Expr& e, Value* owner = nullptr) {
        if (e.kind == Expr::Kind::Var) {
            Local* l = lookup_local(e.text);
            if (!l)
                throw Error(e.pos, "undefined variable '" + e.text + "'");
            return Value{l->ty, l->slot, true};
        }
        if (e.kind == Expr::Kind::Field) {
            Value base = gen_expr(*e.lhs);
            if (!base.ty)
                throw Error(e.pos, "field assignment requires a record");
            if (base.ty->kind == Type::Kind::ExternRecord) {
                CLayout lay = c_layout(base.ty);
                for (size_t i = 0; i < base.ty->fields.size(); i++) {
                    if (base.ty->fields[i].name == e.text) {
                        std::string addr = new_temp();
                        emit(addr + " =l add " + base.s + ", " + std::to_string(lay.offsets[i]));
                        return Value{base.ty->fields[i].type, addr, true};
                    }
                }
                throw Error(e.pos, "extern type has no field '" + e.text + "'");
            }
            if (base.ty->kind != Type::Kind::Record)
                throw Error(e.pos, "field assignment requires a record");
            if (owner)
                *owner = base;
            FieldLayout lay = layout_fields(base.ty->fields, 0);
            for (size_t i = 0; i < base.ty->fields.size(); i++) {
                if (base.ty->fields[i].name == e.text) {
                    std::string addr = new_temp();
                    emit(addr + " =l add " + base.s + ", " +
                         std::to_string(kObjectHeader + lay.offsets[i]));
                    return Value{base.ty->fields[i].type, addr, true};
                }
            }
            throw Error(e.pos, "record has no field '" + e.text + "'");
        }
        if (e.kind == Expr::Kind::Index) {
            ListMetaCacheEntry* meta = list_meta_for(*e.lhs);
            Value base = meta ? meta->base : gen_expr(*e.lhs);
            if (base.ty && base.ty->kind == Type::Kind::List) {
                auto pit = index_addr_cache_.find(&e);
                if (pit != index_addr_cache_.end()) {
                    if (owner)
                        *owner = base;
                    return Value{base.ty->elem, pit->second.s, true};
                }
            }
            Value idx = gen_expr(*e.rhs);
            Value wide = index_to_long(idx);
            if (!index_provably_in_bounds(*e.lhs, *e.rhs, base.ty))
                gen_index_bounds_check(base, wide, e.pos, meta ? &meta->len : nullptr, &idx);
            if (base.ty && base.ty->kind == Type::Kind::Bytes) {
                std::string addr = new_temp();
                emit(addr + " =l add " + base.s + ", " + std::to_string(kObjectHeader + 16));
                std::string final_addr = new_temp();
                emit(final_addr + " =l add " + addr + ", " + wide.s);
                return Value{t_u8(), final_addr, true};
            }
            if (!base.ty || base.ty->kind != Type::Kind::List)
                throw Error(e.pos, "index assignment requires a list or bytes");
            if (owner)
                *owner = base;
            size_t stride = list_element_size(base.ty->elem);
            std::string off = new_temp();
            emit(off + " =l mul " + wide.s + ", " + std::to_string(stride));
            std::string final_addr = new_temp();
            if (meta) {
                emit(final_addr + " =l add " + meta->data.s + ", " + off);
            } else {
                std::string addr = new_temp();
                emit(addr + " =l add " + base.s + ", " + std::to_string(kObjectHeader + 8));
                emit(final_addr + " =l add " + addr + ", " + off);
            }
            return Value{base.ty->elem, final_addr, true};
        }
        throw Error(e.pos, "invalid assignment target");
    }

    Value gen_match_builtin(Expr& e, const TypePtr& s) {
        DirectOption direct;
        bool use_direct = s->kind == Type::Kind::Option && e.lhs &&
                          !arms_have_literals(e.arms) && gen_direct_option(*e.lhs, direct);
        Value scrutinee;
        if (!use_direct)
            scrutinee = gen_expr(*e.lhs);
        Value tag = s->kind == Type::Kind::Enum
                        ? scrutinee
                        : (use_direct ? Value{t_i32(), direct.tag, true}
                                      : load_at(scrutinee, kObjectHeader, t_i32()));
        TypePtr rt = e.ty;
        bool want = rt && rt->kind != Type::Kind::Void;
        std::string slot;
        if (want)
            slot = alloc_slot(rt);
        std::string end = new_label("match.end");

        std::vector<std::string> labels(e.arms.size());
        std::string fallback;
        for (size_t i = 0; i < e.arms.size(); i++) {
            labels[i] = new_label("match.arm");
            if (e.arms[i].pat.wildcard && fallback.empty())
                fallback = labels[i];
        }
        bool has_wildcard = !fallback.empty();
        if (!has_wildcard)
            fallback = new_label("match.fail");

        for (size_t i = 0; i < e.arms.size(); i++) {
            if (e.arms[i].pat.wildcard)
                continue;
            std::string cmp = new_temp();
            emit(cmp + " =w ceqw " + tag.s + ", " +
                 std::to_string(builtin_pattern_tag(s, e.arms[i].pat)));
            Value condition = Value{t_bool(), cmp, true};
            if (!use_direct)
                condition = gen_pattern_literal_test(scrutinee, s, e.arms[i].pat, condition);
            std::string next = new_label("match.next");
            emit("jnz " + condition.s + ", " + labels[i] + ", " + next);
            blocks_[cur_].terminated = true;
            start_block(next);
        }
        jump(fallback);

        for (size_t i = 0; i < e.arms.size(); i++) {
            start_block(labels[i]);
            push_scope();
            if (!e.arms[i].pat.wildcard) {
                for (size_t j = 0; j < e.arms[i].pat.binders.size(); j++) {
                    const std::string& name = e.arms[i].pat.binders[j];
                    if (name == "_")
                        continue;
                    TypePtr bt = e.arms[i].pat.binder_types[j];
                    Value bound = use_direct
                                      ? coerce(direct.value, bt)
                                      : load_at(scrutinee, kObjectHeader + 8, bt);
                    declare_local(name, bt, bound);
                }
            }
            Value bv = gen_branch_value(*e.arms[i].body, want);
            if (!terminated()) {
                if (want) {
                    bv = coerce(bv, rt);
                    store_local(Local{rt, slot, -1}, bv);
                }
                jump(end);
            }
            pop_scope();
        }
        if (!has_wildcard) {
            // Sema rejects non-exhaustive matches, so this fallback is
            // unreachable; route it to an environmental trap rather than a
            // contract panic.
            start_block(fallback);
            emit("hlt");
            blocks_[cur_].terminated = true;
        }
        start_block(end);
        if (want)
            return load_slot(slot, rt);
        return Value{};
    }

    Value gen_construct_expr(Expr& e, std::vector<Value> args) {
        TypePtr sum = e.ctor_type;
        const Variant& v = *e.ctor_variant;
        FieldLayout lay = layout_fields(v.fields, 8);
        size_t payload = sum_payload_size(sum);
        Value obj = alloc_object(payload, sum_pointer_offsets(sum));
        zero_object_payload(obj, payload);
        store_at(obj, kObjectHeader, Value{t_i32(), std::to_string(e.ctor_index), true}, t_i32());
        for (size_t i = 0; i < args.size(); i++)
            store_at(obj, kObjectHeader + lay.offsets[i], args[i], v.fields[i].type);
        return Value{sum, obj.s, true};
    }

    Value gen_construct(const std::string& name, std::vector<Value> args) {
        auto it = ctors_.find(name);
        if (it == ctors_.end())
            throw Error(Pos{}, "unknown constructor '" + name + "'");
        const TypePtr& sum = it->second.sum;
        const Variant& v = *it->second.variant;
        size_t index = 0;
        for (size_t i = 0; i < sum->variants.size(); i++)
            if (&sum->variants[i] == &v)
                index = i;
        FieldLayout lay = layout_fields(v.fields, 8);
        size_t payload = sum_payload_size(sum);
        Value obj = alloc_object(payload, sum_pointer_offsets(sum));
        zero_object_payload(obj, payload);
        store_at(obj, kObjectHeader, Value{t_i32(), std::to_string(index), true}, t_i32());
        for (size_t i = 0; i < args.size(); i++)
            store_at(obj, kObjectHeader + lay.offsets[i], args[i], v.fields[i].type);
        return Value{sum, obj.s, true};
    }

    Value gen_record_lit(Expr& e, std::vector<Value> args) {
        TypePtr rt = e.ty;
        if (!rt || (!rt->refinement && rt->kind != Type::Kind::Record &&
                    rt->kind != Type::Kind::ExternRecord)) {
            auto it = types_.find(e.text);
            if (it == types_.end())
                throw Error(e.pos, "unknown record type '" + e.text + "'");
            rt = it->second;
        }
        if (rt->refinement) {
            if (args.size() != 1)
                throw Error(e.pos,
                            "refinement type '" + type_name(rt) + "' expects exactly one value");
            Value v = coerce(args[0], unrefined(rt));
            return Value{rt, v.s, v.valid};
        }
        if (rt->kind == Type::Kind::ExternRecord) {
            CLayout lay = c_layout(rt);
            Value obj = alloc_stack(lay.size);
            for (size_t i = 0; i < e.args.size(); i++) {
                for (size_t j = 0; j < rt->fields.size(); j++) {
                    if (rt->fields[j].name == e.names[i]) {
                        store_c_field(obj, lay.offsets[j], args[i], rt->fields[j].type);
                        break;
                    }
                }
            }
            return Value{rt, obj.s, true};
        }
        FieldLayout lay = layout_fields(rt->fields, 0);
        Value obj = alloc_object(align_up(lay.size, 8), field_pointer_offsets(rt->fields, 0));
        for (size_t i = 0; i < e.args.size(); i++) {
            for (size_t j = 0; j < rt->fields.size(); j++) {
                if (rt->fields[j].name == e.names[i]) {
                    store_at(obj, kObjectHeader + lay.offsets[j], args[i], rt->fields[j].type);
                    break;
                }
            }
        }
        return Value{rt, obj.s, true};
    }

    Value gen_record_lit(Expr& e) {
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(gen_expr(*a));
        return gen_record_lit(e, std::move(args));
    }

    Value gen_list_lit(Expr& e) {
        TypePtr lt = e.ty;
        TypePtr elem = lt->elem;
        size_t stride = list_element_size(elem);
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(gen_expr(*a));
        size_t payload = align_up(8 + args.size() * stride, 8);
        Value obj = alloc_object(payload);
        if (trace_slot(elem))
            mark_list_scan(obj);
        store_at(obj, kObjectHeader, Value{t_i32(), std::to_string(args.size()), true}, t_i32());
        store_at(obj, kObjectHeader + 4, Value{t_i32(), std::to_string(args.size()), true},
                 t_i32());
        for (size_t i = 0; i < args.size(); i++) {
            Value v = coerce(args[i], elem);
            std::string addr = new_temp();
            emit(addr + " =l add " + obj.s + ", " +
                 std::to_string(kObjectHeader + 8 + i * stride));
            emit("store" + list_store_suffix(elem) + " " + v.s + ", " + addr);
        }
        return Value{lt, obj.s, true};
    }

    Value gen_field(Expr& e) {
        if (e.lhs->kind == Expr::Kind::Var) {
            auto it = types_.find(e.lhs->text);
            if (it != types_.end() && it->second->kind == Type::Kind::Enum) {
                auto& variants = it->second->variants;
                for (size_t i = 0; i < variants.size(); i++)
                    if (variants[i].name == e.text)
                        return Value{it->second, std::to_string(i), true};
                throw Error(e.pos, "enum has no variant '" + e.text + "'");
            }
        }
        Value base = gen_expr(*e.lhs);
        if (base.ty->kind == Type::Kind::List && e.text == "len")
            return load_at(base, kObjectHeader, t_i32());
        if (base.ty->kind == Type::Kind::List && e.text == "capacity")
            return load_at(base, kObjectHeader + 4, t_i32());
        if (base.ty->kind == Type::Kind::Map && e.text == "len")
            return load_at(base, kObjectHeader, t_i32());
        if (base.ty->kind == Type::Kind::Bytes && e.text == "len")
            return load_at(base, kObjectHeader, t_u64());
        if (base.ty->kind == Type::Kind::Str && e.text == "len") {
            std::string t = new_temp();
            emit(t + " =l call $haze_str_len(l " + base.s + ")");
            return Value{t_u64(), t, true};
        }
        if (base.ty->kind == Type::Kind::ExternRecord) {
            CLayout lay = c_layout(base.ty);
            for (size_t i = 0; i < base.ty->fields.size(); i++)
                if (base.ty->fields[i].name == e.text)
                    return load_c_field(base, lay.offsets[i], base.ty->fields[i].type);
            throw Error(e.pos, "extern type has no field '" + e.text + "'");
        }
        if (base.ty->kind != Type::Kind::Record)
            throw Error(e.pos, "field access requires a record");
        const TypePtr& rt = base.ty;
        FieldLayout lay = layout_fields(rt->fields, 0);
        for (size_t i = 0; i < rt->fields.size(); i++)
            if (rt->fields[i].name == e.text)
                return load_at(base, kObjectHeader + lay.offsets[i], rt->fields[i].type);
        throw Error(e.pos, "record '" + type_name(rt) + "' has no field '" + e.text + "'");
    }

    bool expr_local_key(const Expr& e, std::string& key) {
        if (e.kind != Expr::Kind::Var)
            return false;
        Local* l = lookup_local(e.text);
        if (!l)
            return false;
        key = l->slot;
        return true;
    }

    RangeInfo analyze_range(const Expr& e, int depth = 0) {
        RangeInfo r;
        if (depth > 64)
            return r;
        if (e.kind == Expr::Kind::Int) {
            long long v = e.unsigned_literal ? static_cast<long long>(e.uval) : e.ival;
            r.lower_known = true;
            r.lower = v;
            r.upper_known = true;
            r.upper_coeff = 0;
            r.upper_offset = v;
            return r;
        }
        if (e.kind == Expr::Kind::Var) {
            std::string key;
            if (expr_local_key(e, key)) {
                auto it = var_ranges_.find(key);
                if (it != var_ranges_.end())
                    return it->second;
            }
            return r;
        }
        if (e.kind == Expr::Kind::Cast && e.lhs)
            return analyze_range(*e.lhs, depth + 1);
        if (e.kind == Expr::Kind::Field && e.text == "len" && e.lhs) {
            std::string key;
            if (expr_local_key(*e.lhs, key)) {
                r.lower_known = true;
                r.lower = 0;
                r.upper_known = true;
                r.upper_coeff = 1;
                r.upper_len_key = key;
                r.upper_offset = 0;
            }
            return r;
        }
        if (e.kind == Expr::Kind::Unary && e.lhs && e.op == "-") {
            RangeInfo a = analyze_range(*e.lhs, depth + 1);
            if (a.lower_known && a.upper_known && a.upper_coeff == 0) {
                r.lower_known = true;
                r.lower = -a.upper_offset;
                r.upper_known = true;
                r.upper_coeff = 0;
                r.upper_offset = -a.lower;
            }
            return r;
        }
        if (e.kind != Expr::Kind::Binary || !e.lhs || !e.rhs)
            return r;
        RangeInfo a = analyze_range(*e.lhs, depth + 1);
        RangeInfo b = analyze_range(*e.rhs, depth + 1);
        auto add_upper = [](const RangeInfo& x, const RangeInfo& y, RangeInfo& out) {
            if (!x.upper_known || !y.upper_known)
                return;
            if (x.upper_coeff && y.upper_coeff && x.upper_len_key != y.upper_len_key)
                return;
            out.upper_known = true;
            out.upper_coeff = x.upper_coeff + y.upper_coeff;
            out.upper_len_key = x.upper_coeff ? x.upper_len_key : y.upper_len_key;
            out.upper_offset = x.upper_offset + y.upper_offset;
        };
        if (e.op == "+") {
            if (a.lower_known && b.lower_known) {
                r.lower_known = true;
                r.lower = a.lower + b.lower;
            }
            add_upper(a, b, r);
            return r;
        }
        if (e.op == "-") {
            if (a.lower_known && b.upper_known && b.upper_coeff == 0) {
                r.lower_known = true;
                r.lower = a.lower - b.upper_offset;
            }
            if (a.upper_known && b.lower_known) {
                r.upper_known = true;
                r.upper_coeff = a.upper_coeff;
                r.upper_len_key = a.upper_len_key;
                r.upper_offset = a.upper_offset - b.lower;
            }
            return r;
        }
        if (e.op == "*") {
            auto exact_const = [](const RangeInfo& x, long long& v) {
                if (x.lower_known && x.upper_known && x.upper_coeff == 0 &&
                    x.lower == x.upper_offset) {
                    v = x.lower;
                    return true;
                }
                return false;
            };
            long long ca = 0, cb = 0;
            bool a_const = exact_const(a, ca);
            bool b_const = exact_const(b, cb);
            if (a_const && b_const) {
                r.lower_known = true;
                r.lower = ca * cb;
                r.upper_known = true;
                r.upper_coeff = 0;
                r.upper_offset = ca * cb;
                return r;
            }
            const RangeInfo* varying = nullptr;
            long long factor = 0;
            if (a_const && cb >= 0) {
                varying = &b;
                factor = ca;
            } else if (b_const && ca >= 0) {
                varying = &a;
                factor = cb;
            }
            if (!varying)
                return r;
            if (varying->lower_known) {
                r.lower_known = true;
                r.lower = varying->lower * factor;
            }
            if (varying->upper_known) {
                r.upper_known = true;
                r.upper_coeff = varying->upper_coeff * factor;
                r.upper_len_key = varying->upper_len_key;
                r.upper_offset = varying->upper_offset * factor;
            }
            return r;
        }
        return r;
    }

    bool const_int_expr(const Expr& e, long long& value) {
        if (e.kind == Expr::Kind::Int && !e.unsigned_literal) {
            value = e.ival;
            return true;
        }
        if (e.kind == Expr::Kind::Unary && e.op == "-" && e.lhs) {
            if (!const_int_expr(*e.lhs, value))
                return false;
            value = -value;
            return true;
        }
        if (e.kind == Expr::Kind::Binary && e.lhs && e.rhs &&
            (e.op == "+" || e.op == "-" || e.op == "*")) {
            long long a = 0, b = 0;
            if (!const_int_expr(*e.lhs, a) || !const_int_expr(*e.rhs, b))
                return false;
            if (e.op == "+")
                return !__builtin_add_overflow(a, b, &value);
            if (e.op == "-")
                return !__builtin_sub_overflow(a, b, &value);
            if (__builtin_mul_overflow(a, b, &value))
                return false;
            return true;
        }
        return false;
    }

    bool affine_in_slot(const Expr& e, const std::string& slot, long long& coeff) {
        coeff = 0;
        switch (e.kind) {
        case Expr::Kind::Int:
            return !e.unsigned_literal;
        case Expr::Kind::Var: {
            Local* l = lookup_local(e.text);
            if (!l)
                return false;
            coeff = l->slot == slot ? 1 : 0;
            return true;
        }
        case Expr::Kind::Cast:
            return false;
        case Expr::Kind::Unary: {
            if (e.op != "-" || !e.lhs || !affine_in_slot(*e.lhs, slot, coeff))
                return false;
            coeff = -coeff;
            return true;
        }
        case Expr::Kind::Field:
            return false;
        case Expr::Kind::Binary: {
            long long a = 0, b = 0;
            if (!e.lhs || !e.rhs || !affine_in_slot(*e.lhs, slot, a) ||
                !affine_in_slot(*e.rhs, slot, b))
                return false;
            if (e.op == "+" || e.op == "-") {
                if (e.op == "+")
                    return !__builtin_add_overflow(a, b, &coeff);
                return !__builtin_sub_overflow(a, b, &coeff);
            }
            if (e.op != "*")
                return false;
            long long ca = 0, cb = 0;
            bool a_const = const_int_expr(*e.lhs, ca);
            bool b_const = const_int_expr(*e.rhs, cb);
            if (a_const && b_const) {
                coeff = 0;
                return true;
            }
            if (a_const)
                return !__builtin_mul_overflow(ca, b, &coeff);
            if (b_const)
                return !__builtin_mul_overflow(cb, a, &coeff);
            return false;
        }
        default:
            return false;
        }
    }

    bool loop_affine_step(const Expr& e, const std::string& slot, long long& coeff) {
        coeff = 0;
        switch (e.kind) {
        case Expr::Kind::Int:
            return !e.unsigned_literal;
        case Expr::Kind::Var: {
            Local* l = lookup_local(e.text);
            if (!l || l->slot != slot)
                return false;
            coeff = 1;
            return true;
        }
        case Expr::Kind::Unary: {
            if (e.op != "-" || !e.lhs)
                return false;
            long long inner = 0;
            if (!loop_affine_step(*e.lhs, slot, inner))
                return false;
            return !__builtin_sub_overflow(0LL, inner, &coeff);
        }
        case Expr::Kind::Binary: {
            if (!e.lhs || !e.rhs)
                return false;
            long long a = 0, b = 0;
            if (e.op == "+" || e.op == "-") {
                if (!loop_affine_step(*e.lhs, slot, a) || !loop_affine_step(*e.rhs, slot, b))
                    return false;
                if (e.op == "+")
                    return !__builtin_add_overflow(a, b, &coeff);
                return !__builtin_sub_overflow(a, b, &coeff);
            }
            if (e.op != "*")
                return false;
            long long constant = 0;
            if (const_int_expr(*e.lhs, constant) && loop_affine_step(*e.rhs, slot, b))
                return !__builtin_mul_overflow(constant, b, &coeff);
            if (const_int_expr(*e.rhs, constant) && loop_affine_step(*e.lhs, slot, a))
                return !__builtin_mul_overflow(constant, a, &coeff);
            return false;
        }
        default:
            return false;
        }
    }

    void collect_affine_expr(Expr& e, const std::string& slot,
                             std::vector<std::pair<Expr*, long long>>& out) {
        long long coeff = 0;
        if (e.kind == Expr::Kind::Binary && (e.op == "+" || e.op == "-" || e.op == "*") &&
            loop_affine_step(e, slot, coeff) && (coeff > 1 || coeff < -1)) {
            out.push_back({&e, coeff});
            return;
        }
        if (e.kind == Expr::Kind::Lambda)
            return;
        if (e.lhs)
            collect_affine_expr(*e.lhs, slot, out);
        if (e.rhs)
            collect_affine_expr(*e.rhs, slot, out);
        if (e.cond)
            collect_affine_expr(*e.cond, slot, out);
        if (e.then_e)
            collect_affine_expr(*e.then_e, slot, out);
        if (e.else_e)
            collect_affine_expr(*e.else_e, slot, out);
        if (e.arrow)
            collect_affine_expr(*e.arrow, slot, out);
        for (auto& a : e.args)
            if (a)
                collect_affine_expr(*a, slot, out);
        for (auto& arm : e.arms)
            if (arm.body)
                collect_affine_expr(*arm.body, slot, out);
    }

    void collect_affine_block(Block& b, const std::string& slot,
                              std::vector<std::pair<Expr*, long long>>& out) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::ForRange || s->kind == Stmt::Kind::ForIn ||
                s->kind == Stmt::Kind::ForCond)
                continue;
            if (s->expr)
                collect_affine_expr(*s->expr, slot, out);
            if (s->rhs)
                collect_affine_expr(*s->rhs, slot, out);
            if (s->cond)
                collect_affine_expr(*s->cond, slot, out);
            if (s->lo)
                collect_affine_expr(*s->lo, slot, out);
            if (s->hi)
                collect_affine_expr(*s->hi, slot, out);
            if (s->block)
                collect_affine_block(*s->block, slot, out);
        }
    }

    void advance_affine_cache() {
        if (affine_marks_.empty())
            return;
        size_t begin = affine_marks_.back();
        for (size_t i = begin; i < affine_entries_.size(); i++) {
            auto entry = affine_cache_.find(affine_entries_[i]);
            if (entry == affine_cache_.end())
                continue;
            const AffineInfo& info = entry->second;
            Value v = load_slot(info.slot, info.ty);
            std::string next = new_temp();
            emit(next + " =" + qbe_type(info.ty) + " add " + v.s + ", " +
                 std::to_string(info.step));
            emit("store" + store_suffix(info.ty) + " " + next + ", " + info.slot);
        }
    }

    bool bound_expr_supported(const Expr& e) {
        switch (e.kind) {
        case Expr::Kind::Int:
            return !e.unsigned_literal;
        case Expr::Kind::Var: {
            Local* l = lookup_local(e.text);
            return l && is_int(l->ty);
        }
        case Expr::Kind::Unary:
            return e.op == "-" && e.lhs && bound_expr_supported(*e.lhs);
        case Expr::Kind::Binary:
            return (e.op == "+" || e.op == "-" || e.op == "*") && e.lhs && e.rhs &&
                   bound_expr_supported(*e.lhs) && bound_expr_supported(*e.rhs);
        default:
            return false;
        }
    }

    bool expr_rebinds_list(const Expr& e) {
        if (e.kind == Expr::Kind::Assign && e.lhs && e.lhs->ty &&
            e.lhs->ty->kind == Type::Kind::List)
            return true;
        if (e.kind == Expr::Kind::Lambda)
            return false;
        if (e.lhs && expr_rebinds_list(*e.lhs))
            return true;
        if (e.rhs && expr_rebinds_list(*e.rhs))
            return true;
        if (e.cond && expr_rebinds_list(*e.cond))
            return true;
        if (e.then_e && expr_rebinds_list(*e.then_e))
            return true;
        if (e.else_e && expr_rebinds_list(*e.else_e))
            return true;
        if (e.arrow && expr_rebinds_list(*e.arrow))
            return true;
        for (auto& a : e.args)
            if (a && expr_rebinds_list(*a))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_rebinds_list(*arm.body))
                return true;
        if (e.block && block_rebinds_list(*e.block))
            return true;
        return false;
    }

    bool block_rebinds_list(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Assign && s->expr && s->expr->ty &&
                s->expr->ty->kind == Type::Kind::List)
                return true;
            if (s->expr && expr_rebinds_list(*s->expr))
                return true;
            if (s->rhs && expr_rebinds_list(*s->rhs))
                return true;
            if (s->cond && expr_rebinds_list(*s->cond))
                return true;
            if (s->lo && expr_rebinds_list(*s->lo))
                return true;
            if (s->hi && expr_rebinds_list(*s->hi))
                return true;
            if (s->block && block_rebinds_list(*s->block))
                return true;
        }
        return false;
    }

    bool expr_stores_managed_element(const Expr& e) {
        if (e.kind == Expr::Kind::Assign && e.lhs && e.lhs->kind == Expr::Kind::Index &&
            e.lhs->lhs && e.lhs->lhs->ty && e.lhs->lhs->ty->kind == Type::Kind::List &&
            is_managed(e.lhs->lhs->ty->elem))
            return true;
        if (e.kind == Expr::Kind::Lambda)
            return false;
        if (e.lhs && expr_stores_managed_element(*e.lhs))
            return true;
        if (e.rhs && expr_stores_managed_element(*e.rhs))
            return true;
        if (e.cond && expr_stores_managed_element(*e.cond))
            return true;
        if (e.then_e && expr_stores_managed_element(*e.then_e))
            return true;
        if (e.else_e && expr_stores_managed_element(*e.else_e))
            return true;
        for (auto& a : e.args)
            if (a && expr_stores_managed_element(*a))
                return true;
        if (e.block && block_stores_managed_element(*e.block))
            return true;
        return false;
    }

    bool block_stores_managed_element(const Block& b) {
        for (auto& s : b.stmts) {
            // Managed element stores insert a write barrier, and an
            // overflowing remembered set can collect from inside the store.
            if (s->kind == Stmt::Kind::Assign && s->expr &&
                s->expr->kind == Expr::Kind::Index && s->expr->lhs &&
                s->expr->lhs->ty && s->expr->lhs->ty->kind == Type::Kind::List &&
                is_managed(s->expr->lhs->ty->elem))
                return true;
            if (s->expr && expr_stores_managed_element(*s->expr))
                return true;
            if (s->rhs && expr_stores_managed_element(*s->rhs))
                return true;
            if (s->cond && expr_stores_managed_element(*s->cond))
                return true;
            if (s->lo && expr_stores_managed_element(*s->lo))
                return true;
            if (s->hi && expr_stores_managed_element(*s->hi))
                return true;
            if (s->block && block_stores_managed_element(*s->block))
                return true;
        }
        return false;
    }

    void prepare_loop_list_cache(Stmt& s,
                                 std::unordered_map<std::string, ListMetaCacheEntry>& saved) {
        saved = list_meta_cache_;
        if (!s.block || block_may_alloc(*s.block, fn_->name) ||
            block_rebinds_list(*s.block) || block_declares_managed(*s.block) ||
            block_stores_managed_element(*s.block))
            return;
        if (s.cond && (expr_may_alloc(*s.cond, fn_->name) || expr_rebinds_list(*s.cond)))
            return;
        std::vector<Expr*> indexes;
        block_collect_index_exprs(*s.block, indexes);
        if (s.cond)
            collect_index_exprs(*s.cond, indexes);
        for (Expr* idx : indexes) {
            if (!idx->lhs || idx->lhs->kind != Expr::Kind::Var)
                continue;
            Local* l = lookup_local(idx->lhs->text);
            if (!l || !l->ty || l->ty->kind != Type::Kind::List)
                continue;
            std::string key;
            if (!expr_local_key(*idx->lhs, key) || list_meta_cache_.count(key))
                continue;
            Value base = load_slot(l->slot, l->ty);
            std::string data = new_temp();
            emit(data + " =l add " + base.s + ", " +
                 std::to_string(kObjectHeader + 8));
            Value len = load_at(base, kObjectHeader, t_i32());
            list_meta_cache_[key] = ListMetaCacheEntry{base, Value{t_i64(), data, true}, len};
        }
    }

    ListMetaCacheEntry* list_meta_for(const Expr& base_expr) {
        std::string key;
        if (!expr_local_key(base_expr, key))
            return nullptr;
        auto it = list_meta_cache_.find(key);
        if (it == list_meta_cache_.end())
            return nullptr;
        return &it->second;
    }

    Value gen_bound_expr(const Expr& e, const std::string& slot, const Value& subst) {
        switch (e.kind) {
        case Expr::Kind::Int:
            return Value{e.ty ? e.ty : t_i32(), std::to_string(e.ival), true};
        case Expr::Kind::Var: {
            Local* l = lookup_local(e.text);
            if (!l)
                return {};
            if (l->slot == slot)
                return coerce(subst, l->ty);
            return load_slot(l->slot, l->ty);
        }
        case Expr::Kind::Unary: {
            Value v = gen_bound_expr(*e.lhs, slot, subst);
            if (!v.valid)
                return {};
            TypePtr ty = e.operand_type ? e.operand_type : e.ty;
            v = coerce(v, ty);
            std::string t = new_temp();
            emit(t + " =" + qbe_type(ty) + " sub 0, " + v.s);
            return Value{ty, t, true};
        }
        case Expr::Kind::Binary: {
            Value a = gen_bound_expr(*e.lhs, slot, subst);
            Value b = gen_bound_expr(*e.rhs, slot, subst);
            if (!a.valid || !b.valid)
                return {};
            TypePtr ty = e.operand_type ? e.operand_type : e.ty;
            a = coerce(a, ty);
            b = coerce(b, ty);
            std::string ins = e.op == "+" ? "add" : (e.op == "-" ? "sub" : "mul");
            std::string t = new_temp();
            emit(t + " =" + qbe_type(ty) + " " + ins + " " + a.s + ", " + b.s);
            return Value{ty, t, true};
        }
        default:
            return {};
        }
    }

    bool expr_bounds_versionable(const Expr& e) {
        if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Lambda ||
            e.kind == Expr::Kind::Match || e.kind == Expr::Kind::List ||
            e.kind == Expr::Kind::RecordLit || e.kind == Expr::Kind::Interp)
            return false;
        if (e.kind == Expr::Kind::Block && e.block) {
            for (auto& s : e.block->stmts)
                if (!stmt_bounds_versionable(*s))
                    return false;
        }
        if (e.lhs && !expr_bounds_versionable(*e.lhs))
            return false;
        if (e.rhs && !expr_bounds_versionable(*e.rhs))
            return false;
        if (e.cond && !expr_bounds_versionable(*e.cond))
            return false;
        if (e.then_e && !expr_bounds_versionable(*e.then_e))
            return false;
        if (e.else_e && !expr_bounds_versionable(*e.else_e))
            return false;
        for (auto& a : e.args)
            if (a && !expr_bounds_versionable(*a))
                return false;
        return true;
    }

    bool stmt_bounds_versionable(const Stmt& s) {
        switch (s.kind) {
        case Stmt::Kind::Assign:
            if (!s.expr)
                return false;
            if (s.expr->kind == Expr::Kind::Var) {
                // Rebinding a list (or any managed value) can move or resize
                // the backing store, so it forbids unchecked indexing.  Plain
                // scalar updates such as an accumulator do not affect list
                // bounds and are safe to keep inside a versioned loop.
                Local* l = lookup_local(s.expr->text);
                if (!l || (l->ty && l->ty->kind == Type::Kind::List))
                    return false;
                return s.rhs && expr_bounds_versionable(*s.rhs);
            }
            return expr_bounds_versionable(*s.expr) && s.rhs && expr_bounds_versionable(*s.rhs);
        case Stmt::Kind::Expr:
            return s.expr && expr_bounds_versionable(*s.expr);
        case Stmt::Kind::Block: {
            if (!s.block)
                return true;
            for (auto& inner : s.block->stmts)
                if (!stmt_bounds_versionable(*inner))
                    return false;
            return true;
        }
        default:
            return false;
        }
    }

    bool block_bounds_versionable(const Block& b) {
        if (b.stmts.empty())
            return false;
        for (auto& s : b.stmts)
            if (!stmt_bounds_versionable(*s))
                return false;
        return true;
    }

    void collect_index_exprs(Expr& e, std::vector<Expr*>& out) {
        if (e.kind == Expr::Kind::Index)
            out.push_back(&e);
        if (e.lhs)
            collect_index_exprs(*e.lhs, out);
        if (e.rhs)
            collect_index_exprs(*e.rhs, out);
        if (e.cond)
            collect_index_exprs(*e.cond, out);
        if (e.then_e)
            collect_index_exprs(*e.then_e, out);
        if (e.else_e)
            collect_index_exprs(*e.else_e, out);
        for (auto& a : e.args)
            if (a)
                collect_index_exprs(*a, out);
        for (auto& arm : e.arms)
            if (arm.body)
                collect_index_exprs(*arm.body, out);
        if (e.block)
            for (auto& s : e.block->stmts) {
                if (s->expr)
                    collect_index_exprs(*s->expr, out);
                if (s->rhs)
                    collect_index_exprs(*s->rhs, out);
                if (s->cond)
                    collect_index_exprs(*s->cond, out);
                if (s->lo)
                    collect_index_exprs(*s->lo, out);
                if (s->hi)
                    collect_index_exprs(*s->hi, out);
            }
    }

    void block_collect_index_exprs(Block& b, std::vector<Expr*>& out) {
        for (auto& s : b.stmts) {
            if (s->expr)
                collect_index_exprs(*s->expr, out);
            if (s->rhs)
                collect_index_exprs(*s->rhs, out);
            if (s->cond)
                collect_index_exprs(*s->cond, out);
            if (s->lo)
                collect_index_exprs(*s->lo, out);
            if (s->hi)
                collect_index_exprs(*s->hi, out);
            if (s->block)
                block_collect_index_exprs(*s->block, out);
        }
    }

    std::string expr_key(const Expr& e, int depth = 0) {
        if (depth > 64)
            return {};
        if (e.kind == Expr::Kind::Int)
            return "i" +
                   std::to_string(e.unsigned_literal ? static_cast<long long>(e.uval) : e.ival);
        if (e.kind == Expr::Kind::Var) {
            std::string key;
            if (expr_local_key(e, key))
                return "v" + key;
            return {};
        }
        if (e.kind == Expr::Kind::Cast && e.lhs)
            return "c(" + expr_key(*e.lhs, depth + 1) + ")";
        if (e.kind == Expr::Kind::Unary && e.lhs) {
            std::string a = expr_key(*e.lhs, depth + 1);
            return a.empty() ? a : "u" + e.op + "(" + a + ")";
        }
        if (e.kind == Expr::Kind::Field && e.lhs) {
            std::string a = expr_key(*e.lhs, depth + 1);
            return a.empty() ? a : "f" + e.text + "(" + a + ")";
        }
        if (e.kind == Expr::Kind::Binary && e.lhs && e.rhs) {
            std::string a = expr_key(*e.lhs, depth + 1);
            std::string b = expr_key(*e.rhs, depth + 1);
            if (a.empty() || b.empty())
                return {};
            return "b" + e.op + "(" + a + "," + b + ")";
        }
        return {};
    }

    std::string index_cache_key(const Expr& base, const Expr& index) {
        std::string bkey, ikey;
        if (!expr_local_key(base, bkey))
            return {};
        ikey = expr_key(index);
        if (ikey.empty())
            return {};
        return bkey + "|" + ikey;
    }

    bool index_provably_in_bounds(const Expr& base_expr, const Expr& index_expr,
                                  const TypePtr& base_ty) {
        if (bounds_prechecked_.count(&index_expr))
            return true;
        if (!base_ty || base_ty->kind != Type::Kind::List)
            return false;
        std::string key;
        if (!expr_local_key(base_expr, key))
            return false;
        RangeInfo r = analyze_range(index_expr);
        return r.lower_known && r.lower >= 0 && r.upper_known && r.upper_coeff == 1 &&
               r.upper_len_key == key && r.upper_offset <= -1;
    }

    Value index_to_long(Value v) {
        if (qbe_type(v.ty) == "l")
            return Value{t_i64(), v.s, true};
        std::string t = new_temp();
        emit(t + " =l " + (is_unsigned_int(v.ty) ? "extuw " : "extsw ") + v.s);
        return Value{t_i64(), t, true};
    }

    void gen_index_bounds_check(const Value& base, const Value& index, const Pos& pos,
                                const Value* cached_len = nullptr,
                                const Value* narrow_index = nullptr) {
        if (!base.ty)
            return;
        Value len;
        Value raw32;
        if (base.ty->kind == Type::Kind::List) {
            raw32 = cached_len ? *cached_len : load_at(base, kObjectHeader, t_i32());
            std::string wide = new_temp();
            emit(wide + " =l extsw " + raw32.s);
            len = Value{t_i64(), wide, true};
        } else if (base.ty->kind == Type::Kind::Bytes) {
            len = load_at(base, kObjectHeader, t_u64());
        } else if (base.ty->kind == Type::Kind::Str) {
            std::string wide = new_temp();
            emit(wide + " =l call $haze_str_len(l " + base.s + ")");
            len = Value{t_u64(), wide, true};
        } else {
            return;
        }

        // A single unsigned compare rejects negative indices (which appear as
        // very large unsigned values) and indices past the end, halving the
        // work of the hot path compared to separate signed checks.
        std::string bad = new_temp();
        if (narrow_index && qbe_type(narrow_index->ty) == "w" &&
            base.ty->kind == Type::Kind::List)
            emit(bad + " =w cugew " + narrow_index->s + ", " + raw32.s);
        else
            emit(bad + " =w cugel " + index.s + ", " + len.s);
        std::string ok = new_label("index.ok");
        std::string fail = new_label("index.fail");
        branch(Value{t_bool(), bad, true}, fail, ok);
        start_block(fail);
        index_oob_fail();
        start_block(ok);
    }

    // An unproven index is a compile error from the verifier.  Should an
    // out-of-range access survive to codegen (external input through FFI
    // with no contract), the fault is environmental: there is no contract
    // failure to report and no value to return, so trap.
    void index_oob_fail() {
        emit("hlt");
        blocks_[cur_].terminated = true;
    }

    Value gen_index(Expr& e) {
        ListMetaCacheEntry* meta = list_meta_for(*e.lhs);
        Value base = meta ? meta->base : gen_expr(*e.lhs);
        if (base.ty && base.ty->kind == Type::Kind::Map) {
            Value map = root_temp(base);
            Value idx = gen_expr(*e.rhs);
            return gen_map_index_read(map, idx, e);
        }
        Value idx = gen_expr(*e.rhs);
        std::string cache_key = index_cache_key(*e.lhs, *e.rhs);
        if (!cache_key.empty()) {
            auto it = index_cache_.find(cache_key);
            if (it != index_cache_.end())
                return it->second;
        }
        if (base.ty && base.ty->kind == Type::Kind::List) {
            auto pit = index_addr_cache_.find(&e);
            if (pit != index_addr_cache_.end()) {
                Value result = load_list_element(pit->second.s, base.ty->elem);
                if (!cache_key.empty())
                    index_cache_[cache_key] = result;
                return result;
            }
        }
        Value wide = index_to_long(idx);
        if (!index_provably_in_bounds(*e.lhs, *e.rhs, base.ty))
            gen_index_bounds_check(base, wide, e.pos, meta ? &meta->len : nullptr, &idx);
        if (base.ty->kind == Type::Kind::Str || base.ty->kind == Type::Kind::Bytes) {
            std::string addr = new_temp();
            if (base.ty->kind == Type::Kind::Bytes) {
                emit(addr + " =l add " + base.s + ", " + std::to_string(kObjectHeader + 16));
            } else {
                emit(addr + " =l call $haze_str_data(l " + base.s + ")");
            }
            std::string final_addr = new_temp();
            emit(final_addr + " =l add " + addr + ", " + wide.s);
            std::string t = new_temp();
            emit(t + " =w loadub " + final_addr);
            Value result{t_u8(), t, true};
            if (!cache_key.empty())
                index_cache_[cache_key] = result;
            return result;
        }
        TypePtr elem = base.ty->elem;
        size_t stride = list_element_size(elem);
        std::string off = new_temp();
        emit(off + " =l mul " + wide.s + ", " + std::to_string(stride));
        std::string final_addr = new_temp();
        if (meta) {
            emit(final_addr + " =l add " + meta->data.s + ", " + off);
        } else {
            std::string addr = new_temp();
            emit(addr + " =l add " + base.s + ", " + std::to_string(kObjectHeader + 8));
            emit(final_addr + " =l add " + addr + ", " + off);
        }
        Value result = load_list_element(final_addr, elem);
        if (!cache_key.empty())
            index_cache_[cache_key] = result;
        return result;
    }

    Value gen_match(Expr& e) {
        if (e.lhs->ty &&
            (e.lhs->ty->kind == Type::Kind::Option || e.lhs->ty->kind == Type::Kind::Result ||
             e.lhs->ty->kind == Type::Kind::Enum))
            return gen_match_builtin(e, e.lhs->ty);
        Value scrutinee = gen_expr(*e.lhs);
        Value tag = load_at(scrutinee, kObjectHeader, t_i32());
        TypePtr rt = e.ty;
        bool want = rt && rt->kind != Type::Kind::Void;
        std::string slot;
        if (want)
            slot = alloc_slot(rt);
        std::string end = new_label("match.end");

        std::vector<std::string> labels(e.arms.size());
        std::string fallback;
        for (size_t i = 0; i < e.arms.size(); i++) {
            labels[i] = new_label("match.arm");
            if (e.arms[i].pat.wildcard && fallback.empty())
                fallback = labels[i];
        }
        bool has_wildcard = !fallback.empty();
        if (!has_wildcard)
            fallback = new_label("match.fail");

        for (size_t i = 0; i < e.arms.size(); i++) {
            if (e.arms[i].pat.wildcard)
                continue;
            size_t index = 0;
            std::string pattern_name = pattern_variant_name(e.arms[i].pat);
            for (size_t k = 0; k < e.lhs->ty->variants.size(); k++)
                if (e.lhs->ty->variants[k].name == pattern_name)
                    index = k;
            std::string cmp = new_temp();
            emit(cmp + " =w ceqw " + tag.s + ", " + std::to_string(index));
            Value condition = Value{t_bool(), cmp, true};
            condition = gen_pattern_literal_test(scrutinee, e.lhs->ty, e.arms[i].pat, condition);
            std::string next = new_label("match.next");
            emit("jnz " + condition.s + ", " + labels[i] + ", " + next);
            blocks_[cur_].terminated = true;
            start_block(next);
        }
        jump(fallback);

        for (size_t i = 0; i < e.arms.size(); i++) {
            start_block(labels[i]);
            push_scope();
            if (!e.arms[i].pat.wildcard) {
                const Variant* v = nullptr;
                std::string pattern_name = pattern_variant_name(e.arms[i].pat);
                for (auto& candidate : e.lhs->ty->variants)
                    if (candidate.name == pattern_name)
                        v = &candidate;
                if (!v)
                    throw Error(e.arms[i].pat.pos,
                                "unknown sum pattern '" + e.arms[i].pat.ctor + "'");
                FieldLayout lay = layout_fields(v->fields, 8);
                for (size_t j = 0; j < e.arms[i].pat.binders.size(); j++) {
                    if (e.arms[i].pat.binders[j] == "_")
                        continue;
                    Value fv =
                        load_at(scrutinee, kObjectHeader + lay.offsets[j], v->fields[j].type);
                    declare_local(e.arms[i].pat.binders[j], v->fields[j].type, fv);
                }
            }
            Value bv = gen_branch_value(*e.arms[i].body, want);
            if (!terminated()) {
                if (want) {
                    bv = coerce(bv, rt);
                    store_local(Local{rt, slot, -1}, bv);
                }
                jump(end);
            }
            pop_scope();
        }
        if (!has_wildcard) {
            // Sema rejects non-exhaustive matches, so this fallback is
            // unreachable; route it to an environmental trap rather than a
            // contract panic.
            start_block(fallback);
            emit("hlt");
            blocks_[cur_].terminated = true;
        }
        start_block(end);
        if (want)
            return load_slot(slot, rt);
        return Value{};
    }

    Value gen_cast(Expr& e) {
        Value v = gen_expr(*e.lhs);
        TypePtr to = e.ty;
        if (!v.valid || !to || same_type(v.ty, to))
            return Value{to, v.s, v.valid};

        if (to->kind == Type::Kind::F64) {
            if (v.ty && v.ty->kind == Type::Kind::F64)
                return Value{to, v.s, true};
            if (is_int(v.ty)) {
                bool wide = qbe_type(v.ty) == "l";
                std::string op =
                    is_unsigned_int(v.ty) ? (wide ? "ultof" : "uwtof") : (wide ? "sltof" : "swtof");
                std::string t = new_temp();
                emit(t + " =d " + op + " " + v.s);
                return Value{to, t, true};
            }
            return v;
        }

        if (v.ty && v.ty->kind == Type::Kind::F64 && is_int(to)) {
            std::string op = is_unsigned_int(to) ? "dtoui" : "dtosi";
            std::string t = new_temp();
            emit(t + " =" + qbe_type(to) + " " + op + " " + v.s);
            return gen_int_normalize(Value{to, t, true}, to);
        }

        if (!is_int(v.ty) || !is_int(to))
            return v;

        std::string src = v.s;
        int from_rank = int_rank(v.ty);
        int to_rank = int_rank(to);

        if (from_rank > to_rank && qbe_type(v.ty) == "l") {
            std::string w = new_temp();
            emit(w + " =w add " + src + ", 0");
            src = w;
        }

        if (to_rank > from_rank) {
            if (to_rank == 4) {
                std::string t = new_temp();
                emit(t + " =l " + (is_signed_int(v.ty) ? "extsw " : "extuw ") + src);
                return Value{to, t, true};
            }
            return Value{to, src, true};
        }

        Value normalized{to, src, true};
        if (to->kind == Type::Kind::I8)
            return gen_int_normalize(normalized, to);
        if (to->kind == Type::Kind::I16)
            return gen_int_normalize(normalized, to);
        if (to->kind == Type::Kind::U8)
            return gen_int_normalize(normalized, to);
        if (to->kind == Type::Kind::U16)
            return gen_int_normalize(normalized, to);
        return Value{to, src, true};
    }

    Value gen_int_normalize(Value v, const TypePtr& to) {
        std::string src = v.s;
        if (qbe_type(to) == "w" && v.ty && qbe_type(v.ty) == "l") {
            std::string w = new_temp();
            emit(w + " =w add " + src + ", 0");
            src = w;
        }
        std::string op;
        if (to->kind == Type::Kind::I8)
            op = "extsb";
        else if (to->kind == Type::Kind::I16)
            op = "extsh";
        else if (to->kind == Type::Kind::U8)
            op = "extub";
        else if (to->kind == Type::Kind::U16)
            op = "extuh";
        else
            return Value{to, src, true};
        std::string t = new_temp();
        emit(t + " =w " + op + " " + src);
        return Value{to, t, true};
    }

    Value gen_unary(Expr& e) {
        Value v = gen_expr(*e.lhs);
        if (e.op == "-") {
            v = coerce(v, e.ty);
            std::string t = new_temp();
            if (e.ty && e.ty->kind == Type::Kind::F64)
                emit(t + " =d neg " + v.s);
            else
                emit(t + " =" + qbe_type(e.ty) + " sub 0, " + v.s);
            return Value{e.ty, t, true};
        }
        if (e.op == "~") {
            v = coerce(v, e.ty);
            std::string t = new_temp();
            emit(t + " =" + qbe_type(e.ty) + " xor " + v.s + ", -1");
            return gen_int_normalize(Value{e.ty, t, true}, e.ty);
        }
        std::string t = new_temp();
        emit(t + " =w ceqw " + v.s + ", 0");
        return Value{t_bool(), t, true};
    }

    Value gen_list_concat(Value a, Value b, TypePtr elem) {
        size_t stride = list_element_size(elem);
        Value alen = load_at(a, kObjectHeader, t_i32());
        Value blen = load_at(b, kObjectHeader, t_i32());
        std::string total = new_temp();
        emit(total + " =w add " + alen.s + ", " + blen.s);
        std::string bytes = new_temp();
        emit(bytes + " =w mul " + total + ", " + std::to_string(stride));
        std::string payload = new_temp();
        emit(payload + " =w add " + bytes + ", 16");
        Value obj{t_list(elem), new_temp(), true};
        emit(obj.s + " =l call $haze_alloc_slow(w " + payload + ", w 0)");
        obj = root_temp(obj);
        if (trace_slot(elem))
            mark_list_scan(obj);
        store_at(obj, kObjectHeader, Value{t_i32(), total, true}, t_i32());
        store_at(obj, kObjectHeader + 4, Value{t_i32(), total, true}, t_i32());

        std::string index = alloc_slot(t_i32());

        auto copy_loop = [&](Value src, Value count, bool append) {
            emit("storew 0, " + index);
            std::string cond = new_label("concat.cond");
            std::string body = new_label("concat.body");
            std::string done = new_label("concat.done");
            start_block(cond);
            Value i = load_slot(index, t_i32());
            std::string cmp = new_temp();
            emit(cmp + " =w csltw " + i.s + ", " + count.s);
            branch(Value{t_bool(), cmp, true}, body, done);

            start_block(body);
            Value idx64 = coerce(i, t_i64());
            std::string off = new_temp();
            emit(off + " =l mul " + idx64.s + ", " + std::to_string(stride));
            std::string saddr = new_temp();
            emit(saddr + " =l add " + src.s + ", " + std::to_string(kObjectHeader + 8));
            std::string saddr2 = new_temp();
            emit(saddr2 + " =l add " + saddr + ", " + off);
            Value ev = load_list_element(saddr2, elem);

            std::string dest_index = i.s;
            if (append) {
                dest_index = new_temp();
                emit(dest_index + " =w add " + alen.s + ", " + i.s);
            }
            Value didx64 = coerce(Value{t_i32(), dest_index, true}, t_i64());
            std::string doff = new_temp();
            emit(doff + " =l mul " + didx64.s + ", " + std::to_string(stride));
            std::string daddr = new_temp();
            emit(daddr + " =l add " + obj.s + ", " + std::to_string(kObjectHeader + 8));
            std::string daddr2 = new_temp();
            emit(daddr2 + " =l add " + daddr + ", " + doff);
            emit("store" + list_store_suffix(elem) + " " + ev.s + ", " + daddr2);

            std::string next = new_temp();
            emit(next + " =w add " + i.s + ", 1");
            emit("storew " + next + ", " + index);
            jump(cond);

            start_block(done);
        };

        copy_loop(a, alen, false);
        copy_loop(b, blen, true);
        return obj;
    }

    Value gen_binary(Expr& e) {
        auto cached = affine_cache_.find(&e);
        if (cached != affine_cache_.end())
            return load_slot(cached->second.slot, cached->second.ty);
        if (e.op == "&&" || e.op == "||")
            return gen_logic(e);

        Value a = gen_expr(*e.lhs);
        Value b = gen_expr(*e.rhs);

        if (e.op == "+" && a.ty && b.ty && a.ty->kind == Type::Kind::List &&
            b.ty->kind == Type::Kind::List)
            return gen_list_concat(a, b, e.ty->elem);

        if (e.op == "+" && a.ty && b.ty && a.ty->kind == Type::Kind::Str &&
            b.ty->kind == Type::Kind::Str) {
            std::string t = new_temp();
            emit(t + " =l call $haze_str_concat(l " + a.s + ", l " + b.s + ")");
            return root_temp(Value{t_str(), t, true});
        }

        if (e.op == "+" || e.op == "-" || e.op == "*" || e.op == "/" || e.op == "%") {
            TypePtr ty = e.operand_type ? e.operand_type : e.ty;
            a = coerce(a, ty);
            b = coerce(b, ty);
            bool unsigned_div = is_unsigned_int(ty);
            if (!unsigned_div && (e.op == "/" || e.op == "%")) {
                long long divisor = 0;
                if (expr_provably_nonnegative(*e.lhs, ty) && const_int_expr(*e.rhs, divisor) &&
                    divisor > 0)
                    unsigned_div = true;
            }
            std::string ins = e.op == "+"   ? "add"
                              : e.op == "-" ? "sub"
                              : e.op == "*" ? "mul"
                              : e.op == "/" ? (unsigned_div ? "udiv" : "div")
                                            : (unsigned_div ? "urem" : "rem");
            std::string t = new_temp();
            emit(t + " =" + qbe_type(ty) + " " + ins + " " + a.s + ", " + b.s);
            return Value{ty, t, true};
        }

        if (e.op == "&" || e.op == "|" || e.op == "^") {
            TypePtr ty = e.operand_type ? e.operand_type : e.ty;
            a = coerce(a, ty);
            b = coerce(b, ty);
            std::string ins = e.op == "&" ? "and" : (e.op == "|" ? "or" : "xor");
            std::string t = new_temp();
            emit(t + " =" + qbe_type(ty) + " " + ins + " " + a.s + ", " + b.s);
            return Value{ty, t, true};
        }

        if (e.op == "<<" || e.op == ">>") {
            TypePtr ty = e.operand_type ? e.operand_type : e.ty;
            a = coerce(a, ty);
            std::string ins = e.op == "<<" ? "shl" : (is_unsigned_int(ty) ? "shr" : "sar");
            std::string t = new_temp();
            emit(t + " =" + qbe_type(ty) + " " + ins + " " + a.s + ", " + b.s);
            return Value{ty, t, true};
        }

        if (e.op == "==" || e.op == "!=") {
            TypePtr ty = e.operand_type;
            if (ty && ty->kind == Type::Kind::F64) {
                a = coerce(a, t_f64());
                b = coerce(b, t_f64());
                std::string t = new_temp();
                emit(t + " =w " + (e.op == "==" ? "ceqd " : "cned ") + a.s + ", " + b.s);
                return Value{t_bool(), t, true};
            }
            if (ty && is_int(ty)) {
                a = coerce(a, ty);
                b = coerce(b, ty);
                std::string t = new_temp();
                emit(t + " =w " + (e.op == "==" ? "ceq" : "cne") + qbe_type(ty) + " " + a.s + ", " +
                     b.s);
                return Value{t_bool(), t, true};
            }
            if (a.ty && b.ty && a.ty->kind == Type::Kind::Str && b.ty->kind == Type::Kind::Str) {
                std::string t = new_temp();
                emit(t + " =w call $haze_str_cmp(l " + a.s + ", l " + b.s + ")");
                std::string q = new_temp();
                emit(q + " =w " + (e.op == "==" ? "ceqw " : "cnew ") + t + ", 0");
                return Value{t_bool(), q, true};
            }
            if (a.ty && b.ty &&
                ((a.ty->kind == Type::Kind::Ptr && b.ty->kind == Type::Kind::Ptr) ||
                 (a.ty->kind == Type::Kind::CStr && b.ty->kind == Type::Kind::CStr))) {
                std::string t = new_temp();
                emit(t + " =w " + (e.op == "==" ? "ceql " : "cnel ") + a.s + ", " + b.s);
                return Value{t_bool(), t, true};
            }
            if (a.ty && b.ty &&
                ((a.ty->kind == Type::Kind::Enum && b.ty->kind == Type::Kind::Enum) ||
                 (is_rune(a.ty) && is_rune(b.ty)))) {
                std::string t = new_temp();
                emit(t + " =w " + (e.op == "==" ? "ceqw " : "cnew ") + a.s + ", " + b.s);
                return Value{t_bool(), t, true};
            }
            std::string t = new_temp();
            emit(t + " =w " + (e.op == "==" ? "ceqw " : "cnew ") + a.s + ", " + b.s);
            return Value{t_bool(), t, true};
        }

        TypePtr ty = e.operand_type;
        if (ty && ty->kind == Type::Kind::F64) {
            a = coerce(a, t_f64());
            b = coerce(b, t_f64());
            std::string ins = e.op == "<"    ? "cltd"
                              : e.op == "<=" ? "cled"
                              : e.op == ">"  ? "cgtd"
                                             : "cged";
            std::string t = new_temp();
            emit(t + " =w " + ins + " " + a.s + ", " + b.s);
            return Value{t_bool(), t, true};
        }
        if (!ty)
            ty = a.ty;
        if (!ty)
            ty = t_i32();
        a = coerce(a, ty);
        b = coerce(b, ty);
        std::string prefix = is_unsigned_int(ty) ? "cu" : "cs";
        std::string ins = e.op == "<"    ? prefix + "lt"
                          : e.op == "<=" ? prefix + "le"
                          : e.op == ">"  ? prefix + "gt"
                                         : prefix + "ge";
        std::string t = new_temp();
        emit(t + " =w " + ins + qbe_type(ty) + " " + a.s + ", " + b.s);
        return Value{t_bool(), t, true};
    }

    Value gen_logic(Expr& e) {
        bool is_and = e.op == "&&";
        std::string slot = alloc_slot(t_bool());
        std::string rhs = new_label("rhs");
        std::string other = new_label("other");
        std::string end = new_label("end");

        Value a = gen_expr(*e.lhs);
        if (is_and)
            branch(a, rhs, other);
        else
            branch(a, other, rhs);

        if (is_and) {
            start_block(rhs);
            Value b = gen_expr(*e.rhs);
            store_local(Local{t_bool(), slot, -1}, b);
            jump(end);

            start_block(other);
            store_local(Local{t_bool(), slot, -1}, Value{t_bool(), "0", true});
            jump(end);
        } else {
            start_block(other);
            store_local(Local{t_bool(), slot, -1}, Value{t_bool(), "1", true});
            jump(end);

            start_block(rhs);
            Value b = gen_expr(*e.rhs);
            store_local(Local{t_bool(), slot, -1}, b);
            jump(end);
        }

        start_block(end);
        return load_slot(slot, t_bool());
    }

    Value gen_if_is(Expr& e) {
        TypePtr refinement = refined_pattern_type(e.cond->pattern);
        DirectOption direct;
        bool use_direct = !refinement && e.cond->lhs && !e.cond->pattern.wildcard &&
                          !pattern_has_literals(e.cond->pattern) &&
                          gen_direct_option(*e.cond->lhs, direct);
        Value subject;
        if (!use_direct)
            subject = gen_expr(*e.cond->lhs);
        TypePtr s = use_direct ? e.cond->lhs->ty : subject.ty;
        TypePtr rt = e.ty;
        bool want = rt && rt->kind != Type::Kind::Void;
        std::string slot;
        if (want)
            slot = alloc_slot(rt);

        std::string then_l = new_label("then");
        std::string else_l = new_label("else");
        std::string end_l = new_label("endif");

        if (e.cond->pattern.wildcard) {
            emit("jmp " + then_l);
            blocks_[cur_].terminated = true;
        } else if (refinement) {
            Value cond = gen_refinement_test(refinement, subject);
            branch(cond, then_l, else_l);
        } else {
            Value tag = use_direct ? Value{t_i32(), direct.tag, true}
                                   : (s->kind == Type::Kind::Enum
                                          ? subject
                                          : load_at(subject, kObjectHeader, t_i32()));
            std::string cmp = new_temp();
            emit(cmp + " =w ceqw " + tag.s + ", " +
                 std::to_string(builtin_pattern_tag(s, e.cond->pattern)));
            Value condition = Value{t_bool(), cmp, true};
            if (!use_direct)
                condition = gen_pattern_literal_test(subject, s, e.cond->pattern, condition);
            branch(condition, then_l, else_l);
        }

        start_block(then_l);
        push_scope();
        if (!e.cond->pattern.wildcard) {
            for (size_t j = 0; j < e.cond->pattern.binders.size(); j++) {
                const std::string& name = e.cond->pattern.binders[j];
                if (name == "_")
                    continue;
                TypePtr bt = e.cond->pattern.binder_types[j];
                Value payload;
                if (use_direct) {
                    payload = coerce(direct.value, bt);
                } else if (refinement) {
                    payload = Value{bt, subject.s, true};
                } else if (s->kind == Type::Kind::Sum) {
                    const Variant* v = nullptr;
                    std::string pattern_name = pattern_variant_name(e.cond->pattern);
                    for (auto& candidate : s->variants)
                        if (candidate.name == pattern_name)
                            v = &candidate;
                    if (!v)
                        throw Error(e.cond->pattern.pos,
                                    "unknown sum pattern '" + e.cond->pattern.ctor + "'");
                    FieldLayout lay = layout_fields(v->fields, 8);
                    payload = load_at(subject, kObjectHeader + lay.offsets[j], bt);
                } else {
                    payload = load_at(subject, kObjectHeader + 8, bt);
                }
                declare_local(name, bt, payload);
            }
        }
        Value a = gen_branch_value(*e.then_e, want);
        if (!terminated()) {
            if (want) {
                a = coerce(a, rt);
                store_local(Local{rt, slot, -1}, a);
            }
            jump(end_l);
        }
        pop_scope();

        start_block(else_l);
        if (e.else_e) {
            Value b = gen_branch_value(*e.else_e, want);
            if (!terminated()) {
                if (want) {
                    b = coerce(b, rt);
                    store_local(Local{rt, slot, -1}, b);
                }
                jump(end_l);
            }
        } else {
            jump(end_l);
        }

        start_block(end_l);
        if (want)
            return load_slot(slot, rt);
        return Value{};
    }

    Value gen_if(Expr& e) {
        if (e.cond->kind == Expr::Kind::Is)
            return gen_if_is(e);
        bool known = e.static_if && e.verified_branch >= 0;
        TypePtr rt = e.ty;
        bool want = rt && rt->kind != Type::Kind::Void;
        std::string slot;
        if (want)
            slot = alloc_slot(rt);

        std::string then_l = new_label("then");
        std::string else_l = new_label("else");
        std::string end_l = new_label("endif");

        auto cond_cache = index_cache_;
        if (known) {
            jump(e.verified_branch == 1 ? then_l : else_l);
        } else {
            Value cond = gen_expr(*e.cond);
            branch(cond, then_l, else_l);
        }

        start_block(then_l);
        index_cache_ = cond_cache;
        if (!known || e.verified_branch == 1) {
            Value a = gen_branch_value(*e.then_e, want);
            if (!terminated()) {
                if (want) {
                    a = coerce(a, rt);
                    store_local(Local{rt, slot, -1}, a);
                }
                jump(end_l);
            }
        }

        start_block(else_l);
        index_cache_ = cond_cache;
        if (!known || e.verified_branch == 0) {
            if (e.else_e) {
                Value b = gen_branch_value(*e.else_e, want);
                if (!terminated()) {
                    if (want) {
                        b = coerce(b, rt);
                        store_local(Local{rt, slot, -1}, b);
                    }
                    jump(end_l);
                }
            } else {
                jump(end_l);
            }
        }

        start_block(end_l);
        if (want)
            return load_slot(slot, rt);
        return Value{};
    }

    Value gen_branch_value(Expr& e, bool want_result = true) {
        if (e.kind == Expr::Kind::Block)
            return gen_block_value(*e.block, want_result);
        return gen_expr(e);
    }

    Value gen_indirect_call(Expr& e, Value callee) {
        TypePtr ft = e.lhs->ty;
        if (!ft || ft->kind != Type::Kind::Function)
            throw Error(e.pos, "called expression is not a function");
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(gen_expr(*a));

        std::ostringstream s;
        if (ft->c_abi) {
            if (ft->ret && ft->ret->kind != Type::Kind::Void)
                s << new_temp() << " =" << c_abi_type(ft->ret) << " ";
            s << "call " << callee.s << "(";
            for (size_t i = 0; i < args.size(); i++) {
                if (i)
                    s << ", ";
                Value v = coerce(args[i], ft->params[i]);
                s << c_abi_type(ft->params[i]) << " " << v.s;
            }
            s << ")";
            emit(s.str());
            if (ft->ret && ft->ret->kind != Type::Kind::Void) {
                std::string full = s.str();
                auto pos = full.find(" =");
                return Value{ft->ret, full.substr(0, pos), true};
            }
            return Value{};
        }

        Value fnptr = load_at(callee, kObjectHeader, t_ptr());
        if (ft->ret && ft->ret->kind != Type::Kind::Void)
            s << new_temp() << " =" << signature_type(ft->ret) << " ";
        s << "call " << fnptr.s << "(l " << callee.s;
        for (size_t i = 0; i < args.size(); i++) {
            Value v = coerce(args[i], ft->params[i]);
            s << ", " << signature_type(ft->params[i]) << " " << v.s;
        }
        s << ")";
        emit(s.str());
        if (ft->ret && ft->ret->kind != Type::Kind::Void) {
            std::string full = s.str();
            auto pos = full.find(" =");
            return Value{ft->ret, full.substr(0, pos), true};
        }
        return Value{};
    }

    Value gen_list_get(Expr& e, const std::vector<Value>& args) {
        Value list = args[0];
        Value index = index_to_long(args[1]);
        TypePtr elem = list.ty->elem;
        TypePtr opt = e.ty;
        std::string slot = alloc_slot(opt);

        Value len32 = load_at(list, kObjectHeader, t_i32());
        std::string len = new_temp();
        emit(len + " =l extsw " + len32.s);
        std::string below = new_temp();
        emit(below + " =w csltl " + index.s + ", 0");
        std::string above = new_temp();
        emit(above + " =w csgel " + index.s + ", " + len);
        std::string out_of_range = new_temp();
        emit(out_of_range + " =w or " + below + ", " + above);

        std::string in_range = new_label("get.in");
        std::string out_range = new_label("get.out");
        std::string end = new_label("get.end");
        branch(Value{t_bool(), out_of_range, true}, out_range, in_range);

        start_block(in_range);
        size_t stride = list_element_size(elem);
        std::string off = new_temp();
        emit(off + " =l mul " + index.s + ", " + std::to_string(stride));
        std::string addr = new_temp();
        emit(addr + " =l add " + list.s + ", " + std::to_string(kObjectHeader + 8));
        std::string final_addr = new_temp();
        emit(final_addr + " =l add " + addr + ", " + off);
        Value value = load_list_element(final_addr, elem);
        std::vector<size_t> found_offsets;
        if (trace_slot(elem))
            found_offsets.push_back(kObjectHeader + 8);
        Value found = alloc_object(16, found_offsets);
        store_at(found, kObjectHeader, Value{t_i32(), "1", true}, t_i32());
        store_at(found, kObjectHeader + 8, value, elem);
        store_local(Local{opt, slot, -1}, found);
        jump(end);

        start_block(out_range);
        Value missing = alloc_object(16);
        store_at(missing, kObjectHeader, Value{t_i32(), "0", true}, t_i32());
        store_local(Local{opt, slot, -1}, missing);
        jump(end);

        start_block(end);
        return load_slot(slot, opt);
    }

    Value unit_success(const TypePtr& ty) {
        if (unit_success_sym_.empty()) {
            unit_success_sym_ = "haze_unit_ok";
            data_ << "data $" << unit_success_sym_ << " = { w 0, w 0, w 0, w 0, w 0 }\n\n";
        }
        return Value{ty, "$" + unit_success_sym_, true};
    }

    std::string list_value_bits(Value v, const TypePtr& elem) {
        if (qbe_type(elem) == "d") {
            std::string casted = new_temp();
            emit(casted + " =l cast " + v.s);
            return casted;
        }
        if (qbe_type(elem) != "l") {
            std::string widened = new_temp();
            emit(widened + " =l extuw " + v.s);
            return widened;
        }
        return v.s;
    }

    Value gen_list_reserve(Expr& e) {
        TypePtr list_ty = e.args[0]->ty;
        TypePtr elem = list_ty->elem;
        size_t stride = list_element_size(elem);
        bool scan = trace_slot(elem);
        std::string result_slot = alloc_slot(e.ty);
        Local result{e.ty, result_slot, -1};

        Value target = gen_lvalue(*e.args[0]);
        Value list = load_at(target, 0, list_ty);
        Value req = index_to_long(gen_expr(*e.args[1]));

        Value cap32 = load_at(list, kObjectHeader + 4, t_i32());
        std::string cap = new_temp();
        emit(cap + " =l extsw " + cap32.s);
        std::string fits = new_temp();
        emit(fits + " =w cslel " + req.s + ", " + cap);
        std::string nonneg = new_temp();
        emit(nonneg + " =w csgel " + req.s + ", 0");
        std::string inplace = new_temp();
        emit(inplace + " =w and " + fits + ", " + nonneg);

        std::string fast = new_label("reserve.fast");
        std::string grow = new_label("reserve.grow");
        std::string grown_ok = new_label("reserve.grown");
        std::string failed = new_label("reserve.fail");
        std::string done = new_label("reserve.done");
        branch(Value{t_bool(), inplace, true}, fast, grow);

        start_block(grow);
        std::string grown = new_temp();
        emit(grown + " =l call $haze_list_reserve(l " + list.s + ", l " + req.s + ", w " +
             std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
        Value new_list = root_temp(Value{list_ty, grown, true});
        std::string is_null = new_temp();
        emit(is_null + " =w ceql " + new_list.s + ", 0");
        branch(Value{t_bool(), is_null, true}, failed, grown_ok);

        start_block(grown_ok);
        if (e.args[0]->kind == Expr::Kind::Var) {
            Local* l = lookup_local(e.args[0]->text);
            store_local(*l, new_list);
        } else {
            store_at(target, 0, new_list, list_ty);
        }
        jump(fast);

        start_block(failed);
        store_local(result, make_error("list reserve failed"));
        jump(done);

        start_block(fast);
        store_local(result, unit_success(e.ty));
        jump(done);

        start_block(done);
        return load_slot(result_slot, e.ty);
    }

    Value gen_list_resize(Expr& e) {
        TypePtr list_ty = e.args[0]->ty;
        TypePtr elem = list_ty->elem;
        size_t stride = list_element_size(elem);
        bool scan = trace_slot(elem);
        std::string result_slot = alloc_slot(e.ty);
        Local result{e.ty, result_slot, -1};

        Value target = gen_lvalue(*e.args[0]);
        Value list = load_at(target, 0, list_ty);
        Value req = index_to_long(gen_expr(*e.args[1]));
        Value fill = coerce(gen_expr(*e.args[2]), elem);
        std::string bits = list_value_bits(fill, elem);

        Value cap32 = load_at(list, kObjectHeader + 4, t_i32());
        std::string cap = new_temp();
        emit(cap + " =l extsw " + cap32.s);
        std::string fits = new_temp();
        emit(fits + " =w cslel " + req.s + ", " + cap);
        std::string nonneg = new_temp();
        emit(nonneg + " =w csgel " + req.s + ", 0");
        std::string inplace = new_temp();
        emit(inplace + " =w and " + fits + ", " + nonneg);

        std::string fit = new_label("resize.fit");
        std::string grow = new_label("resize.grow");
        std::string grown_ok = new_label("resize.grown");
        std::string filled_ok = new_label("resize.filled");
        std::string failed = new_label("resize.fail");
        std::string do_fill = new_label("resize.fill");
        std::string truncate = new_label("resize.truncate");
        std::string fill_done = new_label("resize.fill.done");
        std::string done = new_label("resize.done");
        branch(Value{t_bool(), inplace, true}, fit, grow);

        start_block(grow);
        std::string grown = new_temp();
        emit(grown + " =l call $haze_list_resize(l " + list.s + ", l " + req.s + ", l " + bits +
             ", w " + std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
        Value new_list = root_temp(Value{list_ty, grown, true});
        std::string is_null = new_temp();
        emit(is_null + " =w ceql " + new_list.s + ", 0");
        branch(Value{t_bool(), is_null, true}, failed, grown_ok);

        start_block(grown_ok);
        if (e.args[0]->kind == Expr::Kind::Var) {
            Local* l = lookup_local(e.args[0]->text);
            store_local(*l, new_list);
        } else {
            store_at(target, 0, new_list, list_ty);
        }
        jump(fit);

        start_block(fit);
        Value current = load_at(target, 0, list_ty);
        Value current_len32 = load_at(current, kObjectHeader, t_i32());
        std::string current_len = new_temp();
        emit(current_len + " =l extsw " + current_len32.s);
        std::string need_fill = new_temp();
        emit(need_fill + " =w csltl " + current_len + ", " + req.s);
        branch(Value{t_bool(), need_fill, true}, do_fill, truncate);

        start_block(do_fill);
        std::string filled = new_temp();
        emit(filled + " =l call $haze_list_resize(l " + current.s + ", l " + req.s + ", l " + bits +
             ", w " + std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
        Value filled_list = root_temp(Value{list_ty, filled, true});
        std::string fill_null = new_temp();
        emit(fill_null + " =w ceql " + filled_list.s + ", 0");
        branch(Value{t_bool(), fill_null, true}, failed, filled_ok);

        start_block(filled_ok);
        if (e.args[0]->kind == Expr::Kind::Var) {
            Local* l = lookup_local(e.args[0]->text);
            store_local(*l, filled_list);
        } else {
            store_at(target, 0, filled_list, list_ty);
        }
        jump(fill_done);

        start_block(truncate);
        jump(fill_done);

        start_block(fill_done);
        Value final_list = load_at(target, 0, list_ty);
        std::string len_addr = new_temp();
        emit(len_addr + " =l add " + final_list.s + ", " + std::to_string(kObjectHeader));
        emit("storew " + req.s + ", " + len_addr);
        store_local(result, unit_success(e.ty));
        jump(done);

        start_block(failed);
        store_local(result, make_error("list resize failed"));
        jump(done);

        start_block(done);
        return load_slot(result_slot, e.ty);
    }

    static int map_key_kind(const TypePtr& type) {
        if (!type)
            return 0;
        if (type->kind == Type::Kind::Str)
            return 1;
        if (type->kind == Type::Kind::F64)
            return 2;
        return 0;
    }

    std::string map_bits(Value value, const TypePtr& type) {
        value = coerce(value, type);
        if (qbe_type(type) == "l")
            return value.s;
        if (qbe_type(type) == "d") {
            std::string bits = new_temp();
            emit(bits + " =l cast " + value.s);
            return bits;
        }
        std::string bits = new_temp();
        emit(bits + " =l extuw " + value.s);
        return bits;
    }

    Value map_value_from_bits(const std::string& bits, const TypePtr& type) {
        std::string slot = alloc_slot(t_i64());
        emit("storel " + bits + ", " + slot);
        return load_slot(slot, type);
    }

    Value gen_map_new(const TypePtr& map_type) {
        bool scan = trace_slot(map_type->value);
        bool key_scan = trace_slot(map_type->key);
        std::string object = new_temp();
        emit(object + " =l call $haze_map_new(w " + std::to_string(scan ? 1 : 0) + ", w " +
             std::to_string(key_scan ? 1 : 0) + ")");
        return root_temp(Value{map_type, object, true});
    }

    Value gen_map_literal(Expr& e) {
        TypePtr map_type = e.ty;
        Value map = gen_map_new(map_type);
        int kind = map_key_kind(map_type->key);
        for (size_t i = 0; i + 1 < e.args.size(); i += 2) {
            Value key = coerce(gen_expr(*e.args[i]), map_type->key);
            Value value = coerce(gen_expr(*e.args[i + 1]), map_type->value);
            std::string key_bits = map_bits(key, map_type->key);
            std::string value_bits = map_bits(value, map_type->value);
            emit("call $haze_map_put(l " + map.s + ", l " + key_bits + ", l " + value_bits +
                 ", w " + std::to_string(kind) + ")");
        }
        return map;
    }

    Value gen_map_option_from_bits(Expr& e, const std::string& bits, const std::string& found,
                                   const TypePtr& value_type) {
        TypePtr result_type = e.ty;
        std::string slot = alloc_slot(result_type);
        Local result{result_type, slot, -1};
        std::string some = new_label("map.some");
        std::string none = new_label("map.none");
        std::string done = new_label("map.done");

        std::string flag = new_temp();
        emit(flag + " =w loadw " + found);
        branch(Value{t_bool(), flag, true}, some, none);

        start_block(some);
        Value value = map_value_from_bits(bits, value_type);
        if (trace_slot(value_type))
            value = root_temp(value);
        std::vector<size_t> offsets;
        if (trace_slot(value_type))
            offsets.push_back(kObjectHeader + 8);
        Value object = alloc_object(16, offsets);
        store_at(object, kObjectHeader, Value{t_i32(), "1", true}, t_i32());
        store_at(object, kObjectHeader + 8, value, value_type);
        store_local(result, object);
        jump(done);

        start_block(none);
        Value missing = alloc_object(16);
        store_at(missing, kObjectHeader, Value{t_i32(), "0", true}, t_i32());
        store_local(result, missing);
        jump(done);

        start_block(done);
        return load_slot(slot, result_type);
    }

    Value gen_map_get(Expr& e, const std::vector<Value>& args) {
        TypePtr map_type = args[0].ty;
        Value map = root_temp(args[0]);
        Value key = coerce(args[1], map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string found = alloc_slot(t_i32());
        emit("storew 0, " + found);
        std::string bits = new_temp();
        emit(bits + " =l call $haze_map_get(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ", l " + found + ")");
        return gen_map_option_from_bits(e, bits, found, map_type->value);
    }

    // An Option produced by a map lookup and consumed immediately by an `is`
    // test or `match` does not need to be materialized on the heap.  Emitting
    // the lookup directly avoids one allocation per query.
    struct DirectOption {
        std::string tag;
        Value value;
    };

    bool gen_direct_option(Expr& e, DirectOption& out) {
        if (e.kind != Expr::Kind::Call || !e.lhs || e.lhs->kind != Expr::Kind::Var)
            return false;
        if (!e.builtin_map_get && !e.builtin_map_remove)
            return false;
        if (!e.ty || e.ty->kind != Type::Kind::Option || e.args.size() != 2)
            return false;
        if (!e.args[0]->ty || e.args[0]->ty->kind != Type::Kind::Map)
            return false;
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(root_temp(gen_expr(*a)));
        TypePtr map_type = args[0].ty;
        Value map = root_temp(args[0]);
        Value key = coerce(args[1], map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string found = alloc_slot(t_i32());
        emit("storew 0, " + found);
        std::string bits = new_temp();
        emit(bits + " =l call $haze_map_" + std::string(e.builtin_map_get ? "get" : "remove") +
             "(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ", l " + found + ")");
        out.tag = new_temp();
        emit(out.tag + " =w loadw " + found);
        out.value = map_value_from_bits(bits, map_type->value);
        if (trace_slot(map_type->value))
            out.value = root_temp(out.value);
        return true;
    }

    // Run an expression purely for its side effects.  A discarded
    // `map.remove(k)` does not need its Option result materialized.
    bool gen_discard_expr(Expr& e) {
        if (e.kind != Expr::Kind::Call || !e.lhs || e.lhs->kind != Expr::Kind::Var)
            return false;
        if (!e.builtin_map_remove || e.args.size() != 2)
            return false;
        if (!e.args[0]->ty || e.args[0]->ty->kind != Type::Kind::Map)
            return false;
        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(root_temp(gen_expr(*a)));
        TypePtr map_type = args[0].ty;
        Value map = root_temp(args[0]);
        Value key = coerce(args[1], map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string found = alloc_slot(t_i32());
        emit("storew 0, " + found);
        emit("call $haze_map_remove(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ", l " + found + ")");
        return true;
    }

    static bool pattern_has_literals(const Pattern& p) {
        for (auto& literal : p.literals)
            if (literal.kind != 0)
                return true;
        return false;
    }

    static bool arms_have_literals(const std::vector<MatchArm>& arms) {
        for (auto& arm : arms)
            if (pattern_has_literals(arm.pat))
                return true;
        return false;
    }

    Value gen_map_remove(Expr& e, const std::vector<Value>& args) {
        TypePtr map_type = args[0].ty;
        Value map = root_temp(args[0]);
        Value key = coerce(args[1], map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string found = alloc_slot(t_i32());
        emit("storew 0, " + found);
        std::string bits = new_temp();
        emit(bits + " =l call $haze_map_remove(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ", l " + found + ")");
        return gen_map_option_from_bits(e, bits, found, map_type->value);
    }

    Value gen_map_has(Expr& e, const std::vector<Value>& args) {
        TypePtr map_type = args[0].ty;
        Value map = root_temp(args[0]);
        Value key = coerce(args[1], map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string result = new_temp();
        emit(result + " =w call $haze_map_has(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ")");
        return Value{t_bool(), result, true};
    }

    Value gen_map_elements(Expr& e, const std::vector<Value>& args, bool keys) {
        TypePtr map_type = args[0].ty;
        TypePtr element = keys ? map_type->key : map_type->value;
        Value map = root_temp(args[0]);
        size_t stride = list_element_size(element);
        bool scan = trace_slot(element);
        std::string result = new_temp();
        const char* symbol = keys ? "$haze_map_keys" : "$haze_map_values";
        emit(result + " =l call " + std::string(symbol) + "(l " + map.s + ", w " +
             std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
        return root_temp(Value{t_list(element), result, true});
    }

    Value gen_map_index_read(Value map, Value index, Expr& e, bool known_present = false) {
        TypePtr map_type = e.lhs->ty;
        map = root_temp(map);
        Value key = coerce(index, map_type->key);
        std::string key_bits = map_bits(key, map_type->key);
        std::string found = alloc_slot(t_i32());
        emit("storew 0, " + found);
        std::string bits = new_temp();
        emit(bits + " =l call $haze_map_get(l " + map.s + ", l " + key_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ", l " + found + ")");
        if (known_present)
            return map_value_from_bits(bits, map_type->value);
        std::string ok = new_label("map.index.ok");
        std::string missing = new_label("map.index.missing");
        std::string flag = new_temp();
        emit(flag + " =w loadw " + found);
        branch(Value{t_bool(), flag, true}, ok, missing);
        start_block(missing);
        // A missing key is a contract failure the verifier should have
        // caught; at the machine level it is an environmental fault.
        emit("hlt");
        blocks_[cur_].terminated = true;
        start_block(ok);
        return map_value_from_bits(bits, map_type->value);
    }

    void gen_map_assign(Stmt& s) {
        TypePtr map_type = s.expr->lhs->ty;
        Value map = root_temp(gen_expr(*s.expr->lhs));
        Value key = coerce(gen_expr(*s.expr->rhs), map_type->key);
        TypePtr value_type = map_type->value;
        Value value;
        if (s.op == "=") {
            value = coerce(gen_expr(*s.rhs), value_type);
        } else {
            Value old = gen_map_index_read(map, key, *s.expr, true);
            Value rhs = coerce(gen_expr(*s.rhs), value_type);
            if (value_type->kind == Type::Kind::List && s.op == "+=") {
                size_t stride = list_element_size(value_type->elem);
                bool scan = trace_slot(value_type->elem);
                std::string grown = new_temp();
                emit(grown + " =l call $haze_list_extend_scan(l " + old.s + ", l " + rhs.s +
                     ", w " + std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
                value = root_temp(Value{value_type, grown, true});
            } else if (value_type->kind == Type::Kind::Str && s.op == "+=") {
                std::string joined = new_temp();
                emit(joined + " =l call $haze_str_concat(l " + old.s + ", l " + rhs.s + ")");
                value = root_temp(Value{t_str(), joined, true});
            } else {
                std::string ins = s.op == "+="   ? "add"
                                  : s.op == "-=" ? "sub"
                                  : s.op == "*=" ? "mul"
                                  : s.op == "/=" ? "div"
                                                 : "rem";
                std::string result = new_temp();
                emit(result + " =" + qbe_type(value_type) + " " + ins + " " + old.s + ", " + rhs.s);
                value = Value{value_type, result, true};
            }
        }
        key = root_temp(key);
        value = root_temp(value);
        std::string key_bits = map_bits(key, map_type->key);
        std::string value_bits = map_bits(value, value_type);
        emit("call $haze_map_put(l " + map.s + ", l " + key_bits + ", l " + value_bits + ", w " +
             std::to_string(map_key_kind(map_type->key)) + ")");
    }

    Value gen_call(Expr& e) {
        struct IndexCacheClear {
            std::unordered_map<std::string, Value>* cache;
            ~IndexCacheClear() {
                cache->clear();
            }
        } clear_index_cache{&index_cache_};
        if (e.ctor_type) {
            if (e.ctor_type->kind == Type::Kind::Enum)
                return Value{e.ctor_type, std::to_string(e.ctor_index), true};
            std::vector<Value> ctor_args;
            for (auto& a : e.args)
                ctor_args.push_back(root_temp(gen_expr(*a)));
            return gen_construct_expr(e, std::move(ctor_args));
        }
        if (e.lhs->kind != Expr::Kind::Var) {
            Value callee = gen_expr(*e.lhs);
            return gen_indirect_call(e, callee);
        }

        Local* local = lookup_local(e.lhs->text);
        if (local && local->ty && local->ty->kind == Type::Kind::Function)
            return gen_indirect_call(e, load_slot(local->slot, local->ty));

        auto global = globals_.find(e.lhs->text);
        if (global != globals_.end() && global->second->type &&
            global->second->type->kind == Type::Kind::Function)
            return gen_indirect_call(e, global_value(*global->second));

        const std::string& name = e.lhs->text;

        if (e.builtin_list_reserve)
            return gen_list_reserve(e);
        if (e.builtin_list_resize)
            return gen_list_resize(e);

        std::vector<Value> args;
        for (auto& a : e.args)
            args.push_back(root_temp(gen_expr(*a)));

        if (e.builtin_map_get)
            return gen_map_get(e, args);
        if (e.builtin_map_remove)
            return gen_map_remove(e, args);
        if (e.builtin_map_has)
            return gen_map_has(e, args);
        if (e.builtin_map_keys)
            return gen_map_elements(e, args, true);
        if (e.builtin_map_values)
            return gen_map_elements(e, args, false);

        if (e.builtin_list_get)
            return gen_list_get(e, args);

        if (e.ctor_type)
            return gen_construct_expr(e, std::move(args));

        if (!ctors_.count(name) && (name == "Some" || name == "Success" || name == "Error"))
            return gen_wrapped(e, name, std::move(args));

        if (ctors_.count(name))
            return gen_construct(name, std::move(args));

        auto call = [&](const std::string& sym, const std::vector<TypePtr>& types,
                        TypePtr ret) -> Value {
            std::ostringstream s;
            if (ret && ret->kind != Type::Kind::Void)
                s << new_temp() << " =" << qbe_type(ret) << " ";
            s << "call $" << sym << "(";
            for (size_t i = 0; i < args.size(); i++) {
                if (i)
                    s << ", ";
                Value v = coerce(args[i], types[i]);
                s << qbe_type(types[i]) << " " << v.s;
            }
            s << ")";
            emit(s.str());
            if (ret && ret->kind != Type::Kind::Void) {
                std::string t = s.str();
                auto pos = t.find(" =");
                return Value{ret, t.substr(0, pos), true};
            }
            return Value{};
        };

        if (name == "hash") {
            Value value = args[0];
            if (value.ty->kind == Type::Kind::Str) {
                std::string t = new_temp();
                emit(t + " =l call $haze_hash_str(l " + value.s + ")");
                return Value{t_u64(), t, true};
            }
            std::string bits = value.s;
            if (value.ty->kind == Type::Kind::F64) {
                std::string casted = new_temp();
                emit(casted + " =l cast " + value.s);
                bits = casted;
            } else if (qbe_type(value.ty) != "l") {
                std::string widened = new_temp();
                emit(widened + " =l extuw " + value.s);
                bits = widened;
            }
            std::string t = new_temp();
            emit(t + " =l call $haze_hash_u64(l " + bits + ")");
            return Value{t_u64(), t, true};
        }

        if (name == "cstr::from_str") {
            Value value = coerce(args[0], t_str());
            std::string data = new_temp();
            emit(data + " =l call $haze_str_data(l " + value.s + ")");
            return Value{t_cstr(), data, true};
        }
        if (name == "cstr::from_ptr") {
            Value value = coerce(args[0], t_ptr());
            return Value{t_cstr(), value.s, true};
        }
        if (name == "ptr::add") {
            Value base = coerce(args[0], t_ptr());
            Value offset = index_to_long(args[1]);
            std::string result = new_temp();
            emit(result + " =l add " + base.s + ", " + offset.s);
            return Value{t_ptr(), result, true};
        }
        if (name == "ptr::from_cstr") {
            Value value = coerce(args[0], t_cstr());
            return Value{t_ptr(), value.s, true};
        }
        if (name == "cstr::to_str")
            return call("haze_cstr_to_str", {t_cstr()}, t_result(t_str(), t_cstr_error()));
        if (name == "cstr::to_bytes")
            return call("haze_cstr_to_bytes", {t_cstr()}, t_result(t_bytes(), t_cstr_error()));
        if (name == "cstr::is_null") {
            std::string t = new_temp();
            emit(t + " =w ceql " + args[0].s + ", 0");
            return Value{t_bool(), t, true};
        }
        if (name == "cstr::null")
            return Value{t_cstr(), "0", true};
        if (name == "ptr::null")
            return Value{t_ptr(), "0", true};

        if (name == "rune::from_u32")
            return call("haze_rune_from_u32", {t_u32()}, t_result(t_rune(), t_utf8_error()));
        if (name == "rune::to_u32")
            return call("haze_rune_to_u32", {t_rune()}, t_u32());
        if (name == "str::rune_count")
            return call("haze_str_rune_count", {t_str()}, t_result(t_u64(), t_utf8_error()));
        if (name == "str::rune_count_lossy")
            return call("haze_str_rune_count_lossy", {t_str()}, t_u64());
        if (name == "str::rune_at")
            return call("haze_str_rune_at", {t_str(), t_u64()}, t_result(t_rune(), t_utf8_error()));
        if (name == "str::runes")
            return call("haze_str_runes", {t_str()}, t_result(t_list(t_rune()), t_utf8_error()));
        if (name == "str::runes_lossy")
            return call("haze_str_runes_lossy", {t_str()}, t_list(t_rune()));
        if (name == "str::slice_runes")
            return call("haze_str_slice_runes", {t_str(), t_u64(), t_u64()},
                        t_result(t_str(), t_utf8_error()));
        if (name == "str::slice_runes_lossy")
            return call("haze_str_slice_runes_lossy", {t_str(), t_u64(), t_u64()}, t_str());

        if (name == "bytes::new")
            return call("haze_bytes_new", {t_u64()}, t_bytes());
        if (name == "bytes::from_ptr")
            return call("haze_bytes_from_ptr", {t_ptr(), t_u64()}, t_bytes());
        if (name == "bytes::from_str")
            return call("haze_bytes_from_str", {t_str()}, t_bytes());
        if (name == "bytes::to_str")
            return call("haze_bytes_to_str", {t_bytes()}, t_str());
        if (name == "bytes::append")
            return call("haze_bytes_append", {t_bytes(), t_u8()}, t_bytes());
        if (name == "bytes::slice")
            return call("haze_bytes_slice", {t_bytes(), t_u64(), t_u64()}, t_bytes());
        if (name == "str::slice")
            return call("haze_str_slice", {t_str(), t_u64(), t_u64()}, t_str());
        if (name == "bytes::ptr")
            return call("haze_bytes_ptr", {t_bytes()}, t_ptr());

        if (name == "print") {
            TypePtr t = args[0].ty;
            if (t->kind == Type::Kind::I8 || t->kind == Type::Kind::I16 ||
                t->kind == Type::Kind::I32)
                return call("haze_print_i32", {t_i32()}, t_void());
            if (t->kind == Type::Kind::U8 || t->kind == Type::Kind::U16 ||
                t->kind == Type::Kind::U32)
                return call("haze_print_u32", {t_u32()}, t_void());
            if (t->kind == Type::Kind::I64)
                return call("haze_print_i64", {t_i64()}, t_void());
            if (t->kind == Type::Kind::U64)
                return call("haze_print_u64", {t_u64()}, t_void());
            if (t->kind == Type::Kind::F64)
                return call("haze_print_f64", {t_f64()}, t_void());
            if (t->kind == Type::Kind::Rune)
                return call("haze_print_u32", {t_u32()}, t_void());
            if (t->kind == Type::Kind::Bool)
                return call("haze_print_bool", {t_bool()}, t_void());
            return call("haze_print_str", {t_str()}, t_void());
        }

        if (name == "immix::alloc") {
            args.push_back(Value{t_i32(), "0", true});
            return call("haze_alloc_slow", {t_i32(), t_i32()}, t_ptr());
        }

        if (name == "immix::store") {
            Value p = coerce(args[0], t_ptr());
            Value off = coerce(args[1], t_i64());
            Value val = coerce(args[2], t_ptr());
            std::string addr = new_temp();
            emit(addr + " =l add " + p.s + ", " + off.s);
            emit("storel " + val.s + ", " + addr);
            return Value{};
        }

        if (name == "immix::load") {
            Value p = coerce(args[0], t_ptr());
            Value off = coerce(args[1], t_i64());
            std::string addr = new_temp();
            emit(addr + " =l add " + p.s + ", " + off.s);
            std::string v = new_temp();
            emit(v + " =l loadl " + addr);
            return Value{t_ptr(), v, true};
        }

        if (name == "immix::alive")
            return call("haze_gc_object_alive", {t_ptr()}, t_bool());

        if (name == "immix::collect")
            return call("haze_gc_collect", {}, t_void());

        if (name == "immix::verify")
            return call("haze_gc_verify", {}, t_void());

        if (name == "immix::pin")
            return call("haze_pin", {t_ptr()}, t_void());

        if (name == "immix::unpin")
            return call("haze_unpin", {t_ptr()}, t_void());

        if (!memoized_ && inline_depth_ == 0 && name == fn_->name && can_inline_self(*fn_))
            return gen_inline_call(*fn_, args);

        auto callee_fn = functions_by_name_.find(name);
        if (callee_fn != functions_by_name_.end() && can_inline_function(*callee_fn->second))
            return gen_inline_call(*callee_fn->second, args);

        auto it = sigs_.find(name);
        if (it == sigs_.end())
            throw Error(e.pos, "unknown function '" + name + "'");
        const FuncSig& sig = it->second;
        std::ostringstream s;
        if (sig.ret->kind != Type::Kind::Void)
            s << new_temp() << " ="
              << ((sig.is_extern || sig.c_abi) ? c_abi_type(sig.ret) : signature_type(sig.ret))
              << " ";
        s << "call $" << (sig.is_extern ? sig.extern_symbol : func_sym(name)) << "(";
        for (size_t i = 0; i < args.size(); i++) {
            if (i)
                s << ", ";
            Value v = coerce(args[i], sig.params[i]);
            s << ((sig.is_extern || sig.c_abi) ? c_abi_type(sig.params[i])
                                               : signature_type(sig.params[i]))
              << " " << v.s;
        }
        s << ")";
        emit(s.str());
        if (sig.ret->kind != Type::Kind::Void) {
            std::string full = s.str();
            auto pos = full.find(" =");
            return root_temp(Value{sig.ret, full.substr(0, pos), true});
        }
        return Value{};
    }

    /// Inline the capacity-hit path of a single-element list push.  The slow
    /// path handles growth and is the only part that needs a runtime call.
    void gen_list_push_fast(Local& l, Value old, const std::string& bits, size_t stride,
                            bool scan, const std::string& byte_value = {}) {
        Value len = load_at(old, kObjectHeader, t_i32());
        Value cap = load_at(old, kObjectHeader + 4, t_i32());
        std::string cmp = new_temp();
        emit(cmp + " =w csltw " + len.s + ", " + cap.s);
        std::string fast = new_label("push.fast");
        std::string slow = new_label("push.slow");
        std::string done = new_label("push.done");
        branch(Value{t_bool(), cmp, true}, fast, slow);

        start_block(fast);
        Value idx = coerce(len, t_i64());
        std::string off = new_temp();
        emit(off + " =l mul " + idx.s + ", " + std::to_string(stride));
        std::string base = new_temp();
        emit(base + " =l add " + old.s + ", " + std::to_string(kObjectHeader + 8));
        std::string addr = new_temp();
        emit(addr + " =l add " + base + ", " + off);
        if (program_.immix_real && scan && stride == 8)
            emit_store_with_barrier(old, addr, bits, "storel");
        else if (stride == 1)
            emit("storeb " + (byte_value.empty() ? bits : byte_value) + ", " + addr);
        else
            emit(std::string("store") + (stride == 4 ? "w" : "l") + " " + bits + ", " + addr);
        std::string next = new_temp();
        emit(next + " =w add " + len.s + ", 1");
        std::string lenaddr = new_temp();
        emit(lenaddr + " =l add " + old.s + ", " + std::to_string(kObjectHeader));
        emit("storew " + next + ", " + lenaddr);
        jump(done);

        start_block(slow);
        std::string t = new_temp();
        emit(t + " =l call $haze_list_push_scan(l " + old.s + ", l " + bits + ", w " +
             std::to_string(stride) + ", w " + std::to_string(scan ? 1 : 0) + ")");
        store_local(l, Value{l.ty, t, true});
        jump(done);
        start_block(done);
    }

    void gen_str_builder_append(Local& l, Value old, Value rhs, const Expr* rhs_expr) {
        const std::string* literal = nullptr;
        if (rhs_expr && rhs_expr->kind == Expr::Kind::String && rhs_expr->text.size() <= 64)
            literal = &rhs_expr->text;

        if (!literal) {
            std::string t = new_temp();
            emit(t + " =l call $haze_str_builder_append(l " + old.s + ", l " + rhs.s + ")");
            store_local(l, root_temp(Value{l.ty, t, true}));
            return;
        }

        size_t n = literal->size();
        std::string lenaddr = new_temp();
        emit(lenaddr + " =l add " + old.s + ", 8");
        std::string capaddr = new_temp();
        emit(capaddr + " =l add " + old.s + ", 16");
        std::string len = new_temp();
        emit(len + " =l loadl " + lenaddr);
        std::string cap = new_temp();
        emit(cap + " =l loadl " + capaddr);
        std::string need = new_temp();
        emit(need + " =l add " + len + ", " + std::to_string(n + 1));
        std::string fits = new_temp();
        emit(fits + " =w culel " + need + ", " + cap);
        std::string fast = new_label("str.fast");
        std::string slow = new_label("str.slow");
        std::string done = new_label("str.done");
        branch(Value{t_bool(), fits, true}, fast, slow);

        start_block(fast);
        std::string cur = new_temp();
        emit(cur + " =l add " + old.s + ", 24");
        std::string cur2 = new_temp();
        emit(cur2 + " =l add " + cur + ", " + len);
        cur = cur2;
        for (size_t i = 0; i < n; i++) {
            emit("storeb " + std::to_string(static_cast<unsigned char>((*literal)[i])) + ", " +
                 cur);
            std::string next = new_temp();
            emit(next + " =l add " + cur + ", 1");
            cur = next;
        }
        emit("storeb 0, " + cur);
        std::string newlen = new_temp();
        emit(newlen + " =l add " + len + ", " + std::to_string(n));
        emit("storel " + newlen + ", " + lenaddr);
        jump(done);

        start_block(slow);
        std::string t = new_temp();
        emit(t + " =l call $haze_str_builder_append(l " + old.s + ", l " + rhs.s + ")");
        store_local(l, root_temp(Value{l.ty, t, true}));
        jump(done);
        start_block(done);
    }

    void gen_stmt(Stmt& s) {
        switch (s.kind) {
        case Stmt::Kind::Let:
        case Stmt::Kind::Var: {
            Value v = gen_expr(*s.expr);
            TypePtr ty = s.decl_type ? s.decl_type : s.expr->ty;
            v = coerce(v, ty);
            bool builder = str_builder_decls_.count(&s) != 0;
            if (builder) {
                std::string t = new_temp();
                emit(t + " =l call $haze_str_builder_new(l " + v.s + ")");
                v = root_temp(Value{t_str(), t, true});
            }
            Local& local = declare_local(s.name, ty, v);
            if (builder)
                local.str_builder = true;
            break;
        }
        case Stmt::Kind::Assign: {
            if (&s == suppress_advance_stmt_)
                break;
            if (s.expr->kind != Expr::Kind::Var) {
                if (s.expr->kind == Expr::Kind::Index && s.expr->lhs->ty &&
                    s.expr->lhs->ty->kind == Type::Kind::Map) {
                    gen_map_assign(s);
                    index_cache_.clear();
                    break;
                }
                Value owner;
                Value addr = gen_lvalue(*s.expr, &owner);
                bool byte_list_store =
                    s.expr->kind == Expr::Kind::Index && s.expr->lhs->ty &&
                    s.expr->lhs->ty->kind == Type::Kind::List &&
                    byte_list_element(s.expr->lhs->ty->elem);
                bool byte_store = (s.expr->kind == Expr::Kind::Index && s.expr->lhs->ty &&
                                   s.expr->lhs->ty->kind == Type::Kind::Bytes) ||
                                  byte_list_store;
                std::string store =
                    std::string("store") + (byte_store ? "b" : store_suffix(s.expr->ty));
                auto load_old = [&]() {
                    if (byte_list_store)
                        return load_list_element(addr.s, s.expr->lhs->ty->elem);
                    return load_at(addr, 0, s.expr->ty);
                };
                if (s.op == "=") {
                    Value v = gen_expr(*s.rhs);
                    v = coerce(v, s.expr->ty);
                    if (byte_list_store && s.rhs->kind == Expr::Kind::Bool && !s.rhs->bval)
                        v = Value{t_bool(), zero_byte_temp(), true};
                    if (program_.immix_real && owner.valid && trace_slot(s.expr->ty) &&
                        qbe_type(s.expr->ty) == "l")
                        emit_store_with_barrier(owner, addr.s, v.s, store);
                    else
                        emit(store + " " + v.s + ", " + addr.s);
                } else if (s.op == "+=" && s.expr->ty && s.expr->ty->kind == Type::Kind::Str) {
                    Value old = load_at(addr, 0, s.expr->ty);
                    Value rhs = coerce(gen_expr(*s.rhs), s.expr->ty);
                    std::string t = new_temp();
                    emit(t + " =l call $haze_str_concat(l " + old.s + ", l " + rhs.s + ")");
                    Value joined = root_temp(Value{t_str(), t, true});
                    if (program_.immix_real && owner.valid)
                        emit_store_with_barrier(owner, addr.s, joined.s, store);
                    else
                        emit(store + " " + joined.s + ", " + addr.s);
                } else {
                    Value old = load_old();
                    Value rhs = coerce(gen_expr(*s.rhs), s.expr->ty);
                    std::string ins = s.op == "+="   ? "add"
                                      : s.op == "-=" ? "sub"
                                      : s.op == "*=" ? "mul"
                                      : s.op == "/=" ? "div"
                                                     : "rem";
                    std::string t = new_temp();
                    emit(t + " =" + qbe_type(s.expr->ty) + " " + ins + " " + old.s + ", " + rhs.s);
                    emit(store + " " + t + ", " + addr.s);
                }
                index_cache_.clear();
                break;
            }
            Local* l = lookup_local(s.expr->text);
            if (!l)
                throw Error(s.pos, "undefined variable '" + s.expr->text + "'");
            if (s.op == "=") {
                Value v = gen_expr(*s.rhs);
                v = coerce(v, l->ty);
                if (l->str_builder) {
                    std::string t = new_temp();
                    emit(t + " =l call $haze_str_builder_new(l " + v.s + ")");
                    v = root_temp(Value{t_str(), t, true});
                }
                store_local(*l, v);
            } else {
                Value old = load_slot(l->slot, l->ty);
                if (l->ty->kind == Type::Kind::List && s.op == "+=") {
                    size_t stride = list_element_size(l->ty->elem);
                    if (s.rhs->kind == Expr::Kind::List && s.rhs->args.size() == 1) {
                        Value elem = coerce(gen_expr(*s.rhs->args[0]), l->ty->elem);
                        std::string bits = elem.s;
                        if (qbe_type(l->ty->elem) == "d") {
                            std::string casted = new_temp();
                            emit(casted + " =l cast " + elem.s);
                            bits = casted;
                        } else if (qbe_type(l->ty->elem) != "l") {
                            std::string widened = new_temp();
                            emit(widened + " =l extuw " + elem.s);
                            bits = widened;
                        }
                        gen_list_push_fast(*l, old, bits, stride, trace_slot(l->ty->elem),
                                           elem.s);
                    } else {
                        Value rhs = coerce(gen_expr(*s.rhs), l->ty);
                        std::string t = new_temp();
                        emit(t + " =l call $haze_list_extend_scan(l " + old.s + ", l " + rhs.s +
                             ", w " + std::to_string(stride) + ", w " +
                             std::to_string(trace_slot(l->ty->elem) ? 1 : 0) + ")");
                        store_local(*l, Value{l->ty, t, true});
                    }
                    index_cache_.clear();
                    break;
                }
                if (l->ty->kind == Type::Kind::Str && s.op == "+=") {
                    Value rhs = coerce(gen_expr(*s.rhs), l->ty);
                    if (l->str_builder) {
                        gen_str_builder_append(*l, old, rhs, s.rhs.get());
                    } else {
                        std::string t = new_temp();
                        emit(t + " =l call $haze_str_concat(l " + old.s + ", l " + rhs.s + ")");
                        store_local(*l, root_temp(Value{l->ty, t, true}));
                    }
                    index_cache_.clear();
                    break;
                }
                Value rhs = gen_expr(*s.rhs);
                rhs = coerce(rhs, l->ty);
                std::string ins = s.op == "+="   ? "add"
                                  : s.op == "-=" ? "sub"
                                  : s.op == "*=" ? "mul"
                                  : s.op == "/=" ? "div"
                                                 : "rem";
                std::string t = new_temp();
                emit(t + " =" + qbe_type(l->ty) + " " + ins + " " + old.s + ", " + rhs.s);
                store_local(*l, Value{l->ty, t, true});
            }
            index_cache_.clear();
            break;
        }
        case Stmt::Kind::Return: {
            if (s.expr) {
                Value v = gen_expr(*s.expr);
                v = coerce(v, fn_->ret);
                emit_ret(v, true);
            } else {
                emit_ret_void();
            }
            break;
        }
        case Stmt::Kind::Assert: {
            if (s.compile_time)
                break;
            Value v = gen_expr(*s.expr);
            std::string ok = new_label("assert.ok");
            std::string fail = new_label("assert.fail");
            branch(v, ok, fail);
            start_block(fail);
            std::string message = "assertion failed";
            if (!fn_->test_name.empty()) {
                message += " in test \"" + fn_->test_name + "\"";
                std::string name_sym = intern_string(fn_->test_name);
                emit("call $haze_test_fail(l $" + name_sym + ")");
            }
            message += " (" + source_name_ + ":" + std::to_string(s.pos.line) + ")";
            panic_block(message);
            start_block(ok);
            break;
        }
        case Stmt::Kind::ForRange:
            gen_for_range(s);
            break;
        case Stmt::Kind::ForIn:
            gen_for_in(s);
            break;
        case Stmt::Kind::ForCond:
            gen_for_cond(s);
            break;
        case Stmt::Kind::Break:
            emit_defers_down_to(loops_.back().defer_depth);
            if (!terminated())
                jump(loops_.back().break_label);
            break;
        case Stmt::Kind::Continue:
            emit_defers_down_to(loops_.back().defer_depth);
            if (!terminated())
                jump(loops_.back().continue_label);
            break;
        case Stmt::Kind::Expr:
            if (!gen_discard_expr(*s.expr))
                gen_expr(*s.expr);
            break;
        case Stmt::Kind::Block:
            gen_block_stmt(*s.block);
            break;
        case Stmt::Kind::Defer: {
            DeferEntry entry;
            entry.expr = s.expr.get();
            entry.block = s.block.get();
            entry.flag_slot = alloc_defer_flag();
            entry.locals = capture_visible_locals();
            emit("storew 1, " + entry.flag_slot);
            if (defer_scopes_.empty())
                break;
            defer_scopes_.back().push_back(std::move(entry));
            break;
        }
        }
    }

    void gen_gc_poll() {
        if (!gc_poll_)
            return;
        if (gc_pending_addr_.empty()) {
            gc_pending_addr_ = new_temp();
            emit(gc_pending_addr_ + " =l copy $haze_gc_pending");
        }
        std::string flag = new_temp();
        emit(flag + " =w loadw " + gc_pending_addr_);
        std::string slow = new_label("gc.poll");
        std::string cont = new_label("gc.cont");
        emit("jnz " + flag + ", " + slow + ", " + cont);
        blocks_[cur_].terminated = true;
        start_block(slow);
        emit("call $haze_gc_poll()");
        jump(cont);
        start_block(cont);
    }

    // Loop invariants are proven at compile time by the verifier; only ones
    // prefixed with `runtime` are checked here, once per iteration.
    void gen_invariants(Stmt& s) {
        if (program_.release)
            return;
        for (size_t i = 0; i < s.invariants.size(); i++) {
            if (!s.invariants[i])
                continue;
            bool runtime = i < s.invariants_runtime.size() && s.invariants_runtime[i];
            if (!runtime)
                continue;
            guard_runtime_contract(*s.invariants[i], "loop invariant", s.invariants[i]->pos);
        }
    }

    bool loop_needs_gc_poll(const Stmt& s) {
        if (!gc_poll_)
            return false;
        // Safepoints only need to run where this thread can trigger or join a
        // collection.  A loop whose condition and body cannot allocate cannot
        // start a collection, so polling there merely taxes every iteration;
        // the enclosing root frame still keeps any live managed values visible
        // if another thread requests a collection.
        if (s.cond && expr_may_alloc(*s.cond, fn_->name))
            return true;
        return s.block && block_may_alloc(*s.block, fn_->name);
    }

    bool should_unroll_range(const Stmt& s) {
        static const bool disabled = std::getenv("HAZE_NO_LOOP_UNROLL") != nullptr;
        if (disabled || !s.block || !s.invariants.empty())
            return false;
        if (block_has_loop(*s.block) || block_may_alloc(*s.block, fn_->name) ||
            block_declares_managed(*s.block))
            return false;
        int budget = 128;
        return block_fits(*s.block, budget);
    }

    void gen_for_range(Stmt& s) {
        Value lo = gen_expr(*s.lo);
        Value hi = gen_expr(*s.hi);
        TypePtr it;
        if ((lo.ty && lo.ty->kind == Type::Kind::U64) || (hi.ty && hi.ty->kind == Type::Kind::U64))
            it = t_u64();
        else if ((lo.ty && lo.ty->kind == Type::Kind::I64) ||
                 (hi.ty && hi.ty->kind == Type::Kind::I64))
            it = t_i64();
        else if ((lo.ty && lo.ty->kind == Type::Kind::U32) ||
                 (hi.ty && hi.ty->kind == Type::Kind::U32))
            it = t_u32();
        else
            it = t_i32();
        lo = coerce(lo, it);
        hi = coerce(hi, it);

        std::string i_slot = alloc_slot(it);
        std::string hi_slot = alloc_slot(it);
        emit("store" + store_suffix(it) + " " + lo.s + ", " + i_slot);
        emit("store" + store_suffix(it) + " " + hi.s + ", " + hi_slot);

        std::string cond = new_label("for.cond");
        std::string body = new_label("for.body");
        std::string incr = new_label("for.incr");
        std::string end = new_label("for.end");

        push_scope();
        Local loopvar;
        loopvar.ty = it;
        loopvar.slot = i_slot;

        RangeInfo loop_range;
        bool stable_var = s.block && !block_assigns_name(*s.block, s.name);
        if (stable_var) {
            RangeInfo lo_r = analyze_range(*s.lo);
            RangeInfo hi_r = analyze_range(*s.hi);
            if (lo_r.lower_known) {
                loop_range.lower_known = true;
                loop_range.lower = lo_r.lower;
            }
            if (hi_r.upper_known) {
                loop_range.upper_known = true;
                loop_range.upper_coeff = hi_r.upper_coeff;
                loop_range.upper_len_key = hi_r.upper_len_key;
                loop_range.upper_offset = hi_r.upper_offset - 1;
            }
        }
        bool track_range =
            stable_var && (!block_has_var_assignment(*s.block) || loop_range.upper_len_key.empty());

        scopes_.back()[s.name] = loopvar;
        if (track_range && loop_range.lower_known && loop_range.upper_known)
            var_ranges_[i_slot] = loop_range;

        std::unordered_map<std::string, ListMetaCacheEntry> saved_list_cache;
        prepare_loop_list_cache(s, saved_list_cache);

        auto saved_affine_cache = affine_cache_;
        size_t affine_mark = affine_entries_.size();
        affine_marks_.push_back(affine_mark);
        std::vector<std::pair<Expr*, long long>> affine_exprs;
        if (stable_var && s.block)
            collect_affine_block(*s.block, i_slot, affine_exprs);
        std::vector<std::pair<const Expr*, AffineInfo>> pending_affine;
        for (auto& item : affine_exprs) {
            Expr* expr = item.first;
            if (!expr->ty || !is_int(expr->ty))
                continue;
            AffineInfo info;
            info.ty = expr->ty;
            info.step = item.second;
            info.slot = alloc_slot(info.ty);
            Value init = gen_bound_expr(*expr, i_slot, lo);
            if (!init.valid)
                continue;
            init = coerce(init, info.ty);
            emit("store" + store_suffix(info.ty) + " " + init.s + ", " + info.slot);
            pending_affine.push_back({expr, info});
        }
        for (auto& item : pending_affine) {
            affine_cache_[item.first] = item.second;
            affine_entries_.push_back(item.first);
        }

        bool poll = loop_needs_gc_poll(s);

        if (!should_unroll_range(s)) {
            start_block(cond);
            if (poll)
                gen_gc_poll();
            gen_invariants(s);
            Value iv = load_slot(i_slot, it);
            Value hv = load_slot(hi_slot, it);
            std::string c = new_temp();
            emit(c + " =w " + (is_unsigned_int(it) ? "cult" : "cslt") +
                 (qbe_type(it) == "l" ? "l " : "w ") + iv.s + ", " + hv.s);
            branch(Value{t_bool(), c, true}, body, end);

            start_block(body);
            loops_.push_back(LoopCtx{end, incr, defer_scopes_.size()});
            gen_block_stmt(*s.block);
            loops_.pop_back();
            if (!terminated())
                jump(incr);

            start_block(incr);
            iv = load_slot(i_slot, it);
            std::string one = "1";
            std::string n = new_temp();
            emit(n + " =" + qbe_type(it) + " add " + iv.s + ", " + one);
            emit("store" + store_suffix(it) + " " + n + ", " + i_slot);
            advance_affine_cache();
            jump(cond);

            start_block(end);
            var_ranges_.erase(i_slot);
            affine_cache_ = std::move(saved_affine_cache);
            affine_entries_.resize(affine_mark);
            affine_marks_.pop_back();
            list_meta_cache_ = std::move(saved_list_cache);
            pop_scope();
            return;
        }

        /// Unroll a small scalar loop by eight.  The fast loop only runs while
        /// at least eight full iterations remain; the tail loop handles the last
        /// 0..7 iterations with the original one-at-a-time shape.  This removes
        /// most of the branch and induction overhead without changing semantics.
        constexpr int kUnroll = 16;

        // Version a loop when every list index it performs can be bounded from
        // the induction variable.  The unchecked copy runs only when a single
        // preheader check proves the accesses in range; otherwise the checked
        // copy preserves the usual panic behavior.
        std::vector<Expr*> bound_indices;
        if (track_range && block_bounds_versionable(*s.block)) {
            std::vector<Expr*> indexes;
            block_collect_index_exprs(*s.block, indexes);
            for (Expr* idx : indexes) {
                if (!idx->lhs || idx->lhs->kind != Expr::Kind::Var || !idx->rhs)
                    continue;
                Local* base = lookup_local(idx->lhs->text);
                if (!base || !base->ty || base->ty->kind != Type::Kind::List)
                    continue;
                if (!bound_expr_supported(*idx->rhs))
                    continue;
                RangeInfo r = analyze_range(*idx->rhs);
                if (!r.lower_known || r.lower < 0 || !r.upper_known || r.upper_coeff != 0 ||
                    r.upper_offset < r.lower || r.upper_offset > INT32_MAX)
                    continue;
                long long coeff = 0;
                if (!affine_in_slot(*idx->rhs, i_slot, coeff) || coeff > INT32_MAX ||
                    coeff < -static_cast<long long>(INT32_MAX))
                    continue;
                bound_indices.push_back(idx);
            }
        }

        std::string unchecked_entry;
        std::string checked_entry;
        std::string version_join;
        if (!bound_indices.empty()) {
            unchecked_entry = new_label("bounds.unchecked");
            checked_entry = new_label("bounds.checked");
            version_join = new_label("bounds.join");
            for (Expr* idx : bound_indices) {
                long long coeff = 0;
                affine_in_slot(*idx->rhs, i_slot, coeff);
                Value endpoint = lo;
                if (coeff > 0) {
                    std::string t = new_temp();
                    emit(t + " =" + qbe_type(it) + " sub " + hi.s + ", 1");
                    endpoint = Value{it, t, true};
                }
                Value maxv = gen_bound_expr(*idx->rhs, i_slot, endpoint);
                Local* base = lookup_local(idx->lhs->text);
                Value basev = load_slot(base->slot, base->ty);
                Value lenv = load_at(basev, kObjectHeader, t_i32());
                std::string ok = new_temp();
                if (qbe_type(maxv.ty) == "l") {
                    Value len64 = coerce(lenv, t_i64());
                    emit(ok + " =w csgtl " + len64.s + ", " + maxv.s);
                } else {
                    Value max32 = coerce(maxv, t_i32());
                    emit(ok + " =w csgtw " + lenv.s + ", " + max32.s);
                }
                std::string next = new_label("bounds.next");
                branch(Value{t_bool(), ok, true}, next, checked_entry);
                start_block(next);
            }
            jump(unchecked_entry);
        }

        auto emit_unrolled_loop = [&]() {
            std::string loop_end = new_label("for.end");
            std::string fast_limit_slot = alloc_slot(it);
            std::string fast_entry = new_label("for.fast.entry");
            std::string fast_cond = new_label("for.fast.cond");
            std::string fast_body = new_label("for.fast.body");
            std::string slow_cond = new_label("for.slow.cond");
            std::string slow_body = new_label("for.slow.body");
            std::string slow_incr = new_label("for.slow.incr");

            std::string enough = new_temp();
            emit(enough + " =w " + (is_unsigned_int(it) ? "cuge" : "csge") +
                 (qbe_type(it) == "l" ? "l " : "w ") + hi.s + ", " + std::to_string(kUnroll));
            branch(Value{t_bool(), enough, true}, fast_entry, slow_cond);

            start_block(fast_entry);
            std::string limit = new_temp();
            emit(limit + " =" + qbe_type(it) + " sub " + hi.s + ", " + std::to_string(kUnroll));
            emit("store" + store_suffix(it) + " " + limit + ", " + fast_limit_slot);
            jump(fast_cond);

            start_block(fast_cond);
            if (poll)
                gen_gc_poll();
            Value iv = load_slot(i_slot, it);
            Value fv = load_slot(fast_limit_slot, it);
            std::string fc = new_temp();
            emit(fc + " =w " + (is_unsigned_int(it) ? "cule" : "csle") +
                 (qbe_type(it) == "l" ? "l " : "w ") + iv.s + ", " + fv.s);
            branch(Value{t_bool(), fc, true}, fast_body, slow_cond);

            std::string block_label = fast_body;
            for (int k = 0; k < kUnroll; k++) {
                start_block(block_label);
                gen_invariants(s);
                std::string copy_incr = new_label("for.fast.incr");
                loops_.push_back(LoopCtx{loop_end, copy_incr, defer_scopes_.size()});
                gen_block_stmt(*s.block);
                loops_.pop_back();
                if (!terminated())
                    jump(copy_incr);

                start_block(copy_incr);
                iv = load_slot(i_slot, it);
                std::string n = new_temp();
                emit(n + " =" + qbe_type(it) + " add " + iv.s + ", 1");
                emit("store" + store_suffix(it) + " " + n + ", " + i_slot);
                advance_affine_cache();
                if (k + 1 < kUnroll)
                    block_label = new_label("for.fast.body");
            }
            jump(fast_cond);

            start_block(slow_cond);
            if (poll)
                gen_gc_poll();
            gen_invariants(s);
            iv = load_slot(i_slot, it);
            Value hv = load_slot(hi_slot, it);
            std::string sc = new_temp();
            emit(sc + " =w " + (is_unsigned_int(it) ? "cult" : "cslt") +
                 (qbe_type(it) == "l" ? "l " : "w ") + iv.s + ", " + hv.s);
            branch(Value{t_bool(), sc, true}, slow_body, loop_end);

            start_block(slow_body);
            loops_.push_back(LoopCtx{loop_end, slow_incr, defer_scopes_.size()});
            gen_block_stmt(*s.block);
            loops_.pop_back();
            if (!terminated())
                jump(slow_incr);

            start_block(slow_incr);
            iv = load_slot(i_slot, it);
            std::string sn = new_temp();
            emit(sn + " =" + qbe_type(it) + " add " + iv.s + ", 1");
            emit("store" + store_suffix(it) + " " + sn + ", " + i_slot);
            advance_affine_cache();
            jump(slow_cond);

            start_block(loop_end);
        };

        if (!bound_indices.empty()) {
            for (Expr* idx : bound_indices)
                bounds_prechecked_.insert(idx->rhs.get());
            start_block(unchecked_entry);
            emit_unrolled_loop();
            jump(version_join);

            bounds_prechecked_.clear();
            start_block(checked_entry);
            emit_unrolled_loop();
            jump(version_join);

            start_block(version_join);
        } else {
            emit_unrolled_loop();
        }

        var_ranges_.erase(i_slot);
        affine_cache_ = std::move(saved_affine_cache);
        affine_entries_.resize(affine_mark);
        affine_marks_.pop_back();
        list_meta_cache_ = std::move(saved_list_cache);
        pop_scope();
    }

    void gen_for_in(Stmt& s) {
        Value listv = gen_expr(*s.expr);
        if (listv.ty && listv.ty->kind == Type::Kind::Map) {
            TypePtr key_type = listv.ty->key;
            Value map = root_temp(listv);
            size_t key_stride = list_element_size(key_type);
            bool key_scan = trace_slot(key_type);
            std::string keys = new_temp();
            emit(keys + " =l call $haze_map_keys(l " + map.s + ", w " + std::to_string(key_stride) +
                 ", w " + std::to_string(key_scan ? 1 : 0) + ")");
            listv = root_temp(Value{t_list(key_type), keys, true});
        }
        TypePtr lt = listv.ty;
        TypePtr elem = lt->elem;
        size_t stride = list_element_size(elem);

        push_scope();
        std::string hidden = "$iter" + std::to_string(next_slot_);
        Local listl = declare_local(hidden, lt, listv);

        std::string i_slot = alloc_slot(t_i32());
        emit("storew 0, " + i_slot);
        Value len = load_at(listv, kObjectHeader, t_i32());
        std::string len_slot = alloc_slot(t_i32());
        emit("storew " + len.s + ", " + len_slot);

        Value zero{elem, "0", true};
        Local eleml = declare_local(s.name, elem, zero);

        std::string cond = new_label("forin.cond");
        std::string body = new_label("forin.body");
        std::string incr = new_label("forin.incr");
        std::string end = new_label("forin.end");

        start_block(cond);
        if (loop_needs_gc_poll(s))
            gen_gc_poll();
        gen_invariants(s);
        Value iv = load_slot(i_slot, t_i32());
        Value lv = load_slot(len_slot, t_i32());
        std::string c = new_temp();
        emit(c + " =w csltw " + iv.s + ", " + lv.s);
        branch(Value{t_bool(), c, true}, body, end);

        start_block(body);
        Value base = load_slot(listl.slot, lt);
        Value idx = coerce(iv, t_i64());
        std::string off = new_temp();
        emit(off + " =l mul " + idx.s + ", " + std::to_string(stride));
        std::string addr = new_temp();
        emit(addr + " =l add " + base.s + ", " + std::to_string(kObjectHeader + 8));
        std::string final_addr = new_temp();
        emit(final_addr + " =l add " + addr + ", " + off);
        Value ev = load_list_element(final_addr, elem);
        store_local(eleml, ev);

        loops_.push_back(LoopCtx{end, incr, defer_scopes_.size()});
        gen_block_stmt(*s.block);
        loops_.pop_back();
        if (!terminated())
            jump(incr);

        start_block(incr);
        iv = load_slot(i_slot, t_i32());
        std::string n = new_temp();
        emit(n + " =w add " + iv.s + ", 1");
        emit("storew " + n + ", " + i_slot);
        jump(cond);

        start_block(end);
        pop_scope();
    }

    bool const_except_slot(const Expr& e, const std::string& slot, long long v, long long& out,
                           int depth = 0) {
        if (depth > 64)
            return false;
        switch (e.kind) {
        case Expr::Kind::Int:
            if (e.unsigned_literal)
                return false;
            out = e.ival;
            return true;
        case Expr::Kind::Var: {
            Local* l = lookup_local(e.text);
            if (!l || l->slot != slot)
                return false;
            out = v;
            return true;
        }
        case Expr::Kind::Unary: {
            if (e.op != "-" || !e.lhs || !const_except_slot(*e.lhs, slot, v, out, depth + 1))
                return false;
            out = -out;
            return true;
        }
        case Expr::Kind::Binary: {
            long long a = 0, b = 0;
            if (!e.lhs || !e.rhs || !const_except_slot(*e.lhs, slot, v, a, depth + 1) ||
                !const_except_slot(*e.rhs, slot, v, b, depth + 1))
                return false;
            if (e.op == "+")
                return !__builtin_add_overflow(a, b, &out);
            if (e.op == "-")
                return !__builtin_sub_overflow(a, b, &out);
            if (e.op == "*")
                return !__builtin_mul_overflow(a, b, &out);
            return false;
        }
        default:
            return false;
        }
    }

    int expr_count_assigns(const Expr& e, const std::string& name) {
        int n = (e.kind == Expr::Kind::Assign && e.lhs && e.lhs->kind == Expr::Kind::Var &&
                 e.lhs->text == name)
                    ? 1
                    : 0;
        if (e.kind == Expr::Kind::Lambda)
            return n;
        if (e.lhs)
            n += expr_count_assigns(*e.lhs, name);
        if (e.rhs)
            n += expr_count_assigns(*e.rhs, name);
        if (e.cond)
            n += expr_count_assigns(*e.cond, name);
        if (e.then_e)
            n += expr_count_assigns(*e.then_e, name);
        if (e.else_e)
            n += expr_count_assigns(*e.else_e, name);
        if (e.arrow)
            n += expr_count_assigns(*e.arrow, name);
        for (auto& a : e.args)
            if (a)
                n += expr_count_assigns(*a, name);
        for (auto& arm : e.arms)
            if (arm.body)
                n += expr_count_assigns(*arm.body, name);
        if (e.block)
            n += block_count_assigns(*e.block, name);
        return n;
    }

    int block_count_assigns(const Block& b, const std::string& name) {
        int n = 0;
        for (auto& st : b.stmts) {
            if (st->kind == Stmt::Kind::Assign && st->expr &&
                st->expr->kind == Expr::Kind::Var && st->expr->text == name)
                n++;
            if (st->expr)
                n += expr_count_assigns(*st->expr, name);
            if (st->rhs)
                n += expr_count_assigns(*st->rhs, name);
            if (st->cond)
                n += expr_count_assigns(*st->cond, name);
            if (st->lo)
                n += expr_count_assigns(*st->lo, name);
            if (st->hi)
                n += expr_count_assigns(*st->hi, name);
            if (st->block)
                n += block_count_assigns(*st->block, name);
        }
        return n;
    }

    bool while_body_advances_var(const Block& b, const std::string& name, long long& inc_max,
                                 const Expr*& inc_out) {
        inc_out = nullptr;
        int total = block_count_assigns(b, name);
        if (total == 0) {
            inc_max = 0;
            return true;
        }
        if (total != 1 || b.stmts.empty())
            return false;
        const Stmt& last = *b.stmts.back();
        if (last.kind != Stmt::Kind::Assign || !last.expr ||
            last.expr->kind != Expr::Kind::Var || last.expr->text != name)
            return false;
        const Expr* inc = nullptr;
        if (last.op == "+=") {
            inc = last.rhs.get();
        } else if (last.op == "=" && last.rhs && last.rhs->kind == Expr::Kind::Binary &&
                   last.rhs->op == "+" && last.rhs->lhs &&
                   last.rhs->lhs->kind == Expr::Kind::Var && last.rhs->lhs->text == name) {
            inc = last.rhs->rhs.get();
        }
        if (!inc)
            return false;
        // The increment must be loop-invariant so its statically analyzed
        // range stays valid for every iteration (an assignment inside the
        // body could otherwise make the advance negative or overflow).
        if (inc->kind == Expr::Kind::Var) {
            Local* l = lookup_local(inc->text);
            if (!l || !l->ty || !is_int(l->ty) || block_count_assigns(b, inc->text) != 0)
                return false;
        } else if (inc->kind != Expr::Kind::Int) {
            return false;
        }
        RangeInfo r = analyze_range(*inc);
        if (!r.lower_known || r.lower <= 0 || !r.upper_known || r.upper_coeff != 0 ||
            r.upper_offset < 0 || r.upper_offset > INT32_MAX)
            return false;
        inc_max = r.upper_offset;
        inc_out = inc;
        return true;
    }

    bool expr_has_break_or_continue(const Expr& e) {
        if (e.kind == Expr::Kind::Lambda)
            return false;
        if (e.block && block_has_break_or_continue(*e.block))
            return true;
        if (e.cond && expr_has_break_or_continue(*e.cond))
            return true;
        if (e.then_e && expr_has_break_or_continue(*e.then_e))
            return true;
        if (e.else_e && expr_has_break_or_continue(*e.else_e))
            return true;
        for (auto& a : e.args)
            if (a && expr_has_break_or_continue(*a))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_has_break_or_continue(*arm.body))
                return true;
        return false;
    }

    bool block_has_break_or_continue(const Block& b) {
        for (auto& s : b.stmts) {
            if (s->kind == Stmt::Kind::Break || s->kind == Stmt::Kind::Continue)
                return true;
            if (s->block && block_has_break_or_continue(*s->block))
                return true;
            if (s->expr && expr_has_break_or_continue(*s->expr))
                return true;
            if (s->rhs && expr_has_break_or_continue(*s->rhs))
                return true;
            if (s->cond && expr_has_break_or_continue(*s->cond))
                return true;
            if (s->lo && expr_has_break_or_continue(*s->lo))
                return true;
            if (s->hi && expr_has_break_or_continue(*s->hi))
                return true;
        }
        return false;
    }

    bool expr_uses_var_outside_indexes(const Expr& e, const std::string& name,
                                       const std::unordered_set<const Expr*>& cached_indexes) {
        if (e.kind == Expr::Kind::Var)
            return e.text == name;
        if (e.kind == Expr::Kind::Lambda)
            return false;
        if (e.kind == Expr::Kind::Index && cached_indexes.count(&e))
            return e.lhs && expr_uses_var_outside_indexes(*e.lhs, name, cached_indexes);
        if (e.lhs && expr_uses_var_outside_indexes(*e.lhs, name, cached_indexes))
            return true;
        if (e.rhs && expr_uses_var_outside_indexes(*e.rhs, name, cached_indexes))
            return true;
        if (e.cond && expr_uses_var_outside_indexes(*e.cond, name, cached_indexes))
            return true;
        if (e.then_e && expr_uses_var_outside_indexes(*e.then_e, name, cached_indexes))
            return true;
        if (e.else_e && expr_uses_var_outside_indexes(*e.else_e, name, cached_indexes))
            return true;
        if (e.arrow && expr_uses_var_outside_indexes(*e.arrow, name, cached_indexes))
            return true;
        for (auto& a : e.args)
            if (a && expr_uses_var_outside_indexes(*a, name, cached_indexes))
                return true;
        for (auto& arm : e.arms)
            if (arm.body && expr_uses_var_outside_indexes(*arm.body, name, cached_indexes))
                return true;
        if (e.block && block_uses_var_outside_indexes(*e.block, name, cached_indexes, nullptr))
            return true;
        return false;
    }

    bool block_uses_var_outside_indexes(const Block& b, const std::string& name,
                                        const std::unordered_set<const Expr*>& cached_indexes,
                                        const Stmt* skip) {
        for (auto& s : b.stmts) {
            if (&*s == skip)
                continue;
            if (s->expr && expr_uses_var_outside_indexes(*s->expr, name, cached_indexes))
                return true;
            if (s->rhs && expr_uses_var_outside_indexes(*s->rhs, name, cached_indexes))
                return true;
            if (s->cond && expr_uses_var_outside_indexes(*s->cond, name, cached_indexes))
                return true;
            if (s->lo && expr_uses_var_outside_indexes(*s->lo, name, cached_indexes))
                return true;
            if (s->hi && expr_uses_var_outside_indexes(*s->hi, name, cached_indexes))
                return true;
            if (s->block && block_uses_var_outside_indexes(*s->block, name, cached_indexes, skip))
                return true;
        }
        return false;
    }

    struct WhilePtrPlan {
        const Expr* node = nullptr;
        std::string list_key;
        long long offset = 0;
        size_t stride = 1;
    };

    struct WhileFusionPlan {
        std::string slot;
        TypePtr ty;
        long long upper = 0;
        long long first_offset = 0;
        std::vector<const Expr*> prechecked;
        std::vector<std::string> list_keys;
        std::vector<long long> list_offsets;
        std::vector<WhilePtrPlan> pointers;
        const Expr* inc = nullptr;
        long long inc_value = 0;
        long long inc_max = 0;
        bool inc_const = false;
        bool can_unroll = false;
        // When the induction variable is only read through the prechecked
        // index expressions and the final advance statement, the unrolled
        // copies can skip the per-copy advance and apply one bulk update.
        bool bulk_advance = false;
        const Stmt* advance_stmt = nullptr;
    };

    bool plan_while_fusion(Stmt& s, WhileFusionPlan& plan) {
        if (!s.block || !s.cond || !s.invariants.empty() || program_.profile)
            return false;
        const Expr& c = *s.cond;
        if (c.kind != Expr::Kind::Binary || !c.lhs || !c.rhs)
            return false;
        std::vector<Expr*> cond_indexes;
        collect_index_exprs(const_cast<Expr&>(c), cond_indexes);
        for (Expr* idx : cond_indexes)
            if (idx->lhs && idx->lhs->kind == Expr::Kind::Var) {
                Local* l = lookup_local(idx->lhs->text);
                if (l && l->ty && l->ty->kind == Type::Kind::List)
                    return false;
            }

        // Orient the comparison so the induction variable is on the left.
        const Expr* var = nullptr;
        const Expr* lim = nullptr;
        bool inclusive = false;
        if ((c.op == "<=" || c.op == "<") && c.lhs->kind == Expr::Kind::Var) {
            var = c.lhs.get();
            lim = c.rhs.get();
            inclusive = c.op == "<=";
        } else if ((c.op == ">=" || c.op == ">") && c.rhs->kind == Expr::Kind::Var) {
            var = c.rhs.get();
            lim = c.lhs.get();
            inclusive = c.op == ">=";
        } else {
            return false;
        }
        Local* l = lookup_local(var->text);
        if (!l || !l->ty || qbe_type(l->ty) != "w" || !is_int(l->ty))
            return false;
        long long bound = 0;
        if (!const_int_expr(*lim, bound))
            return false;
        long long upper = inclusive ? bound : bound - 1;
        if (upper < 0 || upper > INT32_MAX)
            return false;
        if (!block_bounds_versionable(*s.block))
            return false;
        long long inc_max = 0;
        const Expr* inc = nullptr;
        if (!while_body_advances_var(*s.block, var->text, inc_max, inc))
            return false;
        if (upper + inc_max > INT32_MAX)
            return false;
        if (inc) {
            if (inc->kind == Expr::Kind::Int) {
                plan.inc_const = true;
                plan.inc_value = inc->ival;
            } else if (inc->kind == Expr::Kind::Var) {
                Local* il = lookup_local(inc->text);
                if (!il || !il->ty || qbe_type(il->ty) != "w" || !is_int(il->ty))
                    return false;
            } else {
                return false;
            }
            plan.inc = inc;
        }
        constexpr long long kUnrollBy = 8;
        plan.can_unroll = inc && !block_has_break_or_continue(*s.block) &&
                          upper + (kUnrollBy - 1) * inc_max <= INT32_MAX;

        std::vector<Expr*> indexes;
        block_collect_index_exprs(*s.block, indexes);
        for (Expr* idx : indexes) {
            if (!idx->lhs || idx->lhs->kind != Expr::Kind::Var || !idx->rhs)
                continue;
            Local* base = lookup_local(idx->lhs->text);
            if (!base || !base->ty || base->ty->kind != Type::Kind::List)
                continue;
            long long at0 = 0, at1 = 0;
            if (!const_except_slot(*idx->rhs, l->slot, 0, at0) ||
                !const_except_slot(*idx->rhs, l->slot, 1, at1) || at1 - at0 != 1 || at0 < 0)
                continue;
            if (upper + at0 > INT32_MAX)
                return false;
            std::string key;
            if (!expr_local_key(*idx->lhs, key) || !list_meta_cache_.count(key))
                return false;
            if (plan.prechecked.empty())
                plan.first_offset = at0;
            plan.list_keys.push_back(key);
            plan.list_offsets.push_back(at0);
            // Bounds elimination is keyed by the index expression node.
            plan.prechecked.push_back(idx->rhs.get());
            plan.pointers.push_back(
                WhilePtrPlan{idx, key, at0, list_element_size(base->ty->elem)});
        }
        if (plan.prechecked.empty())
            return false;
        if (plan.can_unroll && !s.block->stmts.empty()) {
            std::unordered_set<const Expr*> cached_indexes;
            for (auto& pp : plan.pointers)
                cached_indexes.insert(pp.node);
            const Stmt* last = s.block->stmts.back().get();
            if (!block_uses_var_outside_indexes(*s.block, var->text, cached_indexes, last)) {
                plan.bulk_advance = true;
                plan.advance_stmt = last;
            }
        }
        plan.slot = l->slot;
        plan.ty = l->ty;
        plan.upper = upper;
        plan.inc_max = inc_max;
        return true;
    }

    ListMetaCacheEntry* list_meta_by_key(const std::string& key) {
        auto it = list_meta_cache_.find(key);
        return it == list_meta_cache_.end() ? nullptr : &it->second;
    }

    void gen_for_cond(Stmt& s) {
        std::unordered_map<std::string, ListMetaCacheEntry> saved_list_cache;
        prepare_loop_list_cache(s, saved_list_cache);

        WhileFusionPlan plan;
        bool fused = plan_while_fusion(s, plan);

        auto emit_loop_copy = [&](WhileFusionPlan* fp, Value limit) {
            std::string cond = new_label("while.cond");
            std::string body = new_label("while.body");
            std::string end = new_label("while.end");

            start_block(cond);
            if (loop_needs_gc_poll(s))
                gen_gc_poll();
            gen_invariants(s);
            Value c;
            if (fp) {
                Value iv = load_slot(fp->slot, fp->ty);
                std::string t = new_temp();
                emit(t + " =w " + (is_unsigned_int(fp->ty) ? "cultw " : "csltw") + iv.s + ", " +
                     limit.s);
                c = Value{t_bool(), t, true};
            } else {
                c = gen_expr(*s.cond);
            }
            branch(c, body, end);

            start_block(body);
            loops_.push_back(LoopCtx{end, cond, defer_scopes_.size()});
            gen_block_stmt(*s.block);
            loops_.pop_back();
            if (!terminated())
                jump(cond);

            start_block(end);
        };

        if (!fused) {
            emit_loop_copy(nullptr, Value{});
            list_meta_cache_ = std::move(saved_list_cache);
            return;
        }

        // Preheader: prove the induction variable starts non-negative, that
        // every participating list is exactly long enough for the comparison
        // to double as an in-bounds check, and derive the loop limit from the
        // runtime length so it stays in a register across the loop.
        std::string ok;
        Value v0 = load_slot(plan.slot, plan.ty);
        if (!is_unsigned_int(plan.ty)) {
            std::string g = new_temp();
            emit(g + " =w csgew " + v0.s + ", 0");
            ok = g;
        }
        for (size_t i = 0; i < plan.list_keys.size(); i++) {
            ListMetaCacheEntry* meta = list_meta_by_key(plan.list_keys[i]);
            if (!meta)
                fused = false;
            if (!meta)
                break;
            long long expected = plan.upper + plan.list_offsets[i] + 1;
            std::string eq = new_temp();
            emit(eq + " =w ceqw " + meta->len.s + ", " + std::to_string(expected));
            if (ok.empty()) {
                ok = eq;
            } else {
                std::string both = new_temp();
                emit(both + " =w and " + ok + ", " + eq);
                ok = both;
            }
        }
        if (!fused || ok.empty()) {
            emit_loop_copy(nullptr, Value{});
            list_meta_cache_ = std::move(saved_list_cache);
            return;
        }

        // Induction-variable and strength-reduced pointer setup.  The fused
        // loop already proved the list is long enough, so the fast path can
        // walk an element pointer instead of rebuilding the address from the
        // index on every iteration.
        Value incv;
        Value inc64;
        if (plan.inc) {
            if (plan.inc_const) {
                incv = Value{t_i32(), std::to_string(plan.inc_value), true};
            } else {
                Local* il = lookup_local(plan.inc->text);
                incv = load_slot(il->slot, il->ty);
            }
            std::string w = new_temp();
            emit(w + " =l " + (is_unsigned_int(incv.ty) ? "extuw " : "extsw ") + incv.s);
            inc64 = Value{t_i64(), w, true};
        }
        std::string v64;
        if (plan.inc)
            v64 = new_temp();
        if (plan.inc)
            emit(v64 + " =l " + (is_unsigned_int(plan.ty) ? "extuw " : "extsw ") + v0.s);

        struct PtrRuntime {
            const Expr* node;
            std::string temp;
            std::string advance;
        };
        std::vector<PtrRuntime> ptrs;
        for (auto& pp : plan.pointers) {
            ListMetaCacheEntry* meta = list_meta_by_key(pp.list_key);
            if (!meta) {
                fused = false;
                break;
            }
            std::string off = v64;
            if (pp.stride != 1) {
                std::string t = new_temp();
                emit(t + " =l mul " + v64 + ", " + std::to_string(pp.stride));
                off = t;
            }
            if (pp.offset != 0) {
                std::string t = new_temp();
                emit(t + " =l add " + off + ", " + std::to_string(pp.offset * pp.stride));
                off = t;
            }
            std::string p = new_temp();
            emit(p + " =l add " + meta->data.s + ", " + off);
            std::string adv;
            if (plan.inc) {
                if (pp.stride == 1) {
                    adv = inc64.s;
                } else {
                    adv = new_temp();
                    emit(adv + " =l mul " + inc64.s + ", " + std::to_string(pp.stride));
                }
            }
            ptrs.push_back(PtrRuntime{pp.node, p, adv});
        }
        if (!fused) {
            emit_loop_copy(nullptr, Value{});
            list_meta_cache_ = std::move(saved_list_cache);
            return;
        }

        // Comparing element pointers avoids rebuilding the induction value
        // and constant loop bound in every condition block.
        const WhilePtrPlan& first_ptr = plan.pointers.front();
        ListMetaCacheEntry* first_meta = list_meta_by_key(first_ptr.list_key);
        long long first_count = plan.upper + 1 + first_ptr.offset;
        Value ptr_limit;
        {
            std::string bytes = std::to_string(first_count * static_cast<long long>(first_ptr.stride));
            std::string t = new_temp();
            emit(t + " =l add " + first_meta->data.s + ", " + bytes);
            ptr_limit = Value{t_ptr(), t, true};
        }
        Value ptr_limit_k;
        constexpr long long kUnrollBy = 8;
        if (plan.can_unroll) {
            Value back;
            long long back_const =
                (kUnrollBy - 1) * plan.inc_value * static_cast<long long>(first_ptr.stride);
            if (plan.inc_const) {
                back = Value{t_i64(), std::to_string(back_const), true};
            } else {
                std::string t = new_temp();
                emit(t + " =l mul " + inc64.s + ", " +
                     std::to_string((kUnrollBy - 1) * static_cast<long long>(first_ptr.stride)));
                back = Value{t_i64(), t, true};
            }
            std::string t = new_temp();
            emit(t + " =l sub " + ptr_limit.s + ", " + back.s);
            ptr_limit_k = Value{t_ptr(), t, true};
        }

        std::string fast_entry = new_label("while.fast");
        std::string checked_entry = new_label("while.checked");
        std::string join = new_label("while.join");
        branch(Value{t_bool(), ok, true}, fast_entry, checked_entry);

        auto saved_prechecked = bounds_prechecked_;
        auto saved_addr_cache = index_addr_cache_;
        for (const Expr* idx : plan.prechecked)
            bounds_prechecked_.insert(idx);
        for (auto& ptr : ptrs)
            index_addr_cache_[ptr.node] = Value{t_ptr(), ptr.temp, true};

        start_block(fast_entry);
        {
            std::string tail_cond = new_label("while.tail.cond");
            std::string tail_body = new_label("while.tail.body");
            std::string end = new_label("while.fast.end");

            auto advance_ptrs = [&]() {
                if (terminated())
                    return;
                for (auto& ptr : ptrs)
                    if (!ptr.advance.empty())
                        emit(ptr.temp + " =l add " + ptr.temp + ", " + ptr.advance);
            };

            if (plan.can_unroll) {
                std::string ucond = new_label("while.unroll.cond");
                std::string ubody = new_label("while.unroll.body");
                start_block(ucond);
                std::string c1 = new_temp();
                emit(c1 + " =w cultl " + ptrs.front().temp + ", " + ptr_limit_k.s);
                branch(Value{t_bool(), c1, true}, ubody, tail_cond);

                start_block(ubody);
                suppress_advance_stmt_ = plan.bulk_advance ? plan.advance_stmt : nullptr;
                for (int k = 0; k < kUnrollBy; k++) {
                    gen_block_stmt(*s.block);
                    if (terminated())
                        break;
                    advance_ptrs();
                }
                suppress_advance_stmt_ = nullptr;
                if (!terminated()) {
                    if (plan.bulk_advance) {
                        Value bulk;
                        if (plan.inc_const) {
                            bulk = Value{t_i32(),
                                         std::to_string(kUnrollBy * plan.inc_value), true};
                        } else {
                            std::string t = new_temp();
                            emit(t + " =w mul " + incv.s + ", " +
                                 std::to_string(kUnrollBy));
                            bulk = Value{t_i32(), t, true};
                        }
                        Value vv = load_slot(plan.slot, plan.ty);
                        std::string t = new_temp();
                        emit(t + " =w add " + vv.s + ", " + bulk.s);
                        emit("store" + store_suffix(plan.ty) + " " + t + ", " + plan.slot);
                    }
                    jump(ucond);
                }
            }

            start_block(tail_cond);
            std::string c = new_temp();
            emit(c + " =w cultl " + ptrs.front().temp + ", " + ptr_limit.s);
            branch(Value{t_bool(), c, true}, tail_body, end);

            start_block(tail_body);
            loops_.push_back(LoopCtx{end, tail_cond, defer_scopes_.size()});
            gen_block_stmt(*s.block);
            loops_.pop_back();
            advance_ptrs();
            if (!terminated())
                jump(tail_cond);

            start_block(end);
        }
        bounds_prechecked_ = std::move(saved_prechecked);
        index_addr_cache_ = std::move(saved_addr_cache);
        jump(join);

        start_block(checked_entry);
        emit_loop_copy(nullptr, Value{});
        jump(join);

        start_block(join);
        list_meta_cache_ = std::move(saved_list_cache);
    }
};

} // namespace

std::string generate_qbe(Program& program, const std::string& source_name) {
    Gen g(program, source_name);
    return g.run();
}

} // namespace haze
