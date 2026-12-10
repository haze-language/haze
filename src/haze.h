#ifndef HAZE_H
#define HAZE_H

#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace haze {

struct Pos {
    int line = 1;
    int col = 1;
};

struct DiagnosticLabel {
    Pos pos;
    Pos end;
    std::string message;
};

struct Error : std::runtime_error {
    Pos pos;
    Pos end;
    std::string primary_message;
    std::vector<DiagnosticLabel> labels;
    std::vector<std::string> notes;
    std::vector<std::string> hints;
    std::vector<std::shared_ptr<Error>> extra;

    Error(Pos p, const std::string& msg) : std::runtime_error(msg), pos(p) {}
    Error(const std::string& msg, Pos p) : std::runtime_error(msg), pos(p) {}

    Error& at(Pos p) {
        end = p;
        return *this;
    }
    Error& primary(const std::string& message) {
        primary_message = message;
        return *this;
    }
    Error& label(Pos p, Pos e, const std::string& message) {
        labels.push_back(DiagnosticLabel{p, e, message});
        return *this;
    }
    Error& note(const std::string& message) {
        notes.push_back(message);
        return *this;
    }
    Error& hint(const std::string& message) {
        hints.push_back(message);
        return *this;
    }
};

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Type;
using TypePtr = std::shared_ptr<Type>;

struct Field {
    std::string name;
    TypePtr type;
    bool pub = false;
    Pos pos;
};

struct Variant {
    std::string name;
    std::vector<Field> fields;
    Pos pos;
};

struct Type {
    enum class Kind {
        Void,
        I8,
        I16,
        I32,
        I64,
        U8,
        U16,
        U32,
        U64,
        F64,
        Bool,
        Str,
        Rune,
        CStr,
        Ptr,
        Bytes,
        List,
        Map,
        Record,
        ExternRecord,
        Sum,
        Enum,
        Option,
        Result,
        GenericRef,
        Function,
        Param,
        Unknown
    };
    Kind kind = Kind::Unknown;
    TypePtr elem;
    TypePtr err;
    TypePtr key;
    TypePtr value;
    std::string name;
    TypePtr base;
    std::vector<std::string> type_params;
    std::vector<Field> fields;
    std::vector<Variant> variants;
    std::vector<TypePtr> params;
    TypePtr ret;
    bool c_abi = false;
    bool pub = false;
    bool refinement = false;
    std::vector<std::shared_ptr<Expr>> invariants;
    Pos pos;
    std::string module;

    bool has_invariants() const {
        return !invariants.empty();
    }
};

TypePtr t_void();
TypePtr t_i8();
TypePtr t_i16();
TypePtr t_i32();
TypePtr t_i64();
TypePtr t_u8();
TypePtr t_u16();
TypePtr t_u32();
TypePtr t_u64();
TypePtr t_f64();
TypePtr t_bool();
TypePtr t_str();
TypePtr t_rune();
TypePtr t_cstr();
TypePtr t_ptr();
TypePtr t_bytes();
TypePtr t_utf8_error();
TypePtr t_cstr_error();
TypePtr t_list(TypePtr elem);
TypePtr t_map(TypePtr key, TypePtr value);
TypePtr t_record(const std::string& name);
TypePtr t_extern_record(const std::string& name);
TypePtr t_sum(const std::string& name);
TypePtr t_enum(const std::string& name);
TypePtr t_option(TypePtr elem);
TypePtr t_result(TypePtr ok, TypePtr err);
TypePtr t_generic_ref(const std::string& name, std::vector<TypePtr> args);
TypePtr instantiate_generic_type(const TypePtr& tmpl, const std::vector<TypePtr>& args);
bool contains_type_param(const TypePtr& t);
TypePtr t_function(std::vector<TypePtr> params, TypePtr ret);
TypePtr t_cfunction(std::vector<TypePtr> params, TypePtr ret);
TypePtr t_param(const std::string& name);
TypePtr t_unknown(const std::string& name);
TypePtr unrefined(const TypePtr& t);
bool same_type(const TypePtr& a, const TypePtr& b);
bool is_int(const TypePtr& t);
bool is_signed_int(const TypePtr& t);
bool is_unsigned_int(const TypePtr& t);
bool is_float(const TypePtr& t);
bool is_rune(const TypePtr& t);
bool is_extern_record(const TypePtr& t);
bool is_narrow_int(const TypePtr& t);
int int_rank(const TypePtr& t);
long long truncate_int(long long v, const TypePtr& t);
bool int_constant_fits(long long v, const TypePtr& t);
bool is_managed(const TypePtr& t);
std::string type_name(const TypePtr& t);
std::string qbe_type(const TypePtr& t);
bool assignable(const TypePtr& to, const TypePtr& from);

struct TargetInfo {
    std::string os = "linux";
    std::string arch = "x86_64";
    std::string family = "unix";
    std::string endian = "little";
    int ptr_width = 64;
};

TargetInfo host_target();
std::string canonical_target(std::string name);
TargetInfo target_for_qbe(const std::string& target);
void set_compile_target(const TargetInfo& target);
const TargetInfo& compile_target();
bool eval_cfg_condition(const Expr& expr);

enum class Tok {
    End,
    Ident,
    Int,
    Float,
    Str,
    InterpStr,
    Arrow,
    EqEq,
    NotEq,
    Le,
    Ge,
    AndAnd,
    OrOr,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Amp,
    Pipe,
    Caret,
    Tilde,
    Shl,
    Shr,
    Assign,
    PlusEq,
    MinusEq,
    StarEq,
    SlashEq,
    PercentEq,
    PlusPlus,
    MinusMinus,
    Dot,
    DotDot,
    Comma,
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Colon,
    ColonColon,
    Bang,
    Lt,
    Gt,
    Question,
    At,
};

struct Token {
    Tok kind = Tok::End;
    std::string text;
    long long ival = 0;
    unsigned long long uval = 0;
    double fval = 0.0;
    Pos pos;
    Pos end;
};

std::vector<Token> lex(const std::string& src);

struct Block;
using BlockPtr = std::unique_ptr<Block>;

struct Param {
    std::string name;
    TypePtr type;
    Pos pos;
};

struct PatternLiteral {
    int kind = 0;
    long long integer = 0;
    double floating = 0.0;
    bool boolean = false;
    std::string string;
};

struct Pattern {
    bool wildcard = false;
    std::string ctor;
    std::vector<std::string> binders;
    std::vector<PatternLiteral> literals;
    std::vector<TypePtr> binder_types;
    Pos pos;
};

struct MatchArm {
    Pattern pat;
    ExprPtr body;
};

struct InterpPart {
    std::string text;
    ExprPtr expr;
    std::string spec;
    TypePtr type;
};

struct Expr {
    enum class Kind {
        Int,
        Float,
        Bool,
        String,
        Var,
        Unary,
        Binary,
        Call,
        If,
        Match,
        Block,
        List,
        RecordLit,
        Field,
        Index,
        Assign,
        Lambda,
        Cast,
        Embed,
        Is,
        Try,
        Interp,
    };
    Kind kind = Kind::Int;
    Pos pos;
    Pos end;
    TypePtr ty;
    long long ival = 0;
    unsigned long long uval = 0;
    double fval = 0.0;
    bool unsigned_literal = false;
    bool bval = false;
    std::string text;
    std::string embedded;
    bool embed_loaded = false;
    std::string op;
    ExprPtr lhs;
    ExprPtr rhs;
    ExprPtr cond;
    ExprPtr then_e;
    ExprPtr else_e;
    ExprPtr arrow;
    std::vector<ExprPtr> args;
    std::vector<std::string> names;
    std::vector<MatchArm> arms;
    std::vector<Param> params;
    TypePtr lambda_ret;
    BlockPtr block;
    Pattern pattern;
    TypePtr lit_type;
    TypePtr ctor_type;
    TypePtr operand_type;
    const Variant* ctor_variant = nullptr;
    int ctor_index = -1;
    std::vector<InterpPart> interp;
    bool checked_construction = false;
    bool needs_runtime_check = false;
    bool const_verified = false;
    bool bounds_verified = false;
    // Set by the verifier for `static if` expressions. 1 = true, 0 = false,
    // -1 = unresolved.
    int verified_branch = -1;
    // True for `static if`, whose condition must be discharged at compile time
    // and whose unselected branch is not emitted.
    bool static_if = false;
    // True for a leading-dot variant expression such as `.JsonNull`, whose
    // sum type must be inferred from the surrounding expected type.
    bool variant_literal = false;
    bool builtin_list_get = false;
    bool builtin_list_reserve = false;
    bool builtin_list_resize = false;
    bool builtin_map_get = false;
    bool builtin_map_remove = false;
    bool builtin_map_has = false;
    bool builtin_map_keys = false;
    bool builtin_map_values = false;
    bool map_literal = false;
    bool method_call = false;
    // Canonical name of an imported free function that a method-call target
    // may fall back to when no built-in or impl method matches.
    std::string method_import;
};

struct Stmt;
using StmtPtr = std::unique_ptr<Stmt>;

struct Stmt {
    enum class Kind {
        Let,
        Var,
        Assign,
        Return,
        Assert,
        ForRange,
        ForIn,
        ForCond,
        Break,
        Continue,
        Expr,
        Block,
        Defer,
    };
    Kind kind = Kind::Expr;
    Pos pos;
    Pos end;
    std::string name;
    std::string op;
    TypePtr decl_type;
    ExprPtr expr;
    ExprPtr rhs;
    ExprPtr cond;
    ExprPtr lo;
    ExprPtr hi;
    std::vector<ExprPtr> invariants;
    // Parallel to `invariants`: true when the clause is marked `runtime`, so it
    // is checked when the loop runs instead of at compile time.
    std::vector<bool> invariants_runtime;
    // For `Assert`, true when written as `static assert`, meaning the verifier
    // must prove it and codegen emits nothing.
    bool compile_time = false;
    BlockPtr block;
};

struct Block {
    Pos pos;
    Pos end;
    std::vector<StmtPtr> stmts;
};

struct Contract {
    enum class Kind { Pre, Post };
    Kind kind = Kind::Pre;
    // When true the clause is prefixed with `runtime` and is checked when the
    // program runs; otherwise it must be discharged at compile time.
    bool runtime = false;
    std::string result_name;
    std::string name;
    std::vector<ExprPtr> args;
    ExprPtr expr;
    Pos pos;
};

struct ContractDecl {
    std::string name;
    std::vector<Param> params;
    std::vector<Contract> bases;
    std::vector<Contract> clauses;
    bool pub = false;
    std::string module;
    Pos pos;
};

struct Global {
    std::string name;
    TypePtr type;
    ExprPtr expr;
    bool pub = false;
    std::string module;
    Pos pos;
};

struct Use {
    std::string module;
    std::vector<std::string> names;
    Pos pos;
};

struct TraitBound {
    std::string name;
    std::vector<TypePtr> args;
    Pos pos;
};

struct Function {
    std::string name;
    std::vector<Param> params;
    TypePtr ret;
    BlockPtr body;
    ExprPtr arrow;
    std::vector<Contract> contracts;
    std::vector<std::string> type_params;
    std::unordered_map<std::string, std::vector<TraitBound>> type_bounds;
    std::vector<Param> captures;
    std::string module;
    std::string extern_symbol;
    bool is_extern = false;
    bool c_abi = false;
    bool pure = false;
    bool pub = false;
    bool is_lambda = false;
    bool is_test = false;
    std::string test_name;
    Pos pos;
};

struct Test {
    std::string name;
    BlockPtr body;
    std::string module;
    Pos pos;
};

struct TraitMethod {
    std::string name;
    std::vector<Param> params;
    TypePtr ret;
    BlockPtr body;
    ExprPtr arrow;
    std::vector<Contract> contracts;
    bool pure = false;
    bool pub = false;
    Pos pos;
};

struct TraitBase {
    std::string name;
    std::vector<TypePtr> args;
    Pos pos;
};

struct TraitDecl {
    std::string name;
    std::vector<std::string> type_params;
    std::vector<TraitBase> bases;
    std::vector<TraitMethod> methods;
    bool pub = false;
    std::string module;
    Pos pos;
};

struct ImplDecl {
    TypePtr target;
    std::string trait_name;
    std::vector<TypePtr> trait_args;
    std::vector<std::unique_ptr<Function>> methods;
    Pos pos;
};

struct Warning {
    Pos pos;
    std::string message;
    bool critic = false;
    std::vector<std::string> notes;
};

struct Program {
    std::vector<std::unique_ptr<Function>> functions;
    std::vector<TypePtr> types;
    std::vector<std::unique_ptr<ContractDecl>> contracts;
    std::vector<std::unique_ptr<TraitDecl>> traits;
    std::vector<std::unique_ptr<ImplDecl>> impls;
    std::vector<Global> globals;
    std::vector<Use> uses;
    std::vector<std::unique_ptr<Test>> tests;
    std::vector<Warning> warnings;
    std::vector<Error> errors;
    std::string module;
    std::vector<std::pair<std::string, std::string>> defines;
    bool release = false;
    bool immix_real = true;
    bool profile = false;
    // Report obligations the verifier could not discharge. Off by default so
    // an unprovable (but not provably false) contract never blocks a build.
    bool critic = false;
    // Treat obligations the verifier could not discharge as compile errors.
    bool strict = false;
    // True for the module that owns `main`; only that module's incompleteness
    // is a hard error, other modules report their obligations as warnings.
    bool roots = false;
    std::string profile_output;
};

Program parse_program(const std::string& src);
Program load_program(const std::string& entry_path);
Program load_program(const std::string& entry_path,
                     const std::unordered_map<std::string, std::string>& overrides);
void set_stdlib_root(const std::string& path);
std::string stdlib_root();
void check_program(Program& program);
void fold_program(Program& program);
ExprPtr eval_constant_expression(Program& program, const Expr& expr);
void verify_program(Program& program);
void verify_program(Program& program);
std::string format_source(const std::string& source);
std::string generate_qbe(Program& program, const std::string& source_name);
std::string format_ast(const Program& program);
std::string expr_to_string(const Expr& expr);
ExprPtr clone_expr(const Expr& src);
ExprPtr substitute_expr(const Expr& src,
                        const std::unordered_map<std::string, const Expr*>& subs);
bool color_enabled(FILE* stream);
std::string format_source_error(const std::string& file, const std::string& source,
                                const Error& error, bool color);
void run_lsp_server();

void set_project_root(const std::string& path);

struct ManifestDependency {
    std::string name;
    std::string vcs;
    std::string url;
    std::string rev;
};

struct BuildConfig {
    std::string target;
    std::string cc;
    std::string runtime;
    std::string automation;
    bool release = false;
    bool immix_real = true;
    bool dynamic = false;
    std::vector<std::string> libs;
    std::vector<std::string> lib_dirs;
    std::vector<std::string> cc_flags;
};

struct Manifest {
    std::string path;
    std::string source;
    std::string name;
    std::string version;
    std::string haze;
    std::string license;
    std::string entry;
    Pos entry_pos{1, 1};
    Pos entry_end{1, 1};
    BuildConfig build;
    std::vector<ManifestDependency> dependencies;
};

std::string find_manifest_root(const std::string& start);
bool load_manifest(const std::string& root, Manifest& manifest);

int project_init(const std::string& name);
int project_add(const std::string& url, const std::string& vcs, const std::string& name);
int project_remove(const std::string& name);
int project_restore(const std::string& name);
int project_upgrade(const std::string& name);
int project_install(const std::string& source, const std::string& vcs,
                    const std::string& haze_path, const std::vector<std::string>& build_args,
                    bool verbose);
std::string infer_vcs_name(const std::string& url);
std::string repository_name(const std::string& url);

enum class DocFormat { Html, Markdown, AsciiDoc };
int generate_docs(const std::string& input, const std::string& output, DocFormat format);

struct FuncSig {
    TypePtr ret;
    std::vector<TypePtr> params;
    std::string extern_symbol;
    bool is_extern = false;
    bool c_abi = false;
};

using SigMap = std::unordered_map<std::string, FuncSig>;

} // namespace haze

#endif
