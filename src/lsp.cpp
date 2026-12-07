#include "haze.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace haze {

namespace {

namespace fs = std::filesystem;

class Json {
public:
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolean = false;
    long long number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    const Json* get(const std::string& key) const {
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }

    std::string str() const {
        return kind == Kind::String ? string : "";
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    Json parse() {
        Json value = value_at();
        skip();
        return value;
    }

private:
    const std::string& text_;
    size_t i_ = 0;

    void skip() {
        while (i_ < text_.size() &&
               (text_[i_] == ' ' || text_[i_] == '\t' || text_[i_] == '\r' || text_[i_] == '\n'))
            i_++;
    }

    bool consume(char c) {
        skip();
        if (i_ < text_.size() && text_[i_] == c) {
            i_++;
            return true;
        }
        return false;
    }

    Json value_at() {
        skip();
        if (i_ >= text_.size())
            return Json{};
        char c = text_[i_];
        if (c == '{')
            return object_at();
        if (c == '[')
            return array_at();
        if (c == '"') {
            Json j;
            j.kind = Json::Kind::String;
            j.string = string_at();
            return j;
        }
        if (c == 't' || c == 'f') {
            Json j;
            j.kind = Json::Kind::Bool;
            if (text_.compare(i_, 4, "true") == 0) {
                j.boolean = true;
                i_ += 4;
            } else if (text_.compare(i_, 5, "false") == 0) {
                i_ += 5;
            }
            return j;
        }
        if (c == 'n') {
            if (text_.compare(i_, 4, "null") == 0)
                i_ += 4;
            return Json{};
        }
        Json j;
        j.kind = Json::Kind::Number;
        size_t start = i_;
        if (i_ < text_.size() && (text_[i_] == '-' || text_[i_] == '+'))
            i_++;
        while (i_ < text_.size() &&
               (std::isdigit(static_cast<unsigned char>(text_[i_])) || text_[i_] == '.' ||
                text_[i_] == 'e' || text_[i_] == 'E' || text_[i_] == '+' || text_[i_] == '-'))
            i_++;
        j.number = std::strtoll(text_.substr(start, i_ - start).c_str(), nullptr, 10);
        return j;
    }

    Json object_at() {
        Json j;
        j.kind = Json::Kind::Object;
        consume('{');
        for (;;) {
            skip();
            if (consume('}'))
                break;
            std::string key = string_at();
            consume(':');
            j.object[key] = value_at();
            skip();
            if (consume(','))
                continue;
            consume('}');
            break;
        }
        return j;
    }

    Json array_at() {
        Json j;
        j.kind = Json::Kind::Array;
        consume('[');
        for (;;) {
            skip();
            if (consume(']'))
                break;
            j.array.push_back(value_at());
            skip();
            if (consume(','))
                continue;
            consume(']');
            break;
        }
        return j;
    }

    std::string string_at() {
        skip();
        if (i_ >= text_.size() || text_[i_] != '"')
            return "";
        i_++;
        std::string out;
        while (i_ < text_.size() && text_[i_] != '"') {
            char c = text_[i_++];
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (i_ >= text_.size())
                break;
            char e = text_[i_++];
            switch (e) {
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'u': {
                unsigned value = 0;
                for (int k = 0; k < 4 && i_ < text_.size(); k++) {
                    char h = text_[i_++];
                    value <<= 4;
                    if (h >= '0' && h <= '9')
                        value += static_cast<unsigned>(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        value += static_cast<unsigned>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        value += static_cast<unsigned>(h - 'A' + 10);
                }
                if (value < 0x80) {
                    out.push_back(static_cast<char>(value));
                } else if (value < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (value >> 6)));
                    out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (value >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
                }
                break;
            }
            default:
                out.push_back(e);
                break;
            }
        }
        if (i_ < text_.size() && text_[i_] == '"')
            i_++;
        return out;
    }
};

std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

std::string json_string(const std::string& s) {
    return "\"" + json_escape(s) + "\"";
}

std::string percent_decode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                if (c >= 'A' && c <= 'F')
                    return c - 'A' + 10;
                return 0;
            };
            out.push_back(static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string percent_encode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned>(c));
            out += buf;
        }
    }
    return out;
}

std::string path_to_uri(const fs::path& path) {
    std::error_code ec;
    fs::path abs = fs::absolute(path, ec);
    return "file://" + percent_encode(abs.generic_string());
}

fs::path uri_to_path(const std::string& uri) {
    std::string s = uri;
    if (s.rfind("file://", 0) == 0)
        s = s.substr(7);
    else if (s.rfind("file:", 0) == 0)
        s = s.substr(5);
    return fs::path(percent_decode(s));
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::vector<std::string> split_text_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::string current;
    for (char c : text) {
        if (c == '\n') {
            if (!current.empty() && current.back() == '\r')
                current.pop_back();
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty() && current.back() == '\r')
        current.pop_back();
    lines.push_back(current);
    return lines;
}

std::string trim_doc_text(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        begin++;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        end--;
    return text.substr(begin, end - begin);
}

std::string doc_comment_before(const std::string& source, int line) {
    if (source.empty() || line < 2)
        return {};
    std::vector<std::string> lines = split_text_lines(source);
    if (line - 2 >= static_cast<int>(lines.size()))
        return {};
    std::vector<std::string> parts;
    for (int i = line - 2; i >= 0; i--) {
        std::string text = trim_doc_text(lines[static_cast<size_t>(i)]);
        if (text.empty())
            break;
        if (text.rfind("///", 0) != 0 && text.rfind("//!", 0) != 0)
            break;
        std::string body = text.substr(3);
        if (!body.empty() && body.front() == ' ')
            body.erase(body.begin());
        parts.push_back(body);
    }
    std::reverse(parts.begin(), parts.end());
    std::string out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i)
            out += '\n';
        out += parts[i];
    }
    return out;
}

std::string normalize_doc_markdown(const std::string& doc) {
    std::istringstream in(doc);
    std::string line;
    std::ostringstream out;
    bool first = true;
    while (std::getline(in, line)) {
        std::string text = trim_doc_text(line);
        if (!first)
            out << '\n';
        first = false;
        if (text.rfind("- ", 0) == 0 || text.rfind("* ", 0) == 0 || text.rfind("+ ", 0) == 0)
            out << "- " << text.substr(2);
        else
            out << text;
    }
    return out.str();
}

std::string contract_clause_text(const Contract& clause) {
    if (!clause.name.empty()) {
        std::string text = clause.name;
        if (!clause.args.empty()) {
            text += "(";
            for (size_t i = 0; i < clause.args.size(); i++) {
                if (i)
                    text += ", ";
                if (clause.args[i])
                    text += expr_to_string(*clause.args[i]);
            }
            text += ")";
        }
        return text;
    }
    if (!clause.expr)
        return {};
    std::string text = clause.kind == Contract::Kind::Pre ? "pre " : "post ";
    if (clause.kind == Contract::Kind::Post && !clause.result_name.empty())
        text += clause.result_name + " => ";
    text += expr_to_string(*clause.expr);
    return text;
}

std::string contract_bullets(const std::vector<std::string>& clauses, const char* heading) {
    if (clauses.empty())
        return {};
    std::string out = std::string("\n\n**") + heading + "**\n\n";
    for (size_t i = 0; i < clauses.size(); i++) {
        if (i)
            out += '\n';
        out += "- `" + clauses[i] + "`";
    }
    return out;
}

std::string invariant_block(const std::vector<std::string>& invariants) {
    if (invariants.empty())
        return {};
    std::string out = "\n\n**Invariants**\n\n```haze\n";
    for (auto& invariant : invariants)
        out += ": invariant " + invariant + "\n";
    out += "```";
    return out;
}

struct DeclInfo {
    enum class Kind { Function, Type, Contract, Global, Field, Method, Trait };
    Kind kind = Kind::Global;
    std::string name;
    std::string signature;
    std::string detail;
    std::string doc;
    std::vector<std::string> contracts;
    std::vector<std::string> invariants;
    bool pub = false;
    fs::path file;
    Pos pos;
    const Type* type = nullptr;
    TypePtr value_type;
    TypePtr ret;
    TypePtr receiver_type;
    std::vector<Param> params;
};

struct ModuleInfo {
    fs::path path;
    std::string text;
    Program program;
    std::vector<Use> uses;
    std::vector<DeclInfo> decls;
    std::vector<DeclInfo> fields;
    std::vector<TypePtr> owned_types;
};

struct Index {
    std::map<std::string, std::unique_ptr<ModuleInfo>> modules;
    std::vector<ModuleInfo*> order;
    std::map<std::string, std::vector<DeclInfo*>> by_name;
};

std::string type_text(const TypePtr& type) {
    return type ? type_name(type) : "?";
}

std::string params_text(const std::vector<Param>& params) {
    std::string s;
    for (size_t i = 0; i < params.size(); i++) {
        if (i)
            s += ", ";
        s += params[i].name + " " + type_text(params[i].type);
    }
    return s;
}

DeclInfo make_function_decl(const Function& fn, const fs::path& path,
                            const std::string& source = {}) {
    DeclInfo d;
    d.kind = DeclInfo::Kind::Function;
    d.name = fn.name;
    d.pub = fn.pub;
    d.file = path;
    d.pos = fn.pos;
    d.doc = doc_comment_before(source, fn.pos.line);
    for (auto& clause : fn.contracts) {
        std::string text = contract_clause_text(clause);
        if (!text.empty())
            d.contracts.push_back(std::move(text));
    }
    std::string sig = "fn " + fn.name + "(" + params_text(fn.params) + ")";
    if (fn.ret)
        sig += " " + type_text(fn.ret);
    d.signature = sig;
    d.detail = sig;
    d.params = fn.params;
    d.ret = fn.ret;
    if (fn.pure)
        d.detail = "pure " + d.detail;
    return d;
}

DeclInfo make_type_decl(const Type& type, const fs::path& path,
                        const std::string& source = {}) {
    DeclInfo d;
    d.kind = DeclInfo::Kind::Type;
    d.name = type.name;
    d.pub = type.pub;
    d.file = path;
    d.pos = type.pos;
    d.type = &type;
    d.doc = doc_comment_before(source, type.pos.line);
    for (auto& invariant : type.invariants) {
        if (invariant)
            d.invariants.push_back(expr_to_string(*invariant));
    }
    if (type.refinement && type.base) {
        d.signature = "type " + type.name + " = " + type_text(type.base);
    } else if (type.kind == Type::Kind::Record) {
        d.signature = "type " + type.name + " {";
        for (auto& f : type.fields)
            d.signature += "\n    " + std::string(f.pub ? "pub " : "") + f.name + " " +
                           type_text(f.type);
        d.signature += "\n}";
    } else if (type.kind == Type::Kind::ExternRecord) {
        d.signature = "type " + type.name + " extern {";
        for (auto& f : type.fields)
            d.signature += "\n    " + std::string(f.pub ? "pub " : "") + f.name + " " +
                           type_text(f.type);
        d.signature += "\n}";
    } else if (type.kind == Type::Kind::Enum) {
        d.signature = "type " + type.name + " enum {";
        for (auto& v : type.variants)
            d.signature += "\n    " + v.name;
        d.signature += "\n}";
    } else {
        d.signature = "type " + type.name + " =";
        for (auto& v : type.variants) {
            d.signature += " | " + v.name;
            if (!v.fields.empty()) {
                d.signature += "(";
                for (size_t i = 0; i < v.fields.size(); i++) {
                    if (i)
                        d.signature += ", ";
                    d.signature += std::string(v.fields[i].pub ? "pub " : "") + v.fields[i].name +
                                   " " + type_text(v.fields[i].type);
                }
                d.signature += ")";
            }
        }
    }
    d.detail = d.signature;
    return d;
}

using TypeSubst = std::map<std::string, TypePtr>;

TypePtr substitute_type_params(const TypePtr& type, const TypeSubst& subst) {
    if (!type)
        return type;
    switch (type->kind) {
    case Type::Kind::Param: {
        auto it = subst.find(type->name);
        return it == subst.end() ? type : it->second;
    }
    case Type::Kind::List:
        return t_list(substitute_type_params(type->elem, subst));
    case Type::Kind::Map:
        return t_map(substitute_type_params(type->key, subst),
                     substitute_type_params(type->value, subst));
    case Type::Kind::Option:
        return t_option(substitute_type_params(type->elem, subst));
    case Type::Kind::Result:
        return t_result(substitute_type_params(type->elem, subst),
                        substitute_type_params(type->err, subst));
    case Type::Kind::Function: {
        std::vector<TypePtr> params;
        for (auto& param : type->params)
            params.push_back(substitute_type_params(param, subst));
        return t_function(std::move(params), substitute_type_params(type->ret, subst));
    }
    case Type::Kind::GenericRef: {
        std::vector<TypePtr> args;
        for (auto& arg : type->params)
            args.push_back(substitute_type_params(arg, subst));
        auto ref = t_generic_ref(type->name, std::move(args));
        ref->base = type->base;
        return ref;
    }
    default:
        return type;
    }
}

void match_param_types(const TypePtr& pattern, const TypePtr& actual, TypeSubst& subst) {
    if (!pattern || !actual)
        return;
    if (pattern->kind == Type::Kind::Param) {
        if (!subst.count(pattern->name))
            subst[pattern->name] = actual;
        return;
    }
    if (pattern->kind == actual->kind) {
        if (pattern->kind == Type::Kind::List) {
            match_param_types(pattern->elem, actual->elem, subst);
        } else if (pattern->kind == Type::Kind::Option) {
            match_param_types(pattern->elem, actual->elem, subst);
        } else if (pattern->kind == Type::Kind::Result) {
            match_param_types(pattern->elem, actual->elem, subst);
            match_param_types(pattern->err, actual->err, subst);
        } else if (pattern->kind == Type::Kind::GenericRef) {
            for (size_t i = 0; i < pattern->params.size() && i < actual->params.size(); i++)
                match_param_types(pattern->params[i], actual->params[i], subst);
        }
    }
}

std::string method_signature_for(const DeclInfo& decl, const TypePtr& receiver) {
    if (decl.params.empty())
        return decl.signature;
    TypeSubst subst;
    subst["Self"] = receiver;
    match_param_types(decl.params.front().type, receiver, subst);
    std::string sig = "fn " + decl.name + "(";
    for (size_t i = 1; i < decl.params.size(); i++) {
        if (i > 1)
            sig += ", ";
        sig += decl.params[i].name + " " +
               type_text(substitute_type_params(decl.params[i].type, subst));
    }
    sig += ")";
    TypePtr ret = substitute_type_params(decl.ret, subst);
    if (ret && ret->kind != Type::Kind::Void)
        sig += " " + type_text(ret);
    return sig;
}

std::string module_relative_name(const fs::path& module, const fs::path& base) {
    std::error_code ec;
    fs::path rel = fs::relative(module, base, ec);
    if (ec)
        rel = module.filename();
    rel.replace_extension();
    return rel.generic_string();
}

fs::path find_module_file(const fs::path& from_dir, const std::string& module) {
    std::error_code ec;
    auto probe = [&](const fs::path& root) -> fs::path {
        fs::path direct = root / fs::path(module + ".hz");
        if (fs::is_regular_file(direct, ec))
            return fs::weakly_canonical(direct, ec);
        fs::path core = root / module / "core.hz";
        if (fs::is_regular_file(core, ec))
            return fs::weakly_canonical(core, ec);
        return {};
    };
    fs::path found = probe(from_dir);
    if (!found.empty())
        return found;
    std::string root = stdlib_root();
    if (!root.empty()) {
        found = probe(fs::path(root));
        if (!found.empty())
            return found;
    }
    return fs::weakly_canonical(from_dir / fs::path(module + ".hz"), ec);
}

class Server {
public:
    void run() {
        std::string body;
        while (read_message(std::cin, body)) {
            Json request;
            try {
                request = JsonParser(body).parse();
            } catch (...) {
                continue;
            }
            handle(request);
            if (exiting_)
                break;
        }
    }

private:
    std::map<std::string, std::string> documents_;
    bool exiting_ = false;

    static bool read_message(std::istream& in, std::string& body) {
        size_t length = 0;
        std::string line;
        bool header = false;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty())
                break;
            header = true;
            if (line.rfind("Content-Length:", 0) == 0) {
                try {
                    length = static_cast<size_t>(std::stoull(line.substr(15)));
                } catch (...) {
                    length = 0;
                }
            }
        }
        if (!header || length == 0)
            return false;
        body.resize(length);
        in.read(&body[0], static_cast<std::streamsize>(length));
        return static_cast<size_t>(in.gcount()) == length;
    }

    static void write_message(const std::string& body) {
        std::cout << "Content-Length: " << body.size() << "\r\n\r\n";
        std::cout.write(body.data(), static_cast<std::streamsize>(body.size()));
        std::cout.flush();
    }

    static void respond(const Json& id, const std::string& result) {
        std::string out = "{\"jsonrpc\":\"2.0\",\"id\":";
        if (id.kind == Json::Kind::Number)
            out += std::to_string(id.number);
        else
            out += json_string(id.str());
        out += ",\"result\":" + result + "}";
        write_message(out);
    }

    static void respond_null(const Json& id) {
        respond(id, "null");
    }

    void handle(const Json& request) {
        const Json* method_json = request.get("method");
        std::string method = method_json ? method_json->str() : "";
        const Json* id = request.get("id");
        const Json* params = request.get("params");

        if (method == "initialize") {
            if (id)
                respond(*id, capabilities());
        } else if (method == "initialized") {
        } else if (method == "shutdown") {
            if (id)
                respond_null(*id);
        } else if (method == "exit") {
            exiting_ = true;
        } else if (method == "textDocument/didOpen") {
            did_open(params);
        } else if (method == "textDocument/didChange") {
            did_change(params);
        } else if (method == "textDocument/didClose") {
            did_close(params);
        } else if (method == "textDocument/completion") {
            if (id)
                handle_completion(*id, params);
        } else if (method == "textDocument/signatureHelp") {
            if (id)
                handle_signature(*id, params);
        } else if (method == "textDocument/hover") {
            if (id)
                handle_hover(*id, params);
        } else if (method == "textDocument/definition") {
            if (id)
                handle_definition(*id, params);
        } else if (id) {
            respond_null(*id);
        }
    }

    static std::string capabilities() {
        return "{\"capabilities\":{\"textDocumentSync\":{\"openClose\":true,\"change\":1},"
               "\"completionProvider\":{\"triggerCharacters\":[\":\",\".\"]},"
               "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
               "\"hoverProvider\":true,\"definitionProvider\":true},"
               "\"serverInfo\":{\"name\":\"haze-lsp\",\"version\":\"0.1\"}}";
    }

    void did_open(const Json* params) {
        if (!params)
            return;
        const Json* doc = params->get("textDocument");
        if (!doc)
            return;
        const Json* uri = doc->get("uri");
        const Json* text = doc->get("text");
        if (!uri || !text)
            return;
        std::error_code ec;
        fs::path path = fs::weakly_canonical(uri_to_path(uri->str()), ec);
        documents_[path.generic_string()] = text->str();
        publish_diagnostics(path);
    }

    void publish_diagnostics(const fs::path& path) {
        std::unordered_map<std::string, std::string> overrides;
        for (auto& entry : documents_)
            overrides[entry.first] = entry.second;

        std::vector<std::string> diagnostics;
        try {
            Program program = load_program(path.string(), overrides);
            bool has_main = false;
            for (auto& fn : program.functions)
                if (fn->name == "main")
                    has_main = true;
            if (!has_main) {
                auto main = std::make_unique<Function>();
                main->name = "main";
                main->ret = t_void();
                main->body = std::make_unique<Block>();
                program.functions.push_back(std::move(main));
            }
            check_program(program);
        } catch (const Error& error) {
            int line = error.pos.line > 0 ? error.pos.line - 1 : 0;
            int character = error.pos.col > 0 ? error.pos.col - 1 : 0;
            int end_line = line;
            int end_character = character + 1;
            if (error.end.line > 0) {
                end_line = error.end.line - 1;
                end_character = error.end.col > 0 ? error.end.col - 1 : 0;
                if (end_line < line || (end_line == line && end_character <= character)) {
                    end_line = line;
                    end_character = character + 1;
                }
            }
            std::string message = error.what();
            for (auto& note : error.notes)
                message += "\nnote: " + note;
            for (auto& hint : error.hints)
                message += "\nhint: " + hint;
            diagnostics.push_back(
                "{\"range\":{\"start\":{\"line\":" + std::to_string(line) + ",\"character\":" +
                std::to_string(character) + "},\"end\":{\"line\":" + std::to_string(end_line) +
                ",\"character\":" + std::to_string(end_character) +
                "}},\"severity\":1,\"source\":\"haze\",\"message\":" + json_string(message) + "}");
        } catch (const std::exception& error) {
            diagnostics.push_back("{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                                  "\"end\":{\"line\":0,\"character\":1}},\"severity\":1,"
                                  "\"source\":\"haze\",\"message\":" +
                                  json_string(error.what()) + "}");
        }

        std::string body =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":"
            "{\"uri\":" +
            json_string(path_to_uri(path)) + ",\"diagnostics\":[";
        for (size_t i = 0; i < diagnostics.size(); i++) {
            if (i)
                body += ",";
            body += diagnostics[i];
        }
        body += "]}}";
        write_message(body);
    }

    void did_change(const Json* params) {
        if (!params)
            return;
        const Json* doc = params->get("textDocument");
        const Json* changes = params->get("contentChanges");
        if (!doc || !changes || changes->array.empty())
            return;
        const Json* uri = doc->get("uri");
        if (!uri)
            return;
        std::error_code ec;
        fs::path path = fs::weakly_canonical(uri_to_path(uri->str()), ec);
        for (auto it = changes->array.rbegin(); it != changes->array.rend(); ++it) {
            const Json* text = it->get("text");
            if (text) {
                documents_[path.generic_string()] = text->str();
                break;
            }
        }
        publish_diagnostics(path);
    }

    void did_close(const Json* params) {
        if (!params)
            return;
        const Json* doc = params->get("textDocument");
        if (!doc)
            return;
        const Json* uri = doc->get("uri");
        if (!uri)
            return;
        std::error_code ec;
        fs::path path = fs::weakly_canonical(uri_to_path(uri->str()), ec);
        documents_.erase(path.generic_string());
        std::string body =
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":"
            "{\"uri\":" +
            json_string(path_to_uri(path)) + ",\"diagnostics\":[]}";
        write_message(body);
    }

    std::string document_text(const fs::path& path) {
        auto it = documents_.find(path.generic_string());
        if (it != documents_.end())
            return it->second;
        return read_file(path);
    }

    std::shared_ptr<Index> build_index(const fs::path& root) {
        auto index = std::make_shared<Index>();
        std::error_code ec;
        fs::path root_path = fs::weakly_canonical(root, ec);
        if (ec)
            root_path = root;
        load_module(*index, root_path, root_path.parent_path());

        for (auto& [key, text] : documents_) {
            fs::path path(key);
            load_module(*index, path, root_path.parent_path());
        }
        return index;
    }

    void fallback_index(ModuleInfo& module) {
        std::vector<std::string> lines = split(module.text);
        std::regex use_re(R"(^\s*use\s+([^\s{]+)\s*(?:\{([^}]*)\})?)");
        std::regex fn_re(R"(^\s*(pub\s+)?(pure\s+)?fn\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\))");
        std::regex contract_re(R"(^\s*(pub\s+)?contract\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\))");
        std::regex type_re(R"(^\s*(pub\s+)?type\s+([A-Za-z_][A-Za-z0-9_]*)\s*([={].*)?$)");
        std::regex global_re(
            R"(^\s*(pub\s+)?const\s+([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*\s*(?:\[[^\]]*\])?))");
        std::regex field_re(
            R"(^\s*(pub\s+)?([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][^\s]*)\s*$)");

        Type* current_type = nullptr;
        for (size_t i = 0; i < lines.size(); i++) {
            const std::string& line = lines[i];
            std::smatch m;
            if (std::regex_search(line, m, use_re)) {
                Use use;
                use.module = m[1].str();
                use.pos = Pos{static_cast<int>(i) + 1, 1};
                if (m[2].matched) {
                    std::string names = m[2].str();
                    std::stringstream ss(names);
                    std::string name;
                    while (std::getline(ss, name, ',')) {
                        size_t a = name.find_first_not_of(" \t");
                        size_t b = name.find_last_not_of(" \t");
                        if (a != std::string::npos)
                            use.names.push_back(name.substr(a, b - a + 1));
                    }
                }
                module.uses.push_back(std::move(use));
            }
            if (std::regex_search(line, m, fn_re)) {
                DeclInfo d;
                d.kind = DeclInfo::Kind::Function;
                d.name = m[3].str();
                d.pub = m[1].matched;
                d.file = module.path;
                size_t at = line.find(d.name);
                d.pos = Pos{static_cast<int>(i) + 1,
                            at == std::string::npos ? 1 : static_cast<int>(at) + 1};
                d.signature = "fn " + d.name + "(" + m[4].str() + ")";
                std::string rest = line.substr(static_cast<size_t>(m.position() + m.length()));
                size_t a = rest.find_first_not_of(" \t");
                if (a != std::string::npos && rest[a] != ':' && rest[a] != '{' && rest[a] != '=' &&
                    rest[a] != '-') {
                    size_t b = rest.find_first_of(" \t:{=", a);
                    d.signature += " " + rest.substr(a, b == std::string::npos ? b : b - a);
                }
                d.doc = doc_comment_before(module.text, static_cast<int>(i) + 1);
                d.detail = d.signature;
                module.decls.push_back(std::move(d));
            }
            if (std::regex_search(line, m, contract_re)) {
                DeclInfo d;
                d.kind = DeclInfo::Kind::Contract;
                d.name = m[2].str();
                d.pub = m[1].matched;
                d.file = module.path;
                size_t at = line.find(d.name);
                d.pos = Pos{static_cast<int>(i) + 1,
                            at == std::string::npos ? 1 : static_cast<int>(at) + 1};
                d.signature = "contract " + d.name + "(" + m[3].str() + ")";
                d.doc = doc_comment_before(module.text, static_cast<int>(i) + 1);
                d.detail = d.signature;
                module.decls.push_back(std::move(d));
            }
            if (std::regex_search(line, m, type_re)) {
                auto type = std::make_shared<Type>();
                type->name = m[2].str();
                type->pub = m[1].matched;
                bool record = !m[3].matched || m[3].str().empty() || m[3].str()[0] == '{';
                type->kind = record ? Type::Kind::Record : Type::Kind::Sum;
                DeclInfo d;
                d.kind = DeclInfo::Kind::Type;
                d.name = type->name;
                d.pub = type->pub;
                d.file = module.path;
                size_t at = line.find(d.name);
                d.pos = Pos{static_cast<int>(i) + 1,
                            at == std::string::npos ? 1 : static_cast<int>(at) + 1};
                d.type = type.get();
                d.signature = "type " + type->name;
                d.doc = doc_comment_before(module.text, static_cast<int>(i) + 1);
                d.detail = d.signature;
                module.decls.push_back(std::move(d));
                module.owned_types.push_back(type);
                current_type = record ? type.get() : nullptr;
                continue;
            }
            if (current_type) {
                std::string trimmed = line;
                size_t a = trimmed.find_first_not_of(" \t");
                if (a != std::string::npos && trimmed[a] == '}') {
                    current_type = nullptr;
                    continue;
                }
                if (std::regex_search(line, m, field_re)) {
                    Field field;
                    field.pub = m[1].matched;
                    field.name = m[2].str();
                    field.type = t_unknown(m[3].str());
                    field.pos = Pos{static_cast<int>(i) + 1, 1};
                    current_type->fields.push_back(field);
                }
            }
            if (std::regex_search(line, m, global_re)) {
                DeclInfo d;
                d.kind = DeclInfo::Kind::Global;
                d.name = m[2].str();
                d.pub = m[1].matched;
                d.file = module.path;
                size_t at = line.find(d.name);
                d.pos = Pos{static_cast<int>(i) + 1,
                            at == std::string::npos ? 1 : static_cast<int>(at) + 1};
                d.signature = "const " + d.name + " " + m[3].str();
                d.doc = doc_comment_before(module.text, static_cast<int>(i) + 1);
                d.detail = d.signature;
                module.decls.push_back(std::move(d));
            }
        }
    }

    void load_module(Index& index, const fs::path& raw_path, const fs::path& base) {
        std::error_code ec;
        fs::path path = fs::weakly_canonical(raw_path, ec);
        if (ec)
            path = raw_path;
        std::string key = path.generic_string();
        if (index.modules.count(key))
            return;

        auto module = std::make_unique<ModuleInfo>();
        module->path = path;
        module->text = document_text(path);
        bool parsed = true;
        if (!module->text.empty()) {
            try {
                module->program = parse_program(module->text);
            } catch (...) {
                module->program = Program{};
                parsed = false;
                fallback_index(*module);
            }
        }
        if (parsed)
            module->uses = module->program.uses;
        module->program.module = module_relative_name(path, base);

        for (auto& fn : module->program.functions) {
            DeclInfo d = make_function_decl(*fn, path, module->text);
            module->decls.push_back(std::move(d));
        }
        for (auto& type : module->program.types) {
            DeclInfo d = make_type_decl(*type, path, module->text);
            module->decls.push_back(std::move(d));
            for (auto& f : type->fields) {
                DeclInfo field;
                field.kind = DeclInfo::Kind::Field;
                field.name = f.name;
                field.pub = type->pub;
                field.file = path;
                field.pos = f.pos;
                field.type = type.get();
                field.value_type = f.type;
                if (f.pos.line > type->pos.line)
                    field.doc = doc_comment_before(module->text, f.pos.line);
                field.signature = f.name + " " + type_text(f.type);
                field.detail = field.signature;
                module->fields.push_back(std::move(field));
            }
        }
        for (auto& c : module->program.contracts) {
            DeclInfo d;
            d.kind = DeclInfo::Kind::Contract;
            d.name = c->name;
            d.pub = c->pub;
            d.file = path;
            d.pos = c->pos;
            d.doc = doc_comment_before(module->text, c->pos.line);
            d.signature = "contract " + c->name + "(" + params_text(c->params) + ")";
            d.detail = d.signature;
            for (auto& base : c->bases) {
                std::string text = "base " + base.name + "(";
                for (size_t i = 0; i < base.args.size(); i++) {
                    if (i)
                        text += ", ";
                    if (base.args[i])
                        text += expr_to_string(*base.args[i]);
                }
                text += ")";
                d.contracts.push_back(std::move(text));
            }
            for (auto& clause : c->clauses) {
                std::string text = contract_clause_text(clause);
                if (!text.empty())
                    d.contracts.push_back(std::move(text));
            }
            module->decls.push_back(std::move(d));
        }
        for (auto& g : module->program.globals) {
            DeclInfo d;
            d.kind = DeclInfo::Kind::Global;
            d.name = g.name;
            d.pub = g.pub;
            d.file = path;
            d.pos = g.pos;
            d.doc = doc_comment_before(module->text, g.pos.line);
            d.value_type = g.type;
            d.signature = "const " + g.name;
            if (g.type)
                d.signature += " " + type_text(g.type);
            d.detail = d.signature;
            module->decls.push_back(std::move(d));
        }
        for (auto& trait : module->program.traits) {
            DeclInfo d;
            d.kind = DeclInfo::Kind::Trait;
            d.name = trait->name;
            d.pub = trait->pub;
            d.file = path;
            d.pos = trait->pos;
            d.doc = doc_comment_before(module->text, trait->pos.line);
            d.signature = "trait " + trait->name;
            for (auto& method : trait->methods)
                d.signature += "\n    fn " + method.name + "(" + params_text(method.params) + ") " +
                               type_text(method.ret);
            d.detail = d.signature;
            module->decls.push_back(std::move(d));
        }
        for (auto& impl : module->program.impls) {
            for (auto& method : impl->methods) {
                DeclInfo d = make_function_decl(*method, path, module->text);
                d.kind = DeclInfo::Kind::Method;
                d.receiver_type = impl->target;
                d.signature = method_signature_for(d, impl->target);
                d.detail = d.signature;
                module->decls.push_back(std::move(d));
            }
        }

        ModuleInfo* saved = module.get();
        index.modules[key] = std::move(module);
        index.order.push_back(saved);

        for (auto& d : saved->decls)
            index.by_name[d.name].push_back(&d);
        for (auto& d : saved->fields)
            index.by_name[d.name].push_back(&d);

        for (auto& use : saved->uses) {
            fs::path target = find_module_file(path.parent_path(), use.module);
            if (fs::is_regular_file(target) || documents_.count(target.generic_string()))
                load_module(index, target, base);
        }
    }

    struct Position {
        int line = 0;
        int character = 0;
    };

    struct DocContext {
        fs::path path;
        std::string text;
        std::vector<std::string> lines;
        ModuleInfo* module = nullptr;
    };

    DocContext context(const Json* params, Index& index) {
        DocContext ctx;
        if (!params)
            return ctx;
        const Json* doc = params->get("textDocument");
        if (!doc)
            return ctx;
        const Json* uri = doc->get("uri");
        if (!uri)
            return ctx;
        std::error_code ec;
        ctx.path = fs::weakly_canonical(uri_to_path(uri->str()), ec);
        ctx.text = document_text(ctx.path);
        ctx.lines = split(ctx.text);
        std::string key = ctx.path.generic_string();
        auto it = index.modules.find(key);
        if (it != index.modules.end())
            ctx.module = it->second.get();
        return ctx;
    }

    static std::vector<std::string> split(const std::string& text) {
        std::vector<std::string> lines;
        std::string cur;
        for (char c : text) {
            if (c == '\n') {
                if (!cur.empty() && cur.back() == '\r')
                    cur.pop_back();
                lines.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty() && cur.back() == '\r')
            cur.pop_back();
        lines.push_back(cur);
        return lines;
    }

    static Position position_of(const Json* params) {
        Position p;
        if (!params)
            return p;
        const Json* pos = params->get("position");
        if (!pos)
            return p;
        if (const Json* line = pos->get("line"))
            p.line = static_cast<int>(line->number);
        if (const Json* character = pos->get("character"))
            p.character = static_cast<int>(character->number);
        return p;
    }

    static std::string line_at(const std::vector<std::string>& lines, int line) {
        if (line < 0 || static_cast<size_t>(line) >= lines.size())
            return "";
        return lines[static_cast<size_t>(line)];
    }

    static std::string word_at(const std::string& line, int character) {
        if (line.empty())
            return "";
        int i = std::clamp(character, 0, static_cast<int>(line.size()));
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        int start = i;
        while (start > 0 && ident(line[start - 1]))
            start--;
        int end = i;
        while (end < static_cast<int>(line.size()) && ident(line[end]))
            end++;
        return line.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
    }

    static std::string location(const DeclInfo& d) {
        int line = d.pos.line > 0 ? d.pos.line - 1 : 0;
        int col = d.pos.col > 0 ? d.pos.col - 1 : 0;
        return "{\"uri\":" + json_string(path_to_uri(d.file)) +
               ",\"range\":{\"start\":{\"line\":" + std::to_string(line) +
               ",\"character\":" + std::to_string(col) +
               "},\"end\":{\"line\":" + std::to_string(line) +
               ",\"character\":" + std::to_string(col) + "}}}";
    }

    std::vector<DeclInfo*> lookup(Index& index, const std::string& name, ModuleInfo* current) {
        std::vector<DeclInfo*> result;
        if (current) {
            for (auto& d : current->decls)
                if (d.name == name)
                    result.push_back(&d);
        }
        auto it = index.by_name.find(name);
        if (it != index.by_name.end()) {
            for (auto* d : it->second) {
                if (std::find(result.begin(), result.end(), d) == result.end())
                    result.push_back(d);
            }
        }
        return result;
    }

    static ModuleInfo* find_used_module(Index& index, ModuleInfo* current,
                                        const std::string& prefix) {
        if (!current)
            return nullptr;
        for (auto& use : current->uses) {
            std::string raw = use.module;
            fs::path p(raw);
            std::string base = p.filename().string();
            std::string stem = p.stem().string();
            if (raw == prefix || base == prefix || stem == prefix)
                return module_by_use(index, current, use);
        }
        auto it = index.modules.find(prefix);
        if (it != index.modules.end())
            return it->second.get();
        for (auto& [key, module] : index.modules) {
            if (module_relative_name(module->path, index.order.empty()
                                                       ? fs::path()
                                                       : index.order.front()->path.parent_path()) ==
                prefix)
                return module.get();
        }
        return nullptr;
    }

    static ModuleInfo* module_by_use(Index& index, ModuleInfo* current, const Use& use) {
        fs::path target = find_module_file(current->path.parent_path(), use.module);
        auto it = index.modules.find(target.generic_string());
        return it == index.modules.end() ? nullptr : it->second.get();
    }

    static Type* find_type(Index& index, ModuleInfo* current, const std::string& name) {
        if (current) {
            for (auto& t : current->program.types)
                if (t->name == name)
                    return t.get();
        }
        auto it = index.by_name.find(name);
        if (it != index.by_name.end()) {
            for (auto* d : it->second) {
                if (d->kind == DeclInfo::Kind::Type && d->type)
                    return const_cast<Type*>(d->type);
            }
        }
        return nullptr;
    }

    static size_t align_up_size(size_t n, size_t a) {
        return (n + a - 1) / a * a;
    }

    static size_t value_slot_size(const TypePtr& t) {
        if (!t)
            return 4;
        std::string q = qbe_type(t);
        return (q == "l" || q == "d") ? 8 : 4;
    }

    static size_t c_scalar_bytes(const TypePtr& t) {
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

    static bool compute_size(Index& index, ModuleInfo* current, const TypePtr& type, size_t& out,
                             int depth = 0) {
        if (!type || depth > 16)
            return false;
        if (type->refinement && type->base)
            return compute_size(index, current, type->base, out, depth + 1);
        auto field_slot = [&](const TypePtr& field) -> size_t {
            TypePtr resolved_field = field;
            if (resolved_field) {
                if (resolved_field->kind == Type::Kind::Unknown) {
                    Type* found = find_type(index, current, resolved_field->name);
                    if (found)
                        resolved_field = TypePtr(found, [](Type*) {});
                } else if (resolved_field->kind == Type::Kind::GenericRef && resolved_field->base) {
                    TypePtr inst =
                        instantiate_generic_type(resolved_field->base, resolved_field->params);
                    if (inst)
                        resolved_field = inst;
                }
            }
            return value_slot_size(resolved_field);
        };
        switch (type->kind) {
        case Type::Kind::Void:
            out = 0;
            return true;
        case Type::Kind::I8:
        case Type::Kind::U8:
            out = 1;
            return true;
        case Type::Kind::I16:
        case Type::Kind::U16:
            out = 2;
            return true;
        case Type::Kind::I32:
        case Type::Kind::U32:
        case Type::Kind::Bool:
        case Type::Kind::Rune:
        case Type::Kind::Enum:
            out = 4;
            return true;
        case Type::Kind::I64:
        case Type::Kind::U64:
        case Type::Kind::F64:
        case Type::Kind::Str:
        case Type::Kind::CStr:
        case Type::Kind::Ptr:
        case Type::Kind::Bytes:
        case Type::Kind::List:
        case Type::Kind::Map:
        case Type::Kind::Option:
        case Type::Kind::Result:
        case Type::Kind::Function:
            out = 8;
            return true;
        case Type::Kind::Record:
        case Type::Kind::ExternRecord: {
            Type* resolved = type.get();
            if (resolved->fields.empty() && !resolved->name.empty()) {
                Type* found = find_type(index, current, resolved->name);
                if (found)
                    resolved = found;
            }
            if (resolved->kind == Type::Kind::ExternRecord) {
                size_t at = 0;
                size_t alignment = 1;
                for (auto& field : resolved->fields) {
                    size_t sz = c_scalar_bytes(field.type);
                    if (sz == 0)
                        return false;
                    alignment = std::max(alignment, sz);
                    at = align_up_size(at, sz) + sz;
                }
                out = align_up_size(at, alignment);
                return true;
            }
            size_t at = 0;
            for (auto& field : resolved->fields) {
                if (!field.type)
                    return false;
                size_t sz = field_slot(field.type);
                at = align_up_size(at, sz) + sz;
            }
            out = 8 + align_up_size(at, 8);
            return true;
        }
        case Type::Kind::Sum: {
            size_t size = 8;
            for (auto& variant : type->variants) {
                size_t at = 8;
                for (auto& field : variant.fields) {
                    if (!field.type)
                        return false;
                    size_t sz = field_slot(field.type);
                    at = align_up_size(at, sz) + sz;
                }
                size = std::max(size, at);
            }
            out = align_up_size(size, 8);
            return true;
        }
        case Type::Kind::GenericRef: {
            if (type->base) {
                TypePtr inst = instantiate_generic_type(type->base, type->params);
                return compute_size(index, current, inst, out, depth + 1);
            }
            Type* found = find_type(index, current, type->name);
            if (found)
                return compute_size(index, current, std::shared_ptr<Type>(found, [](Type*) {}), out,
                                    depth + 1);
            return false;
        }
        case Type::Kind::Unknown: {
            if (type->name.empty())
                return false;
            Type* found = find_type(index, current, type->name);
            if (found)
                return compute_size(index, current, std::shared_ptr<Type>(found, [](Type*) {}), out,
                                    depth + 1);
            return false;
        }
        default:
            return false;
        }
    }

    static std::string type_size_note(Index& index, ModuleInfo* current, const TypePtr& type) {
        size_t bytes = 0;
        if (!compute_size(index, current, type, bytes))
            return "";
        return "\n\nSize: " + std::to_string(bytes) + " bytes";
    }

    static TypePtr borrow_type(const Type* type) {
        return TypePtr(const_cast<Type*>(type), [](Type*) {});
    }

    static TypePtr builtin_type(const std::string& name) {
        if (name == "void")
            return t_void();
        if (name == "i8")
            return t_i8();
        if (name == "i16")
            return t_i16();
        if (name == "i32")
            return t_i32();
        if (name == "i64")
            return t_i64();
        if (name == "u8")
            return t_u8();
        if (name == "u16")
            return t_u16();
        if (name == "u32")
            return t_u32();
        if (name == "u64")
            return t_u64();
        if (name == "f64")
            return t_f64();
        if (name == "bool")
            return t_bool();
        if (name == "str")
            return t_str();
        if (name == "rune")
            return t_rune();
        if (name == "cstr")
            return t_cstr();
        if (name == "ptr")
            return t_ptr();
        if (name == "bytes")
            return t_bytes();
        return nullptr;
    }

    static TypePtr field_type(Index& index, ModuleInfo* current, const TypePtr& base,
                              const std::string& name, int depth = 0) {
        if (!base || depth > 16)
            return nullptr;
        TypePtr t = base;
        if (t->refinement && t->base)
            t = t->base;
        if (t->kind == Type::Kind::List && name == "len")
            return t_i32();
        if (t->kind == Type::Kind::Map && name == "len")
            return t_i32();
        if ((t->kind == Type::Kind::Str || t->kind == Type::Kind::Bytes) && name == "len")
            return t_u64();
        if (t->kind == Type::Kind::Record || t->kind == Type::Kind::ExternRecord) {
            for (auto& field : t->fields)
                if (field.name == name)
                    return field.type;
            Type* found = find_type(index, current, t->name);
            if (found && found != t.get())
                return field_type(index, current, borrow_type(found), name, depth + 1);
        }
        if (t->kind == Type::Kind::Unknown || t->kind == Type::Kind::GenericRef) {
            if (t->kind == Type::Kind::GenericRef && t->base) {
                TypePtr inst = instantiate_generic_type(t->base, t->params);
                if (inst)
                    return field_type(index, current, inst, name, depth + 1);
            }
            Type* found = find_type(index, current, t->name);
            if (found)
                return field_type(index, current, borrow_type(found), name, depth + 1);
        }
        return nullptr;
    }

    static bool receiver_matches(const TypePtr& pattern, const TypePtr& actual) {
        if (!pattern || !actual)
            return false;
        if (pattern->kind == Type::Kind::Param)
            return true;
        TypePtr a = actual;
        if (a->refinement && a->base)
            a = a->base;
        if (same_type(pattern, a))
            return true;
        if (!pattern->name.empty() && pattern->name == a->name &&
            (pattern->kind == Type::Kind::Unknown || a->kind == Type::Kind::Unknown))
            return true;
        if (pattern->kind != a->kind)
            return false;
        switch (pattern->kind) {
        case Type::Kind::List:
            return receiver_matches(pattern->elem, a->elem);
        case Type::Kind::Map:
            return receiver_matches(pattern->key, a->key) &&
                   receiver_matches(pattern->value, a->value);
        case Type::Kind::Option:
            return receiver_matches(pattern->elem, a->elem);
        case Type::Kind::Result:
            return receiver_matches(pattern->elem, a->elem) &&
                   receiver_matches(pattern->err, a->err);
        case Type::Kind::GenericRef:
            if (pattern->name != a->name || pattern->params.size() != a->params.size())
                return false;
            for (size_t i = 0; i < pattern->params.size(); i++)
                if (!receiver_matches(pattern->params[i], a->params[i]))
                    return false;
            return true;
        case Type::Kind::Record:
        case Type::Kind::ExternRecord:
        case Type::Kind::Sum:
        case Type::Kind::Enum:
        case Type::Kind::Unknown:
            return pattern->name == a->name || pattern->name.empty() || a->name.empty();
        default:
            return false;
        }
    }

    static bool decl_visible(Index& index, ModuleInfo* current, ModuleInfo* owner,
                             const DeclInfo& decl) {
        if (!current || owner == current)
            return true;
        if (!decl.pub)
            return false;
        for (auto& use : current->uses) {
            if (module_by_use(index, current, use) != owner)
                continue;
            if (use.names.empty())
                return true;
            if (std::find(use.names.begin(), use.names.end(), decl.name) != use.names.end())
                return true;
        }
        return false;
    }

    struct Member {
        std::string label;
        std::string detail;
        int kind = 3;
        TypePtr type;
        std::string doc;
        std::vector<std::string> contracts;
    };

    static std::vector<Member> collect_members(Index& index, ModuleInfo* current,
                                               const TypePtr& receiver) {
        std::vector<Member> fields;
        std::vector<Member> functions;
        TypePtr base = receiver;
        if (base && base->refinement && base->base)
            base = base->base;
        if (base && base->kind == Type::Kind::Unknown) {
            Type* resolved = find_type(index, current, base->name);
            if (resolved)
                base = borrow_type(resolved);
        }
        if (base && base->kind == Type::Kind::GenericRef && base->base)
            base = instantiate_generic_type(base->base, base->params);

        auto add_unique = [](std::vector<Member>& list, Member member) {
            for (auto& existing : list)
                if (existing.label == member.label)
                    return;
            list.push_back(std::move(member));
        };

        if (base) {
            if (base->kind == Type::Kind::List)
                add_unique(fields, Member{"len", "len i32", 5, t_i32()});
            if (base->kind == Type::Kind::Str || base->kind == Type::Kind::Bytes)
                add_unique(fields, Member{"len", "len u64", 5, t_u64()});
            if (base->kind == Type::Kind::Record || base->kind == Type::Kind::ExternRecord) {
                Type* record = base.get();
                if (record->fields.empty()) {
                    Type* found = find_type(index, current, record->name);
                    if (found)
                        record = found;
                }
                for (auto& field : record->fields) {
                    if (!field.type)
                        continue;
                    add_unique(fields, Member{field.name, field.name + " " + type_text(field.type),
                                              5, field.type});
                }
            }
        }

        for (auto* module : index.order) {
            for (auto& decl : module->decls) {
                if (decl.kind != DeclInfo::Kind::Function && decl.kind != DeclInfo::Kind::Method)
                    continue;
                if (!decl_visible(index, current, module, decl))
                    continue;
                if (decl.kind == DeclInfo::Kind::Method) {
                    if (!receiver_matches(decl.receiver_type, base))
                        continue;
                } else {
                    if (decl.params.empty() || !receiver_matches(decl.params.front().type, base))
                        continue;
                }
                TypeSubst subst;
                if (!decl.params.empty()) {
                    subst["Self"] = base;
                    match_param_types(decl.params.front().type, base, subst);
                }
                Member member;
                member.label = decl.name;
                member.detail = method_signature_for(decl, base);
                member.kind = 3;
                member.type = substitute_type_params(decl.ret, subst);
                member.doc = decl.doc;
                member.contracts = decl.contracts;
                add_unique(functions, std::move(member));
            }
        }

        if (base && base->kind == Type::Kind::List) {
            bool has_get = false;
            for (auto& member : functions)
                if (member.label == "get")
                    has_get = true;
            if (!has_get) {
                TypePtr elem = base->elem ? base->elem : t_unknown("?");
                add_unique(functions,
                           Member{"get", "fn get(index i32) Option[" + type_text(elem) + "]", 3,
                                  t_option(elem)});
            }
        }

        for (auto& member : functions)
            add_unique(fields, std::move(member));
        return fields;
    }

    static Member find_member(Index& index, ModuleInfo* current, const TypePtr& receiver,
                              const std::string& name) {
        for (auto& member : collect_members(index, current, receiver))
            if (member.label == name)
                return member;
        return Member{};
    }

    static TypePtr find_function_return(Index& index, ModuleInfo* current,
                                        const std::string& name) {
        auto it = index.by_name.find(name);
        if (it == index.by_name.end())
            return nullptr;
        TypePtr fallback;
        for (auto* decl : it->second) {
            if (decl->kind != DeclInfo::Kind::Function && decl->kind != DeclInfo::Kind::Method)
                continue;
            if (current && decl->file == current->path)
                return decl->ret;
            if (!fallback)
                fallback = decl->ret;
        }
        return fallback;
    }

    static TypePtr infer_expr(Index& index, ModuleInfo* current, const Expr& expr,
                              const std::map<std::string, TypePtr>& vars, int depth = 0) {
        if (depth > 24)
            return nullptr;
        switch (expr.kind) {
        case Expr::Kind::Int:
            return t_i32();
        case Expr::Kind::Float:
            return t_f64();
        case Expr::Kind::Bool:
            return t_bool();
        case Expr::Kind::String:
        case Expr::Kind::Interp:
            return t_str();
        case Expr::Kind::Var: {
            auto found = vars.find(expr.text);
            if (found != vars.end())
                return found->second;
            Type* type = find_type(index, current, expr.text);
            if (type && type->kind == Type::Kind::Enum)
                return borrow_type(type);
            std::string name = expr.text;
            size_t sep = name.rfind("::");
            if (sep != std::string::npos)
                name = name.substr(sep + 2);
            auto it = index.by_name.find(name);
            if (it != index.by_name.end()) {
                for (auto* decl : it->second) {
                    if (decl->kind == DeclInfo::Kind::Global)
                        return decl->value_type;
                    if (decl->kind == DeclInfo::Kind::Function ||
                        decl->kind == DeclInfo::Kind::Method) {
                        std::vector<TypePtr> params;
                        for (auto& param : decl->params)
                            params.push_back(param.type);
                        return t_function(std::move(params), decl->ret);
                    }
                }
            }
            return nullptr;
        }
        case Expr::Kind::List: {
            if (expr.map_literal) {
                TypePtr key = expr.args.empty()
                                  ? t_unknown("?")
                                  : infer_expr(index, current, *expr.args[0], vars, depth + 1);
                TypePtr value = expr.args.size() < 2
                                    ? t_unknown("?")
                                    : infer_expr(index, current, *expr.args[1], vars, depth + 1);
                return t_map(key ? key : t_unknown("?"), value ? value : t_unknown("?"));
            }
            TypePtr elem = expr.args.empty()
                               ? t_unknown("?")
                               : infer_expr(index, current, *expr.args[0], vars, depth + 1);
            return t_list(elem ? elem : t_unknown("?"));
        }
        case Expr::Kind::RecordLit: {
            if (expr.ty)
                return expr.ty;
            Type* type = find_type(index, current, expr.text);
            return type ? borrow_type(type) : nullptr;
        }
        case Expr::Kind::Field: {
            if (expr.lhs && expr.lhs->kind == Expr::Kind::Var) {
                Type* type = find_type(index, current, expr.lhs->text);
                if (type && type->kind == Type::Kind::Enum)
                    return borrow_type(type);
            }
            TypePtr base =
                expr.lhs ? infer_expr(index, current, *expr.lhs, vars, depth + 1) : nullptr;
            return base ? field_type(index, current, base, expr.text) : nullptr;
        }
        case Expr::Kind::Index: {
            TypePtr base =
                expr.lhs ? infer_expr(index, current, *expr.lhs, vars, depth + 1) : nullptr;
            if (!base)
                return nullptr;
            if (base->kind == Type::Kind::List)
                return base->elem;
            if (base->kind == Type::Kind::Map)
                return base->value;
            if (base->kind == Type::Kind::Str || base->kind == Type::Kind::Bytes)
                return t_u8();
            return nullptr;
        }
        case Expr::Kind::Call: {
            if (expr.method_call && expr.lhs && !expr.args.empty()) {
                TypePtr receiver = infer_expr(index, current, *expr.args[0], vars, depth + 1);
                if (receiver) {
                    Member member = find_member(index, current, receiver, expr.lhs->text);
                    if (member.type)
                        return member.type;
                }
            }
            if (expr.lhs && expr.lhs->kind == Expr::Kind::Var) {
                std::string name = expr.lhs->text;
                size_t sep = name.rfind("::");
                if (sep != std::string::npos)
                    name = name.substr(sep + 2);
                if (name == "Some" && !expr.args.empty())
                    return t_option(infer_expr(index, current, *expr.args[0], vars, depth + 1));
                if (name == "Success" && !expr.args.empty())
                    return t_result(infer_expr(index, current, *expr.args[0], vars, depth + 1),
                                    t_unknown("?"));
                if (name == "Error" && !expr.args.empty())
                    return t_result(t_unknown("?"),
                                    infer_expr(index, current, *expr.args[0], vars, depth + 1));
                if (name == "get" && expr.args.size() == 2) {
                    TypePtr list = infer_expr(index, current, *expr.args[0], vars, depth + 1);
                    if (list && list->kind == Type::Kind::List)
                        return t_option(list->elem);
                }
                if (name == "print")
                    return t_void();
                if (name == "hash")
                    return t_u64();
                TypePtr ret = find_function_return(index, current, name);
                if (ret)
                    return ret;
            }
            if (expr.lhs) {
                TypePtr fn = infer_expr(index, current, *expr.lhs, vars, depth + 1);
                if (fn && fn->kind == Type::Kind::Function)
                    return fn->ret;
            }
            return nullptr;
        }
        case Expr::Kind::Unary:
            if (expr.op == "!")
                return t_bool();
            return expr.lhs ? infer_expr(index, current, *expr.lhs, vars, depth + 1) : nullptr;
        case Expr::Kind::Binary: {
            if (expr.op == "==" || expr.op == "!=" || expr.op == "<" || expr.op == ">" ||
                expr.op == "<=" || expr.op == ">=" || expr.op == "&&" || expr.op == "||")
                return t_bool();
            TypePtr lhs =
                expr.lhs ? infer_expr(index, current, *expr.lhs, vars, depth + 1) : nullptr;
            if (lhs)
                return lhs;
            return expr.rhs ? infer_expr(index, current, *expr.rhs, vars, depth + 1) : nullptr;
        }
        case Expr::Kind::If:
            return expr.then_e ? infer_expr(index, current, *expr.then_e, vars, depth + 1)
                               : nullptr;
        case Expr::Kind::Match:
            if (!expr.arms.empty() && expr.arms[0].body)
                return infer_expr(index, current, *expr.arms[0].body, vars, depth + 1);
            return nullptr;
        case Expr::Kind::Block: {
            TypePtr last;
            if (expr.block) {
                for (auto& stmt : expr.block->stmts) {
                    if (!stmt->expr)
                        continue;
                    TypePtr t = infer_expr(index, current, *stmt->expr, vars, depth + 1);
                    if (t)
                        last = t;
                }
            }
            return last;
        }
        case Expr::Kind::Cast:
        case Expr::Kind::Embed:
            return expr.ty;
        case Expr::Kind::Is:
            return t_bool();
        case Expr::Kind::Try: {
            TypePtr t = expr.lhs ? infer_expr(index, current, *expr.lhs, vars, depth + 1) : nullptr;
            if (t && (t->kind == Type::Kind::Option || t->kind == Type::Kind::Result))
                return t->elem;
            return nullptr;
        }
        case Expr::Kind::Lambda: {
            std::vector<TypePtr> params;
            for (auto& param : expr.params)
                params.push_back(param.type ? param.type : t_unknown("?"));
            return t_function(std::move(params), expr.lambda_ret);
        }
        case Expr::Kind::Assign:
            return nullptr;
        }
        return nullptr;
    }

    static TypePtr resolve_named_type(Index& index, ModuleInfo* current, const TypePtr& type) {
        TypePtr resolved = type;
        if (!resolved)
            return nullptr;
        if (resolved->refinement && resolved->base)
            return resolve_named_type(index, current, resolved->base);
        if (resolved->kind == Type::Kind::Unknown) {
            Type* found = find_type(index, current, resolved->name);
            if (found)
                resolved = borrow_type(found);
        }
        if (resolved->kind == Type::Kind::GenericRef && resolved->base)
            resolved = instantiate_generic_type(resolved->base, resolved->params);
        return resolved;
    }

    static void add_pattern_bindings(Index& index, ModuleInfo* current, const Expr* subject,
                                     const Pattern& pattern,
                                     const std::map<std::string, TypePtr>& vars,
                                     std::map<std::string, TypePtr>& env) {
        if (!subject || pattern.wildcard || pattern.binders.empty())
            return;
        TypePtr type =
            resolve_named_type(index, current, infer_expr(index, current, *subject, vars));
        if (!type)
            return;
        std::string constructor = pattern.ctor;
        size_t dot = constructor.rfind('.');
        if (dot != std::string::npos)
            constructor = constructor.substr(dot + 1);
        if (type->kind == Type::Kind::Option) {
            if (constructor == "Some" && !pattern.binders.empty())
                env[pattern.binders.front()] = type->elem;
            return;
        }
        if (type->kind == Type::Kind::Result) {
            if (constructor == "Success" && !pattern.binders.empty())
                env[pattern.binders.front()] = type->elem;
            else if (constructor == "Error" && !pattern.binders.empty())
                env[pattern.binders.front()] = type->err;
            return;
        }
        if (type->kind != Type::Kind::Sum && type->kind != Type::Kind::Enum &&
            type->kind != Type::Kind::Record)
            return;
        const std::vector<Field>* fields = nullptr;
        for (auto& variant : type->variants)
            if (variant.name == constructor)
                fields = &variant.fields;
        if (!fields)
            return;
        for (size_t i = 0; i < pattern.binders.size() && i < fields->size(); i++)
            env[pattern.binders[i]] = (*fields)[i].type;
    }

    static bool block_contains(const Block& block, int line) {
        int cursor_line = line + 1;
        if (block.pos.line > cursor_line)
            return false;
        if (block.end.line > 0 && block.end.line < cursor_line)
            return false;
        return true;
    }

    static bool before_cursor(Pos pos, int line, int character) {
        int cursor_line = line + 1;
        return pos.line < cursor_line || (pos.line == cursor_line && pos.col <= character + 1);
    }

    static bool scan_block_for_local(Index& index, ModuleInfo* current, const Block& block,
                                     int line, int character, const std::string& target,
                                     std::map<std::string, TypePtr> vars, TypePtr& out) {
        auto inherited = vars.find(target);
        if (inherited != vars.end()) {
            out = inherited->second;
            return true;
        }
        for (auto& stmt : block.stmts) {
            if (stmt->block && block_contains(*stmt->block, line)) {
                auto inner = vars;
                if (stmt->name == target && !stmt->name.empty()) {
                    TypePtr type;
                    if (stmt->kind == Stmt::Kind::ForRange) {
                        type = t_i32();
                    } else if (stmt->kind == Stmt::Kind::ForIn && stmt->expr) {
                        TypePtr iter = infer_expr(index, current, *stmt->expr, vars);
                        if (iter && iter->kind == Type::Kind::List)
                            type = iter->elem;
                    }
                    if (type)
                        out = type;
                }
                if (scan_block_for_local(index, current, *stmt->block, line, character, target,
                                         inner, out))
                    return true;
                if (stmt->pos.line <= line && !before_cursor(stmt->pos, line, character)) {
                    continue;
                }
            }
            if (!before_cursor(stmt->pos, line, character))
                break;
            if (stmt->kind == Stmt::Kind::Let || stmt->kind == Stmt::Kind::Var) {
                TypePtr type = stmt->decl_type;
                if (!type && stmt->expr)
                    type = infer_expr(index, current, *stmt->expr, vars);
                if (stmt->name == target)
                    out = type;
                vars[stmt->name] = type;
            } else if (stmt->kind == Stmt::Kind::ForRange) {
                vars[stmt->name] = t_i32();
                if (stmt->name == target)
                    out = t_i32();
            } else if (stmt->kind == Stmt::Kind::ForIn && stmt->expr) {
                TypePtr iter = infer_expr(index, current, *stmt->expr, vars);
                TypePtr elem = (iter && iter->kind == Type::Kind::List) ? iter->elem : nullptr;
                vars[stmt->name] = elem;
                if (stmt->name == target)
                    out = elem;
            }
            if (stmt->expr && stmt->expr->kind == Expr::Kind::If) {
                const Expr& branch = *stmt->expr;
                for (const Expr* arm : {branch.then_e.get(), branch.else_e.get()}) {
                    if (!arm || !arm->block || !block_contains(*arm->block, line))
                        continue;
                    auto inner = vars;
                    if (arm == branch.then_e.get() && branch.cond &&
                        branch.cond->kind == Expr::Kind::Is)
                        add_pattern_bindings(index, current, branch.cond->lhs.get(),
                                             branch.cond->pattern, vars, inner);
                    if (scan_block_for_local(index, current, *arm->block, line, character, target,
                                             inner, out))
                        return true;
                }
            }
            if (stmt->expr && stmt->expr->kind == Expr::Kind::Match) {
                int cursor_line = line + 1;
                for (auto& arm : stmt->expr->arms) {
                    if (!arm.body)
                        continue;
                    bool in_body =
                        arm.body->block
                            ? block_contains(*arm.body->block, line)
                            : (arm.body->pos.line <= cursor_line &&
                               (arm.body->end.line == 0 || arm.body->end.line >= cursor_line));
                    if (!in_body)
                        continue;
                    auto inner = vars;
                    add_pattern_bindings(index, current, stmt->expr->lhs.get(), arm.pat, vars,
                                         inner);
                    if (arm.body->block) {
                        if (scan_block_for_local(index, current, *arm.body->block, line, character,
                                                 target, inner, out))
                            return true;
                    } else {
                        auto found = inner.find(target);
                        if (found != inner.end()) {
                            out = found->second;
                            return true;
                        }
                    }
                }
            }
        }
        return !target.empty() && out != nullptr;
    }

    static TypePtr find_local_type(Index& index, ModuleInfo* current, int line, int character,
                                   const std::string& name) {
        if (!current)
            return nullptr;
        int cursor_line = line + 1;
        for (auto& fn : current->program.functions) {
            bool in_body = fn->body && block_contains(*fn->body, line);
            bool in_arrow = fn->arrow && fn->arrow->pos.line <= cursor_line &&
                            (fn->arrow->end.line == 0 || fn->arrow->end.line >= cursor_line);
            if (!in_body && !in_arrow)
                continue;
            std::map<std::string, TypePtr> vars;
            for (auto& param : fn->params)
                vars[param.name] = param.type;
            auto found = vars.find(name);
            if (found != vars.end())
                return found->second;
            TypePtr out;
            if (in_body &&
                scan_block_for_local(index, current, *fn->body, line, character, name, vars, out))
                return out;
        }
        return nullptr;
    }

    static std::string trim_text(const std::string& text) {
        size_t start = text.find_first_not_of(" \t\r\n");
        if (start == std::string::npos)
            return "";
        size_t end = text.find_last_not_of(" \t\r\n");
        return text.substr(start, end - start + 1);
    }

    static std::string extract_receiver(const std::string& before) {
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        int i = static_cast<int>(before.size()) - 1;
        while (i >= 0) {
            if (ident(before[static_cast<size_t>(i)]) || before[static_cast<size_t>(i)] == '.') {
                i--;
                continue;
            }
            if (before[static_cast<size_t>(i)] == ')') {
                int depth = 0;
                for (; i >= 0; i--) {
                    if (before[static_cast<size_t>(i)] == ')')
                        depth++;
                    else if (before[static_cast<size_t>(i)] == '(' && --depth == 0)
                        break;
                }
                i--;
                continue;
            }
            if (before[static_cast<size_t>(i)] == ']') {
                int depth = 0;
                for (; i >= 0; i--) {
                    if (before[static_cast<size_t>(i)] == ']')
                        depth++;
                    else if (before[static_cast<size_t>(i)] == '[' && --depth == 0)
                        break;
                }
                i--;
                continue;
            }
            if (before[static_cast<size_t>(i)] == '"' || before[static_cast<size_t>(i)] == '\'') {
                char quote = before[static_cast<size_t>(i)];
                i--;
                while (i >= 0) {
                    if (before[static_cast<size_t>(i)] == quote &&
                        (i == 0 || before[static_cast<size_t>(i - 1)] != '\\'))
                        break;
                    i--;
                }
                i--;
                continue;
            }
            break;
        }
        return trim_text(before.substr(static_cast<size_t>(i + 1)));
    }

    static TypePtr infer_receiver_type(Index& index, ModuleInfo* current, int line, int character,
                                       const std::string& text) {
        std::string receiver = trim_text(text);
        if (receiver.empty())
            return nullptr;
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        bool simple = true;
        for (char c : receiver)
            if (!ident(c)) {
                simple = false;
                break;
            }
        if (simple) {
            TypePtr local = find_local_type(index, current, line, character, receiver);
            if (local)
                return local;
            Type* type = find_type(index, current, receiver);
            if (type)
                return borrow_type(type);
            auto it = index.by_name.find(receiver);
            if (it != index.by_name.end()) {
                for (auto* decl : it->second)
                    if (decl->kind == DeclInfo::Kind::Global)
                        return decl->value_type;
            }
            return nullptr;
        }
        try {
            Program probe = parse_program("fn __haze_lsp_probe() {\n" + receiver + "\n}\n");
            if (!probe.functions.empty() && probe.functions.front()->body &&
                !probe.functions.front()->body->stmts.empty() &&
                probe.functions.front()->body->stmts.front()->expr) {
                std::map<std::string, TypePtr> vars;
                TypePtr local = find_local_type(index, current, line, character, receiver);
                if (local)
                    return local;
                return infer_expr(index, current,
                                  *probe.functions.front()->body->stmts.front()->expr, vars);
            }
        } catch (...) {
        }
        return nullptr;
    }

    static std::vector<Member> builtin_namespace_members(const std::string& module) {
        std::vector<Member> out;
        auto add = [&](const std::string& name, const std::string& signature) {
            out.push_back(Member{name, signature, 3, nullptr});
        };
        if (module == "str") {
            add("rune_count", "fn rune_count(s str) Result[u64, Utf8Error]");
            add("rune_count_lossy", "fn rune_count_lossy(s str) u64");
            add("rune_at", "fn rune_at(s str, index u64) Result[rune, Utf8Error]");
            add("runes", "fn runes(s str) Result[List[rune], Utf8Error]");
            add("runes_lossy", "fn runes_lossy(s str) List[rune]");
            add("slice", "fn slice(s str, lo u64, hi u64) str");
            add("slice_runes", "fn slice_runes(s str, lo u64, hi u64) Result[str, Utf8Error]");
            add("slice_runes_lossy", "fn slice_runes_lossy(s str, lo u64, hi u64) str");
        } else if (module == "bytes") {
            add("new", "fn new(length u64) bytes");
            add("from_str", "fn from_str(s str) bytes");
            add("to_str", "fn to_str(b bytes) str");
            add("append", "fn append(b bytes, value u8) bytes");
            add("slice", "fn slice(b bytes, lo u64, hi u64) bytes");
            add("ptr", "fn ptr(b bytes) ptr");
        } else if (module == "rune") {
            add("from_u32", "fn from_u32(value u32) Result[rune, Utf8Error]");
            add("to_u32", "fn to_u32(value rune) u32");
        } else if (module == "cstr") {
            add("from_str", "fn from_str(s str) cstr");
            add("to_str", "fn to_str(value cstr) str");
            add("to_bytes", "fn to_bytes(value cstr) bytes");
            add("is_null", "fn is_null(value cstr) bool");
            add("null", "fn null() cstr");
            add("from_ptr", "fn from_ptr(value ptr) cstr");
        } else if (module == "ptr") {
            add("null", "fn null() ptr");
            add("add", "fn add(value ptr, offset i64) ptr");
            add("from_cstr", "fn from_cstr(value cstr) ptr");
        }
        return out;
    }

    static int completion_kind(const DeclInfo& decl) {
        switch (decl.kind) {
        case DeclInfo::Kind::Type:
        case DeclInfo::Kind::Trait:
            return 7;
        case DeclInfo::Kind::Contract:
            return 8;
        case DeclInfo::Kind::Global:
            return 21;
        case DeclInfo::Kind::Field:
            return 5;
        default:
            return 3;
        }
    }

    static std::string completion_item(const std::string& label, int kind,
                                       const std::string& detail) {
        return "{\"label\":" + json_string(label) + ",\"kind\":" + std::to_string(kind) +
               ",\"detail\":" + json_string(detail) + "}";
    }

    void handle_completion(const Json& id, const Json* params) {
        auto index = build_index_from_params(params);
        DocContext ctx = context(params, *index);
        Position pos = position_of(params);
        std::string line = line_at(ctx.lines, pos.line);
        int cursor = std::clamp(pos.character, 0, static_cast<int>(line.size()));
        int word_start = cursor;
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        while (word_start > 0 && ident(line[static_cast<size_t>(word_start - 1)]))
            word_start--;
        std::string partial =
            line.substr(static_cast<size_t>(word_start), static_cast<size_t>(cursor - word_start));
        std::string before = line.substr(0, static_cast<size_t>(word_start));

        std::vector<std::string> items;
        auto matches = [&](const std::string& label) {
            return partial.empty() || label.compare(0, partial.size(), partial) == 0;
        };
        auto add_item = [&](const std::string& label, int kind, const std::string& detail) {
            if (!matches(label))
                return;
            items.push_back(completion_item(label, kind, detail));
        };

        bool qualified = before.size() >= 2 && before.compare(before.size() - 2, 2, "::") == 0;
        bool member = !qualified && !before.empty() && before.back() == '.' &&
                      !(before.size() >= 2 && before[before.size() - 2] == '.');

        if (qualified) {
            std::string module_text = before.substr(0, before.size() - 2);
            size_t start = module_text.size();
            while (start > 0) {
                char c = module_text[start - 1];
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '/' ||
                    c == '.' || c == '-')
                    start--;
                else
                    break;
            }
            module_text = module_text.substr(start);
            if (module_text.empty()) {
                if (ctx.module)
                    for (auto& use : ctx.module->uses)
                        add_item(use.module, 9, "module " + use.module);
                for (auto& name : {"str", "bytes", "rune", "cstr", "ptr"})
                    add_item(name, 9, "builtin module " + std::string(name));
            } else {
                std::vector<Member> members = builtin_namespace_members(module_text);
                ModuleInfo* mod = find_used_module(*index, ctx.module, module_text);
                if (mod) {
                    for (auto& decl : mod->decls) {
                        if (!decl.pub)
                            continue;
                        members.push_back(
                            Member{decl.name, decl.detail, completion_kind(decl), decl.value_type});
                    }
                }
                for (auto& member : members)
                    add_item(member.label, member.kind, member.detail);
            }
        } else if (member) {
            std::string receiver_text = extract_receiver(before.substr(0, before.size() - 1));
            TypePtr receiver =
                infer_receiver_type(*index, ctx.module, pos.line, cursor, receiver_text);
            if (receiver) {
                for (auto& member : collect_members(*index, ctx.module, receiver))
                    add_item(member.label, member.kind, member.detail);
            }
            Type* named = find_type(*index, ctx.module, trim_text(receiver_text));
            if (named && named->kind == Type::Kind::Enum) {
                for (auto& variant : named->variants)
                    add_item(variant.name, 20, named->name + "." + variant.name);
            }
        }

        std::string result = "{\"isIncomplete\":false,\"items\":[";
        for (size_t i = 0; i < items.size(); i++) {
            if (i)
                result += ",";
            result += items[i];
        }
        result += "]}";
        respond(id, result);
    }

    void handle_signature(const Json& id, const Json* params) {
        auto index = build_index_from_params(params);
        DocContext ctx = context(params, *index);
        Position pos = position_of(params);
        std::string line = line_at(ctx.lines, pos.line);
        int cursor = std::clamp(pos.character, 0, static_cast<int>(line.size()));

        int depth = 0;
        int open = -1;
        for (int i = cursor - 1; i >= 0; i--) {
            if (line[i] == ')')
                depth++;
            else if (line[i] == '(') {
                if (depth == 0) {
                    open = i;
                    break;
                }
                depth--;
            }
        }
        if (open < 0) {
            respond_null(id);
            return;
        }

        int end = open;
        while (end > 0 && std::isspace(static_cast<unsigned char>(line[end - 1])))
            end--;
        int start = end;
        while (start > 0) {
            char c = line[start - 1];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':')
                start--;
            else
                break;
        }
        std::string callee =
            line.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
        size_t sep = callee.find_last_of(':');
        if (sep != std::string::npos)
            callee = callee.substr(sep + 1);

        DeclInfo* found = nullptr;
        for (auto* d : lookup(*index, callee, ctx.module)) {
            if (d->kind == DeclInfo::Kind::Function) {
                found = d;
                break;
            }
        }

        int active = 0;
        int paren = 0;
        for (int i = open + 1; i < cursor; i++) {
            if (line[i] == '(')
                paren++;
            else if (line[i] == ')')
                paren--;
            else if (line[i] == ',' && paren == 0)
                active++;
        }

        if (!found) {
            respond_null(id);
            return;
        }

        std::string label = found->signature;
        std::string inside;
        size_t lparen = label.find('(');
        size_t rparen = label.rfind(')');
        if (lparen != std::string::npos && rparen != std::string::npos && rparen > lparen)
            inside = label.substr(lparen + 1, rparen - lparen - 1);

        std::vector<std::string> parts;
        std::string part;
        int nesting = 0;
        for (char c : inside) {
            if (c == '(' || c == '[')
                nesting++;
            else if (c == ')' || c == ']')
                nesting--;
            if (c == ',' && nesting == 0) {
                parts.push_back(part);
                part.clear();
            } else {
                part.push_back(c);
            }
        }
        if (!part.empty() || !inside.empty())
            parts.push_back(part);

        if (!parts.empty() && active >= static_cast<int>(parts.size()))
            active = static_cast<int>(parts.size()) - 1;

        std::string parameters = "[";
        for (size_t i = 0; i < parts.size(); i++) {
            size_t a = parts[i].find_first_not_of(" \t");
            size_t b = parts[i].find_last_not_of(" \t");
            std::string p = a == std::string::npos ? "" : parts[i].substr(a, b - a + 1);
            if (i)
                parameters += ",";
            parameters += "{\"label\":" + json_string(p) + "}";
        }
        parameters += "]";

        std::string result =
            "{\"signatures\":[{\"label\":" + json_string(label) + ",\"parameters\":" + parameters +
            "}],\"activeSignature\":0,\"activeParameter\":" + std::to_string(active) + "}";
        respond(id, result);
    }

    using ExprVisitor = std::function<void(Expr&)>;
    using StmtVisitor = std::function<void(Stmt&)>;

    static void walk_expr(Expr& expr, const ExprVisitor& visit) {
        visit(expr);
        if (expr.lhs)
            walk_expr(*expr.lhs, visit);
        if (expr.rhs)
            walk_expr(*expr.rhs, visit);
        if (expr.cond)
            walk_expr(*expr.cond, visit);
        if (expr.then_e)
            walk_expr(*expr.then_e, visit);
        if (expr.else_e)
            walk_expr(*expr.else_e, visit);
        if (expr.arrow)
            walk_expr(*expr.arrow, visit);
        for (auto& arg : expr.args)
            if (arg)
                walk_expr(*arg, visit);
        for (auto& arm : expr.arms)
            if (arm.body)
                walk_expr(*arm.body, visit);
        for (auto& part : expr.interp)
            if (part.expr)
                walk_expr(*part.expr, visit);
        if (expr.block)
            walk_block_exprs(*expr.block, visit);
    }

    static void walk_block_exprs(Block& block, const ExprVisitor& visit) {
        for (auto& stmt : block.stmts) {
            if (stmt->expr)
                walk_expr(*stmt->expr, visit);
            if (stmt->rhs)
                walk_expr(*stmt->rhs, visit);
            if (stmt->cond)
                walk_expr(*stmt->cond, visit);
            if (stmt->lo)
                walk_expr(*stmt->lo, visit);
            if (stmt->hi)
                walk_expr(*stmt->hi, visit);
            for (auto& invariant : stmt->invariants)
                if (invariant)
                    walk_expr(*invariant, visit);
            if (stmt->block)
                walk_block_exprs(*stmt->block, visit);
        }
    }

    static void walk_expr_stmts(Expr& expr, const StmtVisitor& visit) {
        if (expr.block)
            walk_block_stmts(*expr.block, visit);
        if (expr.lhs)
            walk_expr_stmts(*expr.lhs, visit);
        if (expr.rhs)
            walk_expr_stmts(*expr.rhs, visit);
        if (expr.cond)
            walk_expr_stmts(*expr.cond, visit);
        if (expr.then_e)
            walk_expr_stmts(*expr.then_e, visit);
        if (expr.else_e)
            walk_expr_stmts(*expr.else_e, visit);
        if (expr.arrow)
            walk_expr_stmts(*expr.arrow, visit);
        for (auto& arg : expr.args)
            if (arg)
                walk_expr_stmts(*arg, visit);
        for (auto& arm : expr.arms)
            if (arm.body)
                walk_expr_stmts(*arm.body, visit);
        for (auto& part : expr.interp)
            if (part.expr)
                walk_expr_stmts(*part.expr, visit);
    }

    static void walk_stmt(Stmt& stmt, const StmtVisitor& visit) {
        visit(stmt);
        if (stmt.block)
            walk_block_stmts(*stmt.block, visit);
        if (stmt.expr)
            walk_expr_stmts(*stmt.expr, visit);
        if (stmt.rhs)
            walk_expr_stmts(*stmt.rhs, visit);
        if (stmt.cond)
            walk_expr_stmts(*stmt.cond, visit);
        if (stmt.lo)
            walk_expr_stmts(*stmt.lo, visit);
        if (stmt.hi)
            walk_expr_stmts(*stmt.hi, visit);
        for (auto& invariant : stmt.invariants)
            if (invariant)
                walk_expr_stmts(*invariant, visit);
    }

    static void walk_block_stmts(Block& block, const StmtVisitor& visit) {
        for (auto& stmt : block.stmts)
            walk_stmt(*stmt, visit);
    }

    static void walk_module_exprs(ModuleInfo* current, const ExprVisitor& visit) {
        if (!current)
            return;
        auto walk_function = [&](Function& fn) {
            if (fn.body)
                walk_block_exprs(*fn.body, visit);
            if (fn.arrow)
                walk_expr(*fn.arrow, visit);
            for (auto& contract : fn.contracts) {
                for (auto& arg : contract.args)
                    if (arg)
                        walk_expr(*arg, visit);
                if (contract.expr)
                    walk_expr(*contract.expr, visit);
            }
        };
        for (auto& fn : current->program.functions)
            walk_function(*fn);
        for (auto& impl : current->program.impls)
            for (auto& method : impl->methods)
                walk_function(*method);
        for (auto& trait : current->program.traits) {
            for (auto& method : trait->methods) {
                if (method.body)
                    walk_block_exprs(*method.body, visit);
                if (method.arrow)
                    walk_expr(*method.arrow, visit);
            }
        }
        for (auto& test : current->program.tests)
            if (test->body)
                walk_block_exprs(*test->body, visit);
        for (auto& global : current->program.globals)
            if (global.expr)
                walk_expr(*global.expr, visit);
        for (auto& contract : current->program.contracts) {
            for (auto& base : contract->bases)
                for (auto& arg : base.args)
                    if (arg)
                        walk_expr(*arg, visit);
            for (auto& clause : contract->clauses)
                if (clause.expr)
                    walk_expr(*clause.expr, visit);
        }
        for (auto& type : current->program.types)
            for (auto& invariant : type->invariants)
                if (invariant)
                    walk_expr(*invariant, visit);
    }

    static void walk_module_stmts(ModuleInfo* current, const StmtVisitor& visit) {
        if (!current)
            return;
        auto walk_function = [&](Function& fn) {
            if (fn.body)
                walk_block_stmts(*fn.body, visit);
        };
        for (auto& fn : current->program.functions)
            walk_function(*fn);
        for (auto& impl : current->program.impls)
            for (auto& method : impl->methods)
                walk_function(*method);
        for (auto& trait : current->program.traits)
            for (auto& method : trait->methods)
                if (method.body)
                    walk_block_stmts(*method.body, visit);
        for (auto& test : current->program.tests)
            if (test->body)
                walk_block_stmts(*test->body, visit);
    }

    static bool same_pos(Pos pos, Pos target) {
        return pos.line == target.line && pos.col == target.col;
    }

    static Expr* find_expr_at(ModuleInfo* current, Pos target) {
        Expr* found = nullptr;
        walk_module_exprs(current, [&](Expr& expr) {
            if (!found && same_pos(expr.pos, target))
                found = &expr;
        });
        return found;
    }

    static Stmt* find_stmt_at(ModuleInfo* current, Pos target) {
        Stmt* found = nullptr;
        walk_module_stmts(current, [&](Stmt& stmt) {
            if (!found && same_pos(stmt.pos, target))
                found = &stmt;
        });
        return found;
    }

    static Expr* find_expr_kind_on_line(ModuleInfo* current, Expr::Kind kind, int line) {
        Expr* found = nullptr;
        walk_module_exprs(current, [&](Expr& expr) {
            if (!found && expr.kind == kind && expr.pos.line == line)
                found = &expr;
        });
        return found;
    }

    struct PatternHit {
        MatchArm* arm = nullptr;
        Expr* subject = nullptr;
    };

    static PatternHit find_pattern_at(ModuleInfo* current, Pos target) {
        PatternHit hit;
        walk_module_exprs(current, [&](Expr& expr) {
            if (hit.arm || expr.kind != Expr::Kind::Match)
                return;
            for (auto& arm : expr.arms) {
                if (same_pos(arm.pat.pos, target)) {
                    hit.arm = &arm;
                    hit.subject = expr.lhs.get();
                    return;
                }
            }
        });
        return hit;
    }

    static Function* find_function_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& fn : current->program.functions)
            if (same_pos(fn->pos, target))
                return fn.get();
        for (auto& impl : current->program.impls)
            for (auto& method : impl->methods)
                if (same_pos(method->pos, target))
                    return method.get();
        return nullptr;
    }

    static const TraitMethod* find_trait_method_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& trait : current->program.traits)
            for (auto& method : trait->methods)
                if (same_pos(method.pos, target))
                    return &method;
        return nullptr;
    }

    static Type* find_type_decl_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& type : current->program.types)
            if (same_pos(type->pos, target))
                return type.get();
        return nullptr;
    }

    static TraitDecl* find_trait_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& trait : current->program.traits)
            if (same_pos(trait->pos, target))
                return trait.get();
        return nullptr;
    }

    static ImplDecl* find_impl_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& impl : current->program.impls)
            if (same_pos(impl->pos, target))
                return impl.get();
        return nullptr;
    }

    static ContractDecl* find_contract_decl_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& contract : current->program.contracts)
            if (same_pos(contract->pos, target))
                return contract.get();
        return nullptr;
    }

    static const Use* find_use_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& use : current->program.uses)
            if (same_pos(use.pos, target))
                return &use;
        return nullptr;
    }

    static const Test* find_test_at(ModuleInfo* current, Pos target) {
        if (!current)
            return nullptr;
        for (auto& test : current->program.tests)
            if (same_pos(test->pos, target))
                return test.get();
        return nullptr;
    }

    static Function* find_function_containing(ModuleInfo* current, int line0, int line1) {
        if (!current)
            return nullptr;
        auto contains = [&](Function& fn) -> bool {
            if (fn.pos.line == line1)
                return true;
            if (fn.body && block_contains(*fn.body, line0))
                return true;
            if (fn.arrow && fn.arrow->pos.line <= line1 &&
                (fn.arrow->end.line == 0 || fn.arrow->end.line >= line1))
                return true;
            for (auto& clause : fn.contracts)
                if (clause.pos.line == line1 || (clause.expr && clause.expr->pos.line == line1))
                    return true;
            return false;
        };
        for (auto& fn : current->program.functions)
            if (contains(*fn))
                return fn.get();
        for (auto& impl : current->program.impls)
            for (auto& method : impl->methods)
                if (contains(*method))
                    return method.get();
        return nullptr;
    }

    static void collect_env_in_block(Index& index, ModuleInfo* current, const Block& block,
                                     int line, int character, std::map<std::string, TypePtr> vars,
                                     std::map<std::string, TypePtr>& out) {
        for (auto& stmt : block.stmts) {
            if (!before_cursor(stmt->pos, line, character))
                break;
            if (stmt->block && block_contains(*stmt->block, line)) {
                auto inner = vars;
                if (!stmt->name.empty()) {
                    TypePtr type;
                    if (stmt->kind == Stmt::Kind::ForRange)
                        type = t_i32();
                    else if (stmt->kind == Stmt::Kind::ForIn && stmt->expr) {
                        TypePtr iterable = infer_expr(index, current, *stmt->expr, inner);
                        if (iterable && iterable->kind == Type::Kind::List)
                            type = iterable->elem;
                    }
                    inner[stmt->name] = type;
                }
                collect_env_in_block(index, current, *stmt->block, line, character, inner, out);
                return;
            }
            if (stmt->kind == Stmt::Kind::Let || stmt->kind == Stmt::Kind::Var) {
                TypePtr type = stmt->decl_type;
                if (!type && stmt->expr)
                    type = infer_expr(index, current, *stmt->expr, vars);
                vars[stmt->name] = type;
            } else if (stmt->kind == Stmt::Kind::ForRange) {
                vars[stmt->name] = t_i32();
            } else if (stmt->kind == Stmt::Kind::ForIn && stmt->expr) {
                TypePtr iterable = infer_expr(index, current, *stmt->expr, vars);
                vars[stmt->name] =
                    (iterable && iterable->kind == Type::Kind::List) ? iterable->elem : nullptr;
            }
            if (stmt->expr && stmt->expr->kind == Expr::Kind::If) {
                const Expr& branch = *stmt->expr;
                for (const Expr* arm : {branch.then_e.get(), branch.else_e.get()}) {
                    if (arm && arm->block && block_contains(*arm->block, line)) {
                        auto inner = vars;
                        if (arm == branch.then_e.get() && branch.cond &&
                            branch.cond->kind == Expr::Kind::Is)
                            add_pattern_bindings(index, current, branch.cond->lhs.get(),
                                                 branch.cond->pattern, vars, inner);
                        collect_env_in_block(index, current, *arm->block, line, character, inner,
                                             out);
                        return;
                    }
                }
            }
            if (stmt->expr && stmt->expr->kind == Expr::Kind::Match) {
                int cursor_line = line + 1;
                for (auto& arm : stmt->expr->arms) {
                    if (!arm.body)
                        continue;
                    bool in_body =
                        arm.body->block
                            ? block_contains(*arm.body->block, line)
                            : (arm.body->pos.line <= cursor_line &&
                               (arm.body->end.line == 0 || arm.body->end.line >= cursor_line));
                    if (!in_body)
                        continue;
                    auto inner = vars;
                    add_pattern_bindings(index, current, stmt->expr->lhs.get(), arm.pat, vars,
                                         inner);
                    if (arm.body->block) {
                        collect_env_in_block(index, current, *arm.body->block, line, character,
                                             inner, out);
                    } else {
                        out = inner;
                    }
                    return;
                }
            }
        }
        out = vars;
    }

    static std::map<std::string, TypePtr> local_env_at(Index& index, ModuleInfo* current, int line,
                                                       int character) {
        std::map<std::string, TypePtr> env;
        if (!current)
            return env;
        for (auto& fn : current->program.functions) {
            bool in_body = fn->body && block_contains(*fn->body, line);
            bool in_arrow = fn->arrow && fn->arrow->pos.line <= line + 1 &&
                            (fn->arrow->end.line == 0 || fn->arrow->end.line >= line + 1);
            if (!in_body && !in_arrow)
                continue;
            for (auto& param : fn->params)
                env[param.name] = param.type;
            if (in_body)
                collect_env_in_block(index, current, *fn->body, line, character, env, env);
            return env;
        }
        for (auto& impl : current->program.impls) {
            for (auto& method : impl->methods) {
                bool in_body = method->body && block_contains(*method->body, line);
                bool in_arrow =
                    method->arrow && method->arrow->pos.line <= line + 1 &&
                    (method->arrow->end.line == 0 || method->arrow->end.line >= line + 1);
                if (!in_body && !in_arrow)
                    continue;
                for (auto& param : method->params)
                    env[param.name] = param.type;
                if (in_body)
                    collect_env_in_block(index, current, *method->body, line, character, env, env);
                return env;
            }
        }
        for (auto& trait : current->program.traits) {
            for (auto& method : trait->methods) {
                bool in_body = method.body && block_contains(*method.body, line);
                bool in_arrow = method.arrow && method.arrow->pos.line <= line + 1 &&
                                (method.arrow->end.line == 0 || method.arrow->end.line >= line + 1);
                if (!in_body && !in_arrow)
                    continue;
                for (auto& param : method.params)
                    env[param.name] = param.type;
                if (in_body)
                    collect_env_in_block(index, current, *method.body, line, character, env, env);
                return env;
            }
        }
        return env;
    }

    static std::string decl_markdown(const DeclInfo& decl) {
        std::string value = decl.detail.empty() ? decl.signature : decl.detail;
        std::string markdown = "```haze\n" + value + "\n```";
        if (!decl.doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(decl.doc);
        markdown += contract_bullets(decl.contracts, "Contracts");
        markdown += invariant_block(decl.invariants);
        return markdown;
    }

    static std::string member_markdown(const Member& member) {
        std::string markdown = "```haze\n" + member.detail + "\n```";
        if (!member.doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(member.doc);
        markdown += contract_bullets(member.contracts, "Contracts");
        return markdown;
    }

    static std::string function_markdown(const Function& fn, const std::string& source) {
        DeclInfo decl = make_function_decl(fn, fs::path(), source);
        std::string markdown = "**function**\n\n```haze\n" + decl.signature + "\n```";
        if (!decl.doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(decl.doc);
        markdown += contract_bullets(decl.contracts, "Contracts");
        if (fn.is_extern)
            markdown += "\n\nExtern symbol: `" + fn.extern_symbol + "`";
        if (fn.pure)
            markdown += "\n\nMarked `pure`.";
        return markdown;
    }

    static std::string trait_method_markdown(const TraitMethod& method,
                                             const std::string& source) {
        std::string markdown = "**trait method**\n\n```haze\nfn " + method.name + "(" +
                               params_text(method.params) + ") " + type_text(method.ret) + "\n```";
        std::string doc = doc_comment_before(source, method.pos.line);
        if (!doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(doc);
        std::vector<std::string> contracts;
        for (auto& clause : method.contracts) {
            std::string text = contract_clause_text(clause);
            if (!text.empty())
                contracts.push_back(std::move(text));
        }
        markdown += contract_bullets(contracts, "Contracts");
        if (method.pure)
            markdown += "\n\nMarked `pure`.";
        return markdown;
    }

    static std::string type_markdown(Index& index, ModuleInfo* current, const Type& type) {
        DeclInfo decl = make_type_decl(type, current ? current->path : fs::path(),
                                       current ? current->text : std::string());
        std::string markdown = "**type**\n\n```haze\n" + decl.signature + "\n```";
        if (!decl.doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(decl.doc);
        markdown += invariant_block(decl.invariants);
        markdown += type_size_note(index, current, borrow_type(&type));
        return markdown;
    }

    static std::string trait_markdown(const TraitDecl& trait, const std::string& source) {
        std::string signature = "trait " + trait.name;
        if (!trait.bases.empty()) {
            signature += " : ";
            for (size_t i = 0; i < trait.bases.size(); i++) {
                if (i)
                    signature += ", ";
                signature += trait.bases[i].name;
            }
        }
        for (auto& method : trait.methods) {
            signature += "\n    ";
            if (method.pure)
                signature += "pure ";
            signature += "fn " + method.name + "(" + params_text(method.params) + ") " +
                         type_text(method.ret);
        }
        std::string markdown = "**trait**\n\n```haze\n" + signature + "\n```";
        std::string doc = doc_comment_before(source, trait.pos.line);
        if (!doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(doc);
        return markdown;
    }

    static std::string impl_markdown(const ImplDecl& impl, const std::string& source) {
        std::string signature = "impl " + type_text(impl.target) + " of " + impl.trait_name;
        if (!impl.trait_args.empty()) {
            signature += "[";
            for (size_t i = 0; i < impl.trait_args.size(); i++) {
                if (i)
                    signature += ", ";
                signature += type_text(impl.trait_args[i]);
            }
            signature += "]";
        }
        for (auto& method : impl.methods)
            signature += "\n    fn " + method->name + "(" + params_text(method->params) + ") " +
                         type_text(method->ret);
        std::string markdown = "**impl block**\n\n```haze\n" + signature + "\n```";
        std::string doc = doc_comment_before(source, impl.pos.line);
        if (!doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(doc);
        return markdown;
    }

    static std::string contract_markdown(const ContractDecl& contract, const std::string& source) {
        std::string signature =
            "contract " + contract.name + "(" + params_text(contract.params) + ")";
        std::vector<std::string> clauses;
        for (auto& base : contract.bases) {
            signature += "\n    : " + base.name + "(";
            std::string text = "base " + base.name + "(";
            for (size_t i = 0; i < base.args.size(); i++) {
                if (i) {
                    signature += ", ";
                    text += ", ";
                }
                std::string arg = base.args[i] ? expr_to_string(*base.args[i]) : "";
                signature += arg;
                text += arg;
            }
            signature += ")";
            text += ")";
            clauses.push_back(std::move(text));
        }
        for (auto& clause : contract.clauses) {
            std::string text = contract_clause_text(clause);
            if (!text.empty())
                clauses.push_back(std::move(text));
        }
        std::string markdown = "**contract**\n\n```haze\n" + signature + "\n```";
        std::string doc = doc_comment_before(source, contract.pos.line);
        if (!doc.empty())
            markdown += "\n\n" + normalize_doc_markdown(doc);
        markdown += contract_bullets(clauses, "Contracts");
        return markdown;
    }

    static std::string function_contract_markdown(const Function& fn, int line1) {
        std::string signature =
            "fn " + fn.name + "(" + params_text(fn.params) + ") " + type_text(fn.ret);
        bool any = false;
        for (auto& clause : fn.contracts) {
            if (clause.pos.line != line1 && clause.expr && clause.expr->pos.line != line1)
                continue;
            any = true;
            signature += "\n    ";
            signature += clause.kind == Contract::Kind::Pre ? "pre " : "post ";
            if (clause.kind == Contract::Kind::Post && !clause.result_name.empty())
                signature += clause.result_name + " => ";
            if (clause.expr)
                signature += expr_to_string(*clause.expr);
        }
        if (!any)
            return "";
        return "**contract clause**\n\n```haze\n" + signature + "\n```";
    }

    static std::string display_expr(const Expr& expr) {
        if (expr.kind == Expr::Kind::Call && expr.method_call && expr.lhs && !expr.args.empty()) {
            std::string text = display_expr(*expr.args[0]) + "." + expr.lhs->text + "(";
            for (size_t i = 1; i < expr.args.size(); i++) {
                if (i > 1)
                    text += ", ";
                text += display_expr(*expr.args[i]);
            }
            text += ")";
            return text;
        }
        return expr_to_string(expr);
    }

    static std::string pattern_markdown(const Pattern& pattern, const Expr* subject) {
        std::string text;
        if (pattern.wildcard) {
            text = "_";
        } else {
            text = pattern.ctor;
            if (!pattern.binders.empty()) {
                text += "(";
                for (size_t i = 0; i < pattern.binders.size(); i++) {
                    if (i)
                        text += ", ";
                    text += pattern.binders[i];
                }
                text += ")";
            }
        }
        std::string markdown = "**match pattern**\n\n```haze\n" + text + "\n```";
        if (subject)
            markdown += "\n\nMatches: `" + display_expr(*subject) + "`";
        if (pattern.wildcard)
            markdown += "\n\nMatches any value without binding it.";
        return markdown;
    }

    static const std::map<std::string, std::string>& keyword_docs() {
        static const std::map<std::string, std::string> docs = {
            {"fn", "Declares a function. Contracts follow the signature with `: pre`, `: post`, "
                   "or a named contract call."},
            {"type", "Declares a record, sum type, enum, refinement type, or generic type."},
            {"var", "Declares a mutable local binding. The type is inferred from the initializer "
                    "unless an annotation is present."},
            {"const", "Declares an immutable binding."},
            {"pub", "Exports the following declaration from its module."},
            {"pure", "Marks a function or method as pure: it may not call impure builtins or "
                     "mutate state."},
            {"extern", "Declares a C function and the external symbol it binds to."},
            {"contract", "Declares a named, reusable contract with preconditions and "
                         "postconditions."},
            {"trait", "Declares a trait: a named set of methods that types can implement."},
            {"impl", "Implements a trait for a type. Impl methods are available with method-call "
                     "syntax."},
            {"use", "Imports public names from another module, optionally restricted with `{}`."},
            {"test", "Declares a named test block, run by `haze test`."},
            {"if", "An if expression. The condition must be `bool` and both branches must produce "
                   "compatible values."},
            {"else", "The fallback branch of an if expression."},
            {"match", "Evaluates a value against patterns. Every variant must be handled, or a "
                      "wildcard arm must be present."},
            {"for", "Runs a loop over an integer range, a collection, or a condition."},
            {"in", "Introduces the loop binding in a `for x in ...` loop."},
            {"return", "Returns a value from the enclosing function."},
            {"break", "Exits the innermost loop."},
            {"continue", "Skips to the next iteration of the innermost loop."},
            {"defer", "Defers a call or block until the enclosing function exits."},
            {"assert", "Checks a condition at runtime. Only valid inside test blocks."},
            {"pre", "A precondition clause, checked at call sites and/or at runtime."},
            {"post", "A postcondition clause describing the result of a function."},
            {"invariant", "A type invariant, checked when a value is constructed."},
            {"is", "Tests whether a value matches a pattern, for example `x is Some(v)`."},
            {"of", "In an impl block, names the trait being implemented."},
            {"self", "Refers to the receiver of a contract, invariant, or trait method."},
            {"_", "Wildcard pattern: matches any value without binding it."},
            {"true", "A boolean literal."},
            {"false", "A boolean literal."},
        };
        return docs;
    }

    static std::string keyword_doc(const std::string& word) {
        auto& docs = keyword_docs();
        auto it = docs.find(word);
        return it == docs.end() ? "" : "**`" + word + "`**\n\n" + it->second;
    }

    static std::string construct_hover(Index& index, ModuleInfo* current, int line0, int col0,
                                       const std::string& word) {
        if (!current)
            return keyword_doc(word);
        Pos target{line0 + 1, col0 + 1};
        int line1 = line0 + 1;
        std::map<std::string, TypePtr> env = local_env_at(index, current, line0, col0);

        if (word == "fn" || word == "extern") {
            if (Function* fn = find_function_at(current, target)) {
                if (word != "extern" || fn->is_extern)
                    return function_markdown(*fn, current->text);
            }
            if (word == "fn") {
                if (const TraitMethod* method = find_trait_method_at(current, target))
                    return trait_method_markdown(*method, current->text);
            }
            return keyword_doc(word);
        }
        if (word == "type") {
            if (Type* type = find_type_decl_at(current, target))
                return type_markdown(index, current, *type);
            return keyword_doc(word);
        }
        if (word == "trait") {
            if (TraitDecl* trait = find_trait_at(current, target))
                return trait_markdown(*trait, current->text);
            return keyword_doc(word);
        }
        if (word == "impl") {
            if (ImplDecl* impl = find_impl_at(current, target))
                return impl_markdown(*impl, current->text);
            return keyword_doc(word);
        }
        if (word == "contract") {
            if (ContractDecl* contract = find_contract_decl_at(current, target))
                return contract_markdown(*contract, current->text);
            return keyword_doc(word);
        }
        if (word == "use") {
            if (const Use* use = find_use_at(current, target)) {
                std::string text = "use " + use->module;
                if (!use->names.empty()) {
                    text += " {";
                    for (size_t i = 0; i < use->names.size(); i++) {
                        if (i)
                            text += ", ";
                        text += use->names[i];
                    }
                    text += "}";
                }
                return "**use declaration**\n\n```haze\n" + text + "\n```";
            }
            return keyword_doc(word);
        }
        if (word == "test") {
            if (const Test* test = find_test_at(current, target))
                return "**test** `" + test->name + "`\n\n```haze\ntest \"" + test->name +
                       "\" {\n    ...\n}\n```";
            return keyword_doc(word);
        }
        if (word == "var" || word == "const") {
            if (Stmt* stmt = find_stmt_at(current, target)) {
                if (stmt->kind == Stmt::Kind::Var || stmt->kind == Stmt::Kind::Let) {
                    TypePtr type = stmt->decl_type;
                    if (!type)
                        type = find_local_type(index, current, line0, col0, stmt->name);
                    if (!type && stmt->expr)
                        type = infer_expr(index, current, *stmt->expr, env);
                    std::string text =
                        std::string(stmt->kind == Stmt::Kind::Let ? "const " : "var ") + stmt->name;
                    if (type)
                        text += " " + type_text(type);
                    std::string markdown = "**local binding**\n\n```haze\n" + text + "\n```";
                    if (type)
                        markdown += type_size_note(index, current, type);
                    return markdown;
                }
            }
            if (word == "const") {
                for (auto& global : current->program.globals) {
                    if (!same_pos(global.pos, target))
                        continue;
                    std::string text = "const " + global.name;
                    if (global.type)
                        text += " " + type_text(global.type);
                    std::string markdown = "**global constant**\n\n```haze\n" + text + "\n```";
                    if (global.type)
                        markdown += type_size_note(index, current, global.type);
                    return markdown;
                }
            }
            return keyword_doc(word);
        }
        if (word == "pub" || word == "pure") {
            std::string markdown = keyword_doc(word);
            Function* fn = find_function_containing(current, line0, line1);
            if (fn) {
                if (line1 == fn->pos.line)
                    markdown += "\n\n" + function_markdown(*fn, current->text);
            }
            return markdown;
        }
        if (word == "if") {
            Expr* expr = find_expr_at(current, target);
            if (expr && expr->kind == Expr::Kind::If) {
                std::string condition = expr->cond ? display_expr(*expr->cond) : "?";
                std::string markdown = "**if expression**\n\n```haze\nif " + condition +
                                       " { ... }" + (expr->else_e ? " else { ... }" : "") + "\n```";
                TypePtr condition_type =
                    expr->cond ? infer_expr(index, current, *expr->cond, env) : nullptr;
                if (condition_type)
                    markdown += "\n\nCondition type: `" + type_text(condition_type) + "`";
                markdown += std::string("\n\nElse branch: ") + (expr->else_e ? "yes" : "no");
                return markdown;
            }
            return keyword_doc(word);
        }
        if (word == "else") {
            Expr* found = nullptr;
            walk_module_exprs(current, [&](Expr& expr) {
                if (found || expr.kind != Expr::Kind::If || !expr.else_e)
                    return;
                if (expr.else_e->pos.line == line1 ||
                    (expr.else_e->block && block_contains(*expr.else_e->block, line0)))
                    found = &expr;
            });
            if (found) {
                std::string condition = found->cond ? display_expr(*found->cond) : "?";
                return "**else branch**\n\n```haze\nif " + condition + " { ... } else { ... }\n```";
            }
            return keyword_doc(word);
        }
        if (word == "match") {
            Expr* expr = find_expr_at(current, target);
            if (expr && expr->kind == Expr::Kind::Match) {
                std::string subject = expr->lhs ? display_expr(*expr->lhs) : "?";
                std::string markdown =
                    "**match expression**\n\n```haze\nmatch " + subject + " { ... }\n```";
                TypePtr subject_type =
                    expr->lhs ? infer_expr(index, current, *expr->lhs, env) : nullptr;
                if (subject_type)
                    markdown += "\n\nMatched type: `" + type_text(subject_type) + "`";
                markdown += "\n\nArms: " + std::to_string(expr->arms.size());
                if (!expr->arms.empty()) {
                    markdown += "\n\nPatterns: ";
                    for (size_t i = 0; i < expr->arms.size(); i++) {
                        if (i)
                            markdown += ", ";
                        const Pattern& pattern = expr->arms[i].pat;
                        if (pattern.wildcard) {
                            markdown += "`_`";
                            continue;
                        }
                        std::string text = "`" + pattern.ctor;
                        if (!pattern.binders.empty()) {
                            text += "(";
                            for (size_t j = 0; j < pattern.binders.size(); j++) {
                                if (j)
                                    text += ", ";
                                text += pattern.binders[j];
                            }
                            text += ")";
                        }
                        text += "`";
                        markdown += text;
                    }
                }
                return markdown;
            }
            return keyword_doc(word);
        }
        if (PatternHit hit = find_pattern_at(current, target); hit.arm) {
            return pattern_markdown(hit.arm->pat, hit.subject);
        }
        if (word == "for") {
            Stmt* stmt = find_stmt_at(current, target);
            if (stmt) {
                if (stmt->kind == Stmt::Kind::ForRange) {
                    std::string lo = stmt->lo ? display_expr(*stmt->lo) : "?";
                    std::string hi = stmt->hi ? display_expr(*stmt->hi) : "?";
                    std::string markdown = "**for range loop**\n\n```haze\nfor " + stmt->name +
                                           " in " + lo + ".." + hi +
                                           " { ... }\n```\n\nLoop "
                                           "variable: `" +
                                           stmt->name + " i32`";
                    return markdown;
                }
                if (stmt->kind == Stmt::Kind::ForIn) {
                    std::string subject = stmt->expr ? display_expr(*stmt->expr) : "?";
                    TypePtr iterable =
                        stmt->expr ? infer_expr(index, current, *stmt->expr, env) : nullptr;
                    std::string markdown = "**for-in loop**\n\n```haze\nfor " + stmt->name +
                                           " in " + subject + " { ... }\n```";
                    if (iterable) {
                        markdown += "\n\nIterable: `" + type_text(iterable) + "`";
                        if (iterable->kind == Type::Kind::List && iterable->elem)
                            markdown += "\n\nLoop variable: `" + stmt->name + " " +
                                        type_text(iterable->elem) + "`";
                    }
                    return markdown;
                }
                if (stmt->kind == Stmt::Kind::ForCond) {
                    std::string condition = stmt->cond ? display_expr(*stmt->cond) : "?";
                    return "**for condition loop**\n\n```haze\nfor " + condition + " { ... }\n```";
                }
            }
            return keyword_doc(word);
        }
        if (word == "return") {
            Stmt* stmt = find_stmt_at(current, target);
            if (stmt && stmt->kind == Stmt::Kind::Return) {
                Function* fn = find_function_containing(current, line0, line1);
                std::string markdown = "**return statement**";
                if (stmt->expr)
                    markdown += "\n\n```haze\nreturn " + display_expr(*stmt->expr) + "\n```";
                else
                    markdown += "\n\nReturns from the enclosing function.";
                if (fn)
                    markdown +=
                        "\n\nFunction: `" + fn->name + "` returns `" + type_text(fn->ret) + "`";
                return markdown;
            }
            return keyword_doc(word);
        }
        if (word == "break" || word == "continue" || word == "defer" || word == "assert") {
            Stmt* stmt = find_stmt_at(current, target);
            if (stmt) {
                if (word == "break" && stmt->kind == Stmt::Kind::Break)
                    return "**break statement**\n\nExits the innermost loop.";
                if (word == "continue" && stmt->kind == Stmt::Kind::Continue)
                    return "**continue statement**\n\nSkips to the next loop iteration.";
                if (word == "defer" && stmt->kind == Stmt::Kind::Defer) {
                    std::string text = stmt->expr ? display_expr(*stmt->expr) : "{ ... }";
                    return "**defer statement**\n\n```haze\ndefer " + text + "\n```";
                }
                if (word == "assert" && stmt->kind == Stmt::Kind::Assert) {
                    std::string text = stmt->expr ? display_expr(*stmt->expr) : "?";
                    return "**assert statement**\n\n```haze\nassert " + text + "\n```";
                }
            }
            return keyword_doc(word);
        }
        if (word == "pre" || word == "post") {
            Function* fn = find_function_containing(current, line0, line1);
            if (fn) {
                std::string markdown = function_contract_markdown(*fn, line1);
                if (!markdown.empty())
                    return markdown;
            }
            for (auto& contract : current->program.contracts) {
                if (contract->pos.line == line1) {
                    return contract_markdown(*contract, current->text);
                }
                for (auto& clause : contract->clauses) {
                    if (clause.pos.line == line1 || (clause.expr && clause.expr->pos.line == line1))
                        return contract_markdown(*contract, current->text);
                }
            }
            return keyword_doc(word);
        }
        if (word == "invariant") {
            for (auto& type : current->program.types) {
                bool matches = type->pos.line == line1;
                for (auto& invariant : type->invariants)
                    if (invariant && invariant->pos.line == line1)
                        matches = true;
                if (!matches)
                    continue;
                std::string signature = "type " + type->name;
                for (auto& invariant : type->invariants)
                    if (invariant)
                        signature += "\n    : invariant " + expr_to_string(*invariant);
                return "**type invariant**\n\n```haze\n" + signature + "\n```";
            }
            return keyword_doc(word);
        }
        if (word == "is") {
            if (Expr* expr = find_expr_kind_on_line(current, Expr::Kind::Is, line1)) {
                std::string text = display_expr(*expr);
                std::string markdown = "**pattern test**\n\n```haze\n" + text + "\n```";
                TypePtr subject = expr->lhs ? infer_expr(index, current, *expr->lhs, env) : nullptr;
                if (subject)
                    markdown += "\n\nTested type: `" + type_text(subject) + "`";
                return markdown;
            }
            return keyword_doc(word);
        }
        if (word == "of") {
            for (auto& impl : current->program.impls) {
                if (impl->pos.line != line1)
                    continue;
                return "**impl block**\n\n```haze\nimpl " + type_text(impl->target) + " of " +
                       impl->trait_name + " { ... }\n```";
            }
            return keyword_doc(word);
        }
        return keyword_doc(word);
    }

    void handle_hover(const Json& id, const Json* params) {
        auto index = build_index_from_params(params);
        DocContext ctx = context(params, *index);
        Position pos = position_of(params);
        std::string line = line_at(ctx.lines, pos.line);
        std::string name = word_at(line, pos.character);
        if (name.empty()) {
            respond_null(id);
            return;
        }

        auto respond_markdown = [&](const std::string& value) {
            std::string result =
                "{\"contents\":{\"kind\":\"markdown\",\"value\":" + json_string(value) + "}}";
            respond(id, result);
        };
        auto respond_value = [&](const std::string& value) {
            respond_markdown("```haze\n" + value + "\n```");
        };

        int cursor = std::clamp(pos.character, 0, static_cast<int>(line.size()));
        int word_start = cursor;
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        while (word_start > 0 && ident(line[static_cast<size_t>(word_start - 1)]))
            word_start--;
        bool member = word_start >= 2 && line[static_cast<size_t>(word_start - 1)] == '.' &&
                      line[static_cast<size_t>(word_start - 2)] != '.';
        bool qualified = word_start >= 2 && line[static_cast<size_t>(word_start - 1)] == ':' &&
                         line[static_cast<size_t>(word_start - 2)] == ':';

        if (member) {
            std::string receiver_text =
                extract_receiver(line.substr(0, static_cast<size_t>(word_start - 1)));
            TypePtr receiver =
                infer_receiver_type(*index, ctx.module, pos.line, cursor, receiver_text);
            if (receiver) {
                Member found = find_member(*index, ctx.module, receiver, name);
                if (!found.label.empty()) {
                    std::string markdown = member_markdown(found);
                    markdown += type_size_note(*index, ctx.module, found.type);
                    respond_markdown(markdown);
                    return;
                }
            }
            respond_null(id);
            return;
        }

        if (qualified) {
            size_t start = static_cast<size_t>(word_start - 2);
            size_t module_start = start;
            while (module_start > 0) {
                char c = line[module_start - 1];
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '/' ||
                    c == '.' || c == '-')
                    module_start--;
                else
                    break;
            }
            std::string module_text = line.substr(module_start, start - module_start);
            ModuleInfo* mod = find_used_module(*index, ctx.module, module_text);
            if (mod) {
                for (auto& decl : mod->decls) {
                    if (decl.name != name || !decl.pub)
                        continue;
                    std::string markdown = decl_markdown(decl);
                    if (decl.kind == DeclInfo::Kind::Type && decl.type)
                        markdown += type_size_note(*index, ctx.module, borrow_type(decl.type));
                    else if (decl.kind == DeclInfo::Kind::Global)
                        markdown += type_size_note(*index, ctx.module, decl.value_type);
                    respond_markdown(markdown);
                    return;
                }
            }
            for (auto& member_item : builtin_namespace_members(module_text)) {
                if (member_item.label == name) {
                    respond_value(member_item.detail);
                    return;
                }
            }
            respond_null(id);
            return;
        }

        TypePtr local = find_local_type(*index, ctx.module, pos.line, cursor, name);
        if (local) {
            respond_value(name + " " + type_text(local) +
                          type_size_note(*index, ctx.module, local));
            return;
        }

        for (auto* d : lookup(*index, name, ctx.module)) {
            std::string markdown = decl_markdown(*d);
            if (d->kind == DeclInfo::Kind::Type && d->type)
                markdown += type_size_note(*index, ctx.module, borrow_type(d->type));
            else if (d->kind == DeclInfo::Kind::Global || d->kind == DeclInfo::Kind::Field)
                markdown += type_size_note(*index, ctx.module, d->value_type);
            respond_markdown(markdown);
            return;
        }

        std::string construct = construct_hover(*index, ctx.module, pos.line, word_start, name);
        if (!construct.empty()) {
            respond_markdown(construct);
            return;
        }

        Type* type = find_type(*index, ctx.module, name);
        if (type) {
            respond_value("type " + type->name +
                          type_size_note(*index, ctx.module, borrow_type(type)));
            return;
        }
        TypePtr primitive = builtin_type(name);
        if (primitive) {
            respond_value("type " + name + type_size_note(*index, ctx.module, primitive));
            return;
        }
        respond_null(id);
    }

    void handle_definition(const Json& id, const Json* params) {
        auto index = build_index_from_params(params);
        DocContext ctx = context(params, *index);
        Position pos = position_of(params);
        std::string line = line_at(ctx.lines, pos.line);
        std::string name = word_at(line, pos.character);

        if (name.empty()) {
            respond_null(id);
            return;
        }

        std::regex local("\\b(?:var|const)\\s+" + name + "\\b");
        for (size_t i = 0; i < ctx.lines.size(); i++) {
            if (!std::regex_search(ctx.lines[i], local))
                continue;
            int col = static_cast<int>(ctx.lines[i].find(name));
            if (col < 0)
                col = 0;
            std::string result = "{\"uri\":" + json_string(path_to_uri(ctx.path)) +
                                 ",\"range\":{\"start\":{\"line\":" + std::to_string(i) +
                                 ",\"character\":" + std::to_string(col) +
                                 "},\"end\":{\"line\":" + std::to_string(i) + ",\"character\":" +
                                 std::to_string(col + static_cast<int>(name.size())) + "}}}";
            respond(id, result);
            return;
        }

        for (auto* d : lookup(*index, name, ctx.module)) {
            respond(id, location(*d));
            return;
        }
        respond_null(id);
    }

    std::shared_ptr<Index> build_index_from_params(const Json* params) {
        fs::path root;
        if (params) {
            const Json* doc = params->get("textDocument");
            if (doc) {
                const Json* uri = doc->get("uri");
                if (uri) {
                    std::error_code ec;
                    root = fs::weakly_canonical(uri_to_path(uri->str()), ec);
                }
            }
        }
        return build_index(root);
    }
};

} // namespace

void run_lsp_server() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Server server;
    server.run();
}

} // namespace haze
