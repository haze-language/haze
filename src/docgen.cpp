#include "haze.h"
#include "haze_version.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace haze {
namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read '" + path.string() + "'");
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void write_file(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    if (!out)
        throw std::runtime_error("cannot write '" + path.string() + "'");
    out << text;
}

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        b++;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        e--;
    return s.substr(b, e - b);
}

std::string generated_timestamp() {
    std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[64];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local) == 0)
        return "unknown time";
    return buffer;
}

std::vector<std::string> split_lines(const std::string& source) {
    std::vector<std::string> lines;
    std::string current;
    for (char c : source) {
        if (c == '\n') {
            if (!current.empty() && current.back() == '\r')
                current.pop_back();
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        if (current.back() == '\r')
            current.pop_back();
        lines.push_back(current);
    }
    return lines;
}

std::string doc_before(const std::vector<std::string>& lines, int line) {
    if (line < 2)
        return {};
    std::vector<std::string> parts;
    for (int i = line - 2; i >= 0; i--) {
        std::string t = trim(lines[static_cast<size_t>(i)]);
        if (t.empty())
            break;
        if (t.rfind("@", 0) == 0)
            continue;
        if (t.rfind("///", 0) == 0) {
            std::string text = t.substr(3);
            if (!text.empty() && text.front() == ' ')
                text.erase(text.begin());
            parts.push_back(text);
            continue;
        }
        if (t.rfind("//!", 0) == 0) {
            std::string text = t.substr(3);
            if (!text.empty() && text.front() == ' ')
                text.erase(text.begin());
            parts.push_back(text);
            continue;
        }
        break;
    }
    std::reverse(parts.begin(), parts.end());
    std::ostringstream out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i)
            out << '\n';
        out << parts[i];
    }
    return out.str();
}

struct ModuleMetadata {
    std::vector<std::string> authors;
    std::string year;
    std::string license;
};

std::string module_doc(const std::vector<std::string>& lines, ModuleMetadata& metadata) {
    std::vector<std::string> parts;
    for (auto& line : lines) {
        std::string t = trim(line);
        if (t.empty()) {
            if (!parts.empty())
                parts.push_back("");
            continue;
        }
        if (t.rfind("//!", 0) == 0) {
            std::string text = t.substr(3);
            if (!text.empty() && text.front() == ' ')
                text.erase(text.begin());
            std::string plain = trim(text);
            if (plain.rfind("SPDX-License-Identifier:", 0) == 0) {
                metadata.license = trim(plain.substr(std::strlen("SPDX-License-Identifier:")));
                continue;
            }
            if (plain.rfind("(C)", 0) == 0) {
                std::string rest = trim(plain.substr(3));
                size_t dash = rest.rfind(" - ");
                std::string people = rest;
                if (dash != std::string::npos) {
                    people = trim(rest.substr(0, dash));
                    metadata.year = trim(rest.substr(dash + 3));
                }
                std::istringstream names(people);
                std::string name;
                while (std::getline(names, name, ',')) {
                    name = trim(name);
                    if (!name.empty())
                        metadata.authors.push_back(name);
                }
                continue;
            }
            parts.push_back(text);
            continue;
        }
        if (t.rfind("//", 0) == 0)
            continue;
        break;
    }
    while (!parts.empty() && parts.back().empty())
        parts.pop_back();
    std::ostringstream out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i)
            out << '\n';
        out << parts[i];
    }
    return out.str();
}

std::string escape_html(const std::string& text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

std::string render_inline_html(const std::string& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '`') {
            size_t end = text.find('`', i + 1);
            if (end != std::string::npos && end > i + 1) {
                out += "<code>" + escape_html(text.substr(i + 1, end - i - 1)) + "</code>";
                i = end + 1;
                continue;
            }
            out += '`';
            i++;
            continue;
        }
        size_t end = text.find('`', i);
        if (end == std::string::npos)
            end = text.size();
        out += escape_html(text.substr(i, end - i));
        i = end;
    }
    return out;
}

std::string render_doc_html(const std::string& doc) {
    std::istringstream in(doc);
    std::string line;
    std::ostringstream out;
    std::string paragraph;
    bool in_list = false;
    auto flush_paragraph = [&]() {
        if (paragraph.empty())
            return;
        out << "<p>" << render_inline_html(paragraph) << "</p>";
        paragraph.clear();
    };
    auto flush_list = [&]() {
        if (in_list)
            out << "</ul>";
        in_list = false;
    };
    while (std::getline(in, line)) {
        std::string text = trim(line);
        if (text.empty()) {
            flush_paragraph();
            flush_list();
            continue;
        }
        if (text.rfind("- ", 0) == 0 || text.rfind("* ", 0) == 0 || text.rfind("+ ", 0) == 0) {
            flush_paragraph();
            if (!in_list) {
                out << "<ul>";
                in_list = true;
            }
            out << "<li>" << render_inline_html(trim(text.substr(2))) << "</li>";
            continue;
        }
        flush_list();
        if (!paragraph.empty())
            paragraph += ' ';
        paragraph += text;
    }
    flush_paragraph();
    flush_list();
    return out.str();
}

std::string render_doc_markdown(const std::string& doc) {
    std::istringstream in(doc);
    std::string line;
    std::ostringstream out;
    bool first = true;
    while (std::getline(in, line)) {
        std::string text = trim(line);
        if (!first)
            out << '\n';
        first = false;
        if (text.rfind("- ", 0) == 0 || text.rfind("* ", 0) == 0 || text.rfind("+ ", 0) == 0)
            out << "- " << trim(text.substr(2));
        else
            out << text;
    }
    return out.str();
}

std::string render_doc_asciidoc(const std::string& doc) {
    std::istringstream in(doc);
    std::string line;
    std::ostringstream out;
    bool first = true;
    while (std::getline(in, line)) {
        std::string text = trim(line);
        if (!first)
            out << '\n';
        first = false;
        if (text.rfind("- ", 0) == 0 || text.rfind("* ", 0) == 0 || text.rfind("+ ", 0) == 0)
            out << "* " << trim(text.substr(2));
        else
            out << text;
    }
    return out.str();
}

std::string escape_json(const std::string& text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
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

std::string slugify(const std::string& text) {
    std::string out;
    bool dash = false;
    for (char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            dash = false;
        } else if (!dash && !out.empty()) {
            out.push_back('-');
            dash = true;
        }
    }
    while (!out.empty() && out.back() == '-')
        out.pop_back();
    return out.empty() ? "item" : out;
}

struct DocField {
    std::string name;
    std::string type;
    std::string doc;
    bool pub = false;
};

struct DocVariant {
    std::string name;
    std::vector<DocField> fields;
    std::string doc;
};

struct DocItem {
    std::string id;
    std::string kind;
    std::string name;
    std::string signature;
    std::string doc;
    std::vector<std::string> notes;
    std::vector<DocField> fields;
    std::vector<DocVariant> variants;
    std::vector<DocItem> methods;
    bool is_private = false;
};

struct DocModule {
    std::string name;
    std::string label;
    fs::path source;
    std::string doc;
    std::vector<std::string> authors;
    std::string year;
    std::string license;
    std::vector<DocItem> items;
    std::string outfile;
};

std::string params_text(const std::vector<Param>& params, bool skip_self = false) {
    std::ostringstream out;
    bool first = true;
    for (auto& param : params) {
        if (skip_self && param.name == "self")
            continue;
        if (!first)
            out << ", ";
        first = false;
        if (!param.name.empty())
            out << param.name << " ";
        out << type_name(param.type);
    }
    return out.str();
}

std::string type_params_text(const std::vector<std::string>& names) {
    if (names.empty())
        return {};
    std::string out = "[";
    for (size_t i = 0; i < names.size(); i++) {
        if (i)
            out += ", ";
        out += names[i];
    }
    out += "]";
    return out;
}

std::string function_signature(const Function& fn) {
    std::ostringstream out;
    if (fn.pub)
        out << "pub ";
    if (fn.pure)
        out << "pure ";
    if (fn.is_extern) {
        out << "extern (C) " << fn.name;
    } else {
        out << "fn " << fn.name;
    }
    out << type_params_text(fn.type_params);
    out << "(" << params_text(fn.params) << ")";
    if (fn.ret && fn.ret->kind != Type::Kind::Void)
        out << " " << type_name(fn.ret);
    if (fn.is_extern)
        out << " = \"" << fn.extern_symbol << "\"";
    return out.str();
}

std::string trait_method_signature(const TraitMethod& method) {
    std::ostringstream out;
    if (method.pub)
        out << "pub ";
    if (method.pure)
        out << "pure ";
    out << "fn " << method.name << "(" << params_text(method.params) << ")";
    if (method.ret && method.ret->kind != Type::Kind::Void)
        out << " " << type_name(method.ret);
    return out.str();
}

std::string contract_params(const std::vector<Param>& params) {
    std::ostringstream out;
    out << "(" << params_text(params) << ")";
    return out.str();
}

std::string contract_expression(const Contract& c) {
    if (!c.expr)
        return {};
    std::string text = expr_to_string(*c.expr);
    if (c.kind == Contract::Kind::Post) {
        if (!c.result_name.empty())
            return c.result_name + " => " + text;
        return text;
    }
    return text;
}

std::string type_signature(const TypePtr& t) {
    std::ostringstream out;
    if (t->pub)
        out << "pub ";
    out << "type " << t->name << type_params_text(t->type_params);
    if (t->refinement && t->base) {
        out << " = " << type_name(t->base);
        for (auto& inv : t->invariants) {
            if (inv)
                out << " : invariant " << expr_to_string(*inv);
        }
        return out.str();
    }
    switch (t->kind) {
    case Type::Kind::Enum:
        out << " enum";
        break;
    case Type::Kind::ExternRecord:
        out << " extern";
        break;
    case Type::Kind::Sum:
        out << " =";
        for (auto& variant : t->variants) {
            out << " | " << variant.name;
            if (!variant.fields.empty()) {
                out << "(";
                for (size_t i = 0; i < variant.fields.size(); i++) {
                    if (i)
                        out << ", ";
                    out << (variant.fields[i].pub ? "pub " : "") << variant.fields[i].name << " "
                        << type_name(variant.fields[i].type);
                }
                out << ")";
            }
        }
        break;
    default:
        break;
    }
    return out.str();
}

std::string type_kind(const TypePtr& t) {
    if (t->refinement)
        return "type";
    switch (t->kind) {
    case Type::Kind::Enum:
        return "enum";
    case Type::Kind::ExternRecord:
        return "extern";
    case Type::Kind::Sum:
        return "sum";
    default:
        return "type";
    }
}

std::string type_group(const TypePtr& t) {
    switch (t->kind) {
    case Type::Kind::Enum:
        return "Enums";
    case Type::Kind::ExternRecord:
        return "Extern types";
    case Type::Kind::Sum:
        return "Sum types";
    default:
        return "Types";
    }
}

std::string item_group(const DocItem& item) {
    if (item.kind == "const")
        return "Constants";
    if (item.kind == "fn" || item.kind == "externfn")
        return "Functions";
    if (item.kind == "trait")
        return "Traits";
    if (item.kind == "contract")
        return "Contracts";
    if (item.kind == "impl")
        return "Implementations";
    if (item.kind == "enum")
        return "Enums";
    if (item.kind == "extern")
        return "Extern types";
    if (item.kind == "sum")
        return "Sum types";
    return "Types";
}

std::vector<std::string> group_order() {
    return {"Constants", "Types",     "Enums",     "Sum types",      "Extern types",
            "Traits",    "Contracts", "Functions", "Implementations"};
}

DocItem function_item(const Function& fn, const std::vector<std::string>& lines) {
    DocItem item;
    item.kind = fn.is_extern ? "externfn" : "fn";
    item.name = fn.name;
    item.is_private = !fn.pub;
    item.signature = function_signature(fn);
    item.doc = doc_before(lines, fn.pos.line);
    for (auto& contract : fn.contracts) {
        if (contract.kind == Contract::Kind::Pre) {
            std::string text = contract_expression(contract);
            if (!text.empty())
                item.notes.push_back("pre " + text);
        } else {
            std::string text = contract_expression(contract);
            if (!text.empty())
                item.notes.push_back("post " + text);
        }
    }
    return item;
}

DocField field_item(const Field& field, const std::vector<std::string>& lines) {
    DocField out;
    out.name = field.name;
    out.type = type_name(field.type);
    out.pub = field.pub;
    out.doc = doc_before(lines, field.pos.line);
    return out;
}

DocModule build_module(const fs::path& path, const std::string& name) {
    DocModule module;
    module.name = name;
    module.source = path;
    size_t slash = name.find_last_of('/');
    module.label = slash == std::string::npos ? name : name.substr(slash + 1);

    std::string source = read_file(path);
    std::vector<std::string> lines = split_lines(source);
    ModuleMetadata metadata;
    module.doc = module_doc(lines, metadata);
    module.authors = metadata.authors;
    module.year = metadata.year;
    module.license = metadata.license;
    Program program = parse_program(source);

    for (auto& global : program.globals) {
        DocItem item;
        item.kind = "const";
        item.name = global.name;
        item.is_private = !global.pub;
        std::ostringstream sig;
        if (global.pub)
            sig << "pub ";
        sig << "const " << global.name;
        if (global.type)
            sig << " " << type_name(global.type);
        if (global.expr)
            sig << " = " << expr_to_string(*global.expr);
        item.signature = sig.str();
        item.doc = doc_before(lines, global.pos.line);
        module.items.push_back(std::move(item));
    }

    for (auto& type : program.types) {
        DocItem item;
        item.kind = type_kind(type);
        item.name = type->name;
        item.is_private = !type->pub;
        item.signature = type_signature(type);
        item.doc = doc_before(lines, type->pos.line);
        for (auto& field : type->fields) {
            DocField out;
            out.name = field.name;
            out.type = type_name(field.type);
            out.pub = field.pub;
            if (field.pos.line > type->pos.line)
                out.doc = doc_before(lines, field.pos.line);
            item.fields.push_back(std::move(out));
        }
        for (auto& variant : type->variants) {
            DocVariant out;
            out.name = variant.name;
            if (variant.pos.line > type->pos.line)
                out.doc = doc_before(lines, variant.pos.line);
            for (auto& field : variant.fields) {
                DocField f;
                f.name = field.name;
                f.type = type_name(field.type);
                f.pub = field.pub;
                if (field.pos.line > variant.pos.line)
                    f.doc = doc_before(lines, field.pos.line);
                out.fields.push_back(std::move(f));
            }
            item.variants.push_back(std::move(out));
        }
        module.items.push_back(std::move(item));
    }

    for (auto& trait : program.traits) {
        DocItem item;
        item.kind = "trait";
        item.name = trait->name;
        item.is_private = !trait->pub;
        std::ostringstream sig;
        if (trait->pub)
            sig << "pub ";
        sig << "trait " << trait->name << type_params_text(trait->type_params);
        if (!trait->bases.empty()) {
            sig << " : ";
            for (size_t i = 0; i < trait->bases.size(); i++) {
                if (i)
                    sig << ", ";
                sig << trait->bases[i].name;
                if (!trait->bases[i].args.empty()) {
                    sig << "[";
                    for (size_t k = 0; k < trait->bases[i].args.size(); k++) {
                        if (k)
                            sig << ", ";
                        sig << type_name(trait->bases[i].args[k]);
                    }
                    sig << "]";
                }
            }
        }
        item.signature = sig.str();
        item.doc = doc_before(lines, trait->pos.line);
        for (auto& method : trait->methods) {
            DocItem m;
            m.kind = "fn";
            m.name = trait->name + "." + method.name;
            m.is_private = !method.pub;
            m.signature = trait_method_signature(method);
            m.doc = doc_before(lines, method.pos.line);
            for (auto& contract : method.contracts) {
                std::string text = contract_expression(contract);
                if (!text.empty())
                    m.notes.push_back(contract.kind == Contract::Kind::Pre ? "pre " + text
                                                                           : "post " + text);
            }
            item.methods.push_back(std::move(m));
        }
        module.items.push_back(std::move(item));
    }

    for (auto& contract : program.contracts) {
        DocItem item;
        item.kind = "contract";
        item.name = contract->name;
        item.is_private = !contract->pub;
        std::ostringstream sig;
        if (contract->pub)
            sig << "pub ";
        sig << "contract " << contract->name << contract_params(contract->params);
        if (!contract->bases.empty()) {
            sig << " : ";
            for (size_t i = 0; i < contract->bases.size(); i++) {
                if (i)
                    sig << ", ";
                sig << contract->bases[i].name << "(";
                for (size_t k = 0; k < contract->bases[i].args.size(); k++) {
                    if (k)
                        sig << ", ";
                    if (contract->bases[i].args[k])
                        sig << expr_to_string(*contract->bases[i].args[k]);
                }
                sig << ")";
            }
        }
        item.signature = sig.str();
        item.doc = doc_before(lines, contract->pos.line);
        for (auto& clause : contract->clauses) {
            std::string text = contract_expression(clause);
            if (!text.empty())
                item.notes.push_back(clause.kind == Contract::Kind::Pre ? "pre " + text
                                                                        : "post " + text);
        }
        module.items.push_back(std::move(item));
    }

    for (auto& fn : program.functions)
        module.items.push_back(function_item(*fn, lines));

    for (auto& impl : program.impls) {
        DocItem item;
        item.kind = "impl";
        item.name = type_name(impl->target) + "." + impl->trait_name;
        std::ostringstream sig;
        sig << "impl " << type_name(impl->target) << " of " << impl->trait_name;
        if (!impl->trait_args.empty()) {
            sig << "[";
            for (size_t i = 0; i < impl->trait_args.size(); i++) {
                if (i)
                    sig << ", ";
                sig << type_name(impl->trait_args[i]);
            }
            sig << "]";
        }
        item.signature = sig.str();
        item.doc = doc_before(lines, impl->pos.line);
        for (auto& method : impl->methods) {
            DocItem m = function_item(*method, lines);
            m.name = type_name(impl->target) + "." + method->name;
            item.methods.push_back(std::move(m));
        }
        module.items.push_back(std::move(item));
    }

    std::set<std::string> used;
    for (auto& item : module.items) {
        std::string base = slugify(item.kind + "-" + item.name);
        std::string id = base;
        int suffix = 1;
        while (!used.insert(id).second)
            id = base + "-" + std::to_string(++suffix);
        item.id = id;
        for (auto& method : item.methods) {
            std::string mbase = slugify(item.kind + "-" + method.name);
            std::string mid = mbase;
            suffix = 1;
            while (!used.insert(mid).second)
                mid = mbase + "-" + std::to_string(++suffix);
            method.id = mid;
        }
    }
    return module;
}

std::string module_output_name(const std::string& name, const std::string& ext) {
    std::string out = name;
    for (char& c : out)
        if (c == '/' || c == '\\')
            c = '.';
    return out + "." + ext;
}

struct NavNode {
    std::string label;
    std::string url;
    std::map<std::string, NavNode> children;
};

void build_nav(NavNode& root, const std::vector<DocModule>& modules) {
    for (auto& module : modules) {
        NavNode* node = &root;
        std::istringstream in(module.name);
        std::string part;
        std::vector<std::string> parts;
        while (std::getline(in, part, '/'))
            parts.push_back(part);
        for (size_t i = 0; i < parts.size(); i++) {
            if (parts[i].empty())
                continue;
            if (!node->children.count(parts[i])) {
                NavNode child;
                child.label = parts[i];
                node->children[parts[i]] = std::move(child);
            }
            node = &node->children[parts[i]];
        }
        node->url = module.outfile;
    }
}

std::string render_nav(const NavNode& node) {
    std::ostringstream out;
    for (auto& entry : node.children) {
        const NavNode& child = entry.second;
        out << "<li>";
        if (!child.url.empty())
            out << "<a href=\"" << escape_html(child.url) << "\">" << escape_html(child.label)
                << "</a>";
        else
            out << "<span class=\"section\">" << escape_html(child.label) << "</span>";
        if (!child.children.empty())
            out << "<ul>" << render_nav(child) << "</ul>";
        out << "</li>";
    }
    return out.str();
}

std::string join_notes(const std::vector<std::string>& notes) {
    std::ostringstream out;
    for (size_t i = 0; i < notes.size(); i++) {
        if (i)
            out << '\n';
        out << notes[i];
    }
    return out.str();
}

struct FieldSection {
    bool pub = false;
    std::vector<const DocField*> fields;
};

std::vector<FieldSection> field_sections(const std::vector<DocField>& fields) {
    FieldSection public_fields{true, {}};
    FieldSection private_fields{false, {}};
    for (auto& field : fields) {
        if (field.pub)
            public_fields.fields.push_back(&field);
        else
            private_fields.fields.push_back(&field);
    }
    std::vector<FieldSection> sections;
    if (!public_fields.fields.empty())
        sections.push_back(std::move(public_fields));
    if (!private_fields.fields.empty())
        sections.push_back(std::move(private_fields));
    return sections;
}

std::string render_fields_html(const std::vector<DocField>& fields) {
    if (fields.empty())
        return {};
    std::ostringstream out;
    for (auto& section : field_sections(fields)) {
        out << "<div class=\"field-group " << (section.pub ? "public" : "private") << "\">";
        out << "<h4 class=\"fields-heading\">" << (section.pub ? "Public fields" : "Private fields")
            << "</h4>";
        out << "<table class=\"fields\"><thead><tr><th>Field</th><th>Type</th>"
               "<th>Description</th></tr></thead><tbody>";
        for (auto* field : section.fields) {
            out << "<tr><td><code>" << escape_html(field->name) << "</code></td><td><code>"
                << escape_html(field->type) << "</code></td><td>"
                << render_inline_html(field->doc) << "</td></tr>";
        }
        out << "</tbody></table></div>";
    }
    return out.str();
}

std::string render_variants_html(const std::vector<DocVariant>& variants) {
    if (variants.empty())
        return {};
    std::ostringstream out;
    out << "<table class=\"fields\"><thead><tr><th>Variant</th><th>Fields</th>"
           "<th>Description</th></tr></thead><tbody>";
    for (auto& variant : variants) {
        std::string fields;
        for (size_t i = 0; i < variant.fields.size(); i++) {
            if (i)
                fields += ", ";
            fields += (variant.fields[i].pub ? "pub " : "") + variant.fields[i].name + " " +
                      variant.fields[i].type;
        }
        out << "<tr><td><code>" << escape_html(variant.name) << "</code></td><td><code>"
            << escape_html(fields) << "</code></td><td>" << render_inline_html(variant.doc)
            << "</td></tr>";
    }
    out << "</tbody></table>";
    return out.str();
}

std::string join_authors(const std::vector<std::string>& authors) {
    std::ostringstream out;
    for (size_t i = 0; i < authors.size(); i++) {
        if (i)
            out << ", ";
        out << authors[i];
    }
    return out.str();
}

std::string render_metadata_html(const DocModule& module) {
    if (module.authors.empty() && module.year.empty() && module.license.empty())
        return {};
    std::ostringstream out;
    out << "<dl class=\"module-meta\">";
    if (!module.authors.empty())
        out << "<dt>Author(s)</dt><dd>" << escape_html(join_authors(module.authors)) << "</dd>";
    if (!module.license.empty())
        out << "<dt>License</dt><dd>" << escape_html(module.license) << "</dd>";
    if (!module.year.empty())
        out << "<dt>Year</dt><dd>" << escape_html(module.year) << "</dd>";
    out << "</dl>";
    return out.str();
}

std::string render_metadata_markdown(const DocModule& module) {
    if (module.authors.empty() && module.year.empty() && module.license.empty())
        return {};
    std::ostringstream out;
    if (!module.authors.empty())
        out << "**Author(s):** " << join_authors(module.authors) << "\n\n";
    if (!module.license.empty())
        out << "**License:** " << module.license << "\n\n";
    if (!module.year.empty())
        out << "**Year:** " << module.year << "\n\n";
    return out.str();
}

std::string render_metadata_asciidoc(const DocModule& module) {
    if (module.authors.empty() && module.year.empty() && module.license.empty())
        return {};
    std::ostringstream out;
    if (!module.authors.empty())
        out << "*Author(s):* " << join_authors(module.authors) << "\n\n";
    if (!module.license.empty())
        out << "*License:* " << module.license << "\n\n";
    if (!module.year.empty())
        out << "*Year:* " << module.year << "\n\n";
    return out.str();
}

std::string render_item_html(const DocItem& item, int level) {
    std::ostringstream out;
    std::string heading = level <= 2 ? "h2" : (level == 3 ? "h3" : "h4");
    out << "<section id=\"" << escape_html(item.id) << "\" class=\"doc-node "
        << escape_html(item.kind) << (item.is_private ? " private" : "") << "\">";
    out << "<div class=\"title\"><" << heading << ">" << escape_html(item.name) << "</" << heading
        << "><a class=\"link\" href=\"#" << escape_html(item.id) << "\">#</a></div>";
    out << "<pre class=\"signature\"><code>" << escape_html(item.signature) << "</code></pre>";
    if (!item.doc.empty())
        out << render_doc_html(item.doc);
    if (!item.notes.empty())
        out << "<pre class=\"notes\"><code>" << escape_html(join_notes(item.notes))
            << "</code></pre>";
    out << render_fields_html(item.fields);
    out << render_variants_html(item.variants);
    if (!item.methods.empty()) {
        out << "<div class=\"methods\">";
        for (auto& method : item.methods)
            out << render_item_html(method, level + 1);
        out << "</div>";
    }
    out << "</section>";
    return out.str();
}

std::string render_module_html(const DocModule& module, const std::vector<DocModule>& all,
                               const std::string& project_name, const std::string& generated_at) {
    std::ostringstream out;
    out << "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
           "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
    out << "<title>" << escape_html(module.name) << " | " << escape_html(project_name)
        << "</title>";
    out << "<link rel=\"stylesheet\" href=\"doc.css\"><script src=\"dark-mode.js\"></script>"
           "</head><body><div id=\"page\">";

    NavNode root;
    build_nav(root, all);
    out << "<header class=\"doc-nav\"><div class=\"heading-container\"><div class=\"heading\">"
           "<div class=\"info\"><div class=\"module\">"
        << escape_html(project_name)
        << "</div>"
           "<div class=\"toggle-version-container\"><span>v" HAZE_VERSION "</span>"
           "<div id=\"dark-mode-toggle\" role=\"switch\" aria-checked=\"false\" "
           "title=\"Toggle dark mode\">&#9788;</div>"
           "<div id=\"private-toggle\" role=\"switch\" aria-checked=\"false\" "
           "title=\"Show private declarations\">&#8981;</div></div></div>";
    out << "<div id=\"search\"><input id=\"search-input\" type=\"text\" "
           "placeholder=\"Search...\" autocomplete=\"off\">"
           "<div id=\"search-results\" class=\"search-results\"></div></div>";
    out << "</div></div><nav class=\"content\"><ul><li><a href=\"index.html\">Modules</a></li>"
        << render_nav(root) << "</ul></nav></header>";

    out << "<div class=\"doc-scrollview\" tabindex=\"-1\" id=\"main-content\">"
           "<div class=\"doc-container\"><div class=\"doc-content\">";
    out << "<section class=\"doc-node module\"><div class=\"title\"><h1>"
        << escape_html(module.name) << "</h1></div>";
    if (!module.doc.empty())
        out << render_doc_html(module.doc);
    out << render_metadata_html(module);
    out << "<p class=\"source\">Source: <code>" << escape_html(module.source.generic_string())
        << "</code></p></section>";

    for (auto& group : group_order()) {
        bool any = false;
        bool any_public = false;
        for (auto& item : module.items) {
            if (item_group(item) != group)
                continue;
            any = true;
            if (!item.is_private)
                any_public = true;
        }
        if (!any)
            continue;
        out << "<h2 class=\"group" << (any_public ? "" : " private-only") << "\">"
            << escape_html(group) << "</h2>";
        for (auto& item : module.items)
            if (item_group(item) == group)
                out << render_item_html(item, 3);
    }

    out << "<div class=\"footer\">Generated by <code>haze doc</code> on "
        << escape_html(generated_at)
        << ".</div>"
           "</div></div></div></div>";
    out << "<script src=\"highlight.js\"></script>"
           "<script src=\"search_index.js\"></script><script src=\"search.js\"></script>"
           "</body></html>\n";
    return out.str();
}

std::string render_index_html(const std::vector<DocModule>& modules,
                              const std::string& project_name, const std::string& generated_at) {
    std::ostringstream out;
    out << "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
           "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
    out << "<title>" << escape_html(project_name)
        << "</title>"
           "<link rel=\"stylesheet\" href=\"doc.css\">"
           "<script src=\"dark-mode.js\"></script></head><body><div id=\"page\">";
    NavNode root;
    build_nav(root, modules);
    out << "<header class=\"doc-nav\"><div class=\"heading-container\"><div class=\"heading\">"
           "<div class=\"info\"><div class=\"module\">"
        << escape_html(project_name)
        << "</div>"
           "<div class=\"toggle-version-container\"><span>v" HAZE_VERSION "</span>"
           "<div id=\"dark-mode-toggle\" role=\"switch\" aria-checked=\"false\" "
           "title=\"Toggle dark mode\">&#9788;</div>"
           "<div id=\"private-toggle\" role=\"switch\" aria-checked=\"false\" "
           "title=\"Show private declarations\">&#8981;</div></div></div>";
    out << "<div id=\"search\"><input id=\"search-input\" type=\"text\" "
           "placeholder=\"Search...\" autocomplete=\"off\">"
           "<div id=\"search-results\" class=\"search-results\"></div></div>";
    out << "</div></div><nav class=\"content\"><ul><li><a class=\"active\" "
           "href=\"index.html\">Modules</a></li>"
        << render_nav(root) << "</ul></nav></header>";
    out << "<div class=\"doc-scrollview\" tabindex=\"-1\" id=\"main-content\">"
           "<div class=\"doc-container\"><div class=\"doc-content\">";
    out << "<section class=\"doc-node module\"><div class=\"title\"><h1>Haze modules</h1></div>"
           "<p>Documentation generated by <code>haze doc</code>.</p></section>";
    out << "<table class=\"fields\"><thead><tr><th>Module</th><th>Source</th></tr></thead><tbody>";
    for (auto& module : modules) {
        out << "<tr><td><a href=\"" << escape_html(module.outfile) << "\">"
            << escape_html(module.name) << "</a></td><td><code>"
            << escape_html(module.source.generic_string()) << "</code></td></tr>";
    }
    out << "</tbody></table>";
    out << "<div class=\"footer\">Generated by <code>haze doc</code> on "
        << escape_html(generated_at)
        << ".</div>"
           "</div></div></div></div>";
    out << "<script src=\"highlight.js\"></script>"
           "<script src=\"search_index.js\"></script><script src=\"search.js\"></script>"
           "</body></html>\n";
    return out.str();
}

std::string render_search_index(const std::vector<DocModule>& modules) {
    std::ostringstream out;
    out << "window.HAZE_SEARCH_INDEX = [\n";
    bool first = true;
    auto emit = [&](const DocModule& module, const DocItem& item) {
        if (!first)
            out << ",\n";
        first = false;
        std::string desc = item.doc;
        std::replace(desc.begin(), desc.end(), '\n', ' ');
        out << "{\"name\":\"" << escape_json(item.name) << "\",\"kind\":\""
            << escape_json(item.kind) << "\",\"module\":\"" << escape_json(module.name)
            << "\",\"url\":\"" << escape_json(module.outfile + "#" + item.id)
            << "\",\"description\":\"" << escape_json(desc) << "\"";
        if (item.is_private)
            out << ",\"private\":true";
        out << "}";
    };
    for (auto& module : modules) {
        for (auto& item : module.items) {
            emit(module, item);
            for (auto& method : item.methods)
                emit(module, method);
        }
    }
    out << "\n];\n";
    return out.str();
}

const char* kDocCss = R"CSS(:root {
    --background-color: #fff;
    --text-color: #000;
    --link-color: #1d5c8f;
    --menu-background-color: #2b4a6f;
    --menu-text-color: #fff;
    --menu-indent-line-color: #3b3b3b66;
    --code-background-color: #edf2f7;
    --code-signature-border-color: #5b7fa6;
    --title-bottom-line-color: #f1f5f8;
    --footer-text-color: #616161;
    --search-result-hover: #00000021;
    --tok-keyword: #1f4f7a;
    --tok-type: #3f5fa8;
    --tok-fn: #1f6f78;
    --tok-string: #99621e;
    --tok-number: #7c3f8c;
    --tok-comment: #7a8794;
    --tok-op: #8a5a1f;
    --tok-punct: #6b7280;
}
html.dark {
    --background-color: #1a202c;
    --text-color: #fff;
    --link-color: #8ab8e8;
    --menu-background-color: #1f344d;
    --menu-text-color: #fff;
    --menu-indent-line-color: #4a5568;
    --code-background-color: #2d3748;
    --code-signature-border-color: #4a6b8c;
    --title-bottom-line-color: #2d3748;
    --footer-text-color: #bbd3e1;
    --search-result-hover: #ffffff14;
    --tok-keyword: #7fb3e8;
    --tok-type: #a3b8f0;
    --tok-fn: #7fd1d9;
    --tok-string: #e6b980;
    --tok-number: #d6a7e6;
    --tok-comment: #8b9bab;
    --tok-op: #e0b87f;
    --tok-punct: #a0aec0;
}
* { box-sizing: border-box; }
html { height: 100%; }
body {
    margin: 0;
    height: 100%;
    font-family: Jost, -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif;
    background: var(--background-color);
    color: var(--text-color);
}
#page { height: 100%; }
a { color: var(--link-color); }
.doc-nav {
    position: fixed;
    width: 300px;
    left: 0;
    top: 0;
    bottom: 0;
    background: var(--menu-background-color);
    color: var(--menu-text-color);
    display: flex;
    flex-direction: column;
    overflow-y: auto;
    z-index: 10;
}
.doc-nav ul { list-style: none; padding: 0; margin: 0; }
.doc-nav .heading-container {
    position: sticky;
    top: 0;
    background: var(--menu-background-color);
    z-index: 10;
}
.doc-nav .info { display: flex; align-items: center; padding: 1rem 2rem 0.4rem 2rem; }
.doc-nav .info .module { font-size: 1.6rem; font-weight: 500; }
.doc-nav .toggle-version-container {
    margin-left: auto;
    display: flex;
    align-items: center;
    gap: 0.8rem;
    font-size: 0.8rem;
    opacity: 0.9;
}
#dark-mode-toggle, #private-toggle {
    cursor: pointer;
    font-size: 1.2rem;
    user-select: none;
    color: #fff;
    transition: color 0.15s ease;
}
html.dark #dark-mode-toggle, html.show-private #private-toggle { color: #ff5c5c; }
html:not(.show-private) .doc-node.private,
html:not(.show-private) .field-group.private,
html:not(.show-private) h2.group.private-only { display: none; }
.doc-nav #search { position: relative; margin: 0.6rem 1.2rem 1rem 1.2rem; }
.doc-nav #search input {
    width: 100%;
    border: none;
    border-radius: 0.2rem;
    padding: 0.5rem 1rem;
    outline: none;
    background: #00000044;
    color: #fff;
}
.doc-nav #search input::placeholder { color: #edf2f7; text-transform: uppercase; font-size: 12px; font-weight: 600; }
.search-results { display: none; margin-top: 0.4rem; max-height: 50vh; overflow-y: auto; }
.search-results.open { display: block; }
.search-results a {
    display: block;
    padding: 0.4rem 0.6rem;
    color: #fff;
    text-decoration: none;
    border-radius: 0.2rem;
}
.search-results a:hover, .search-results a.selected { background: var(--search-result-hover); }
.search-results .badge {
    float: right;
    font-size: 0.7rem;
    padding: 0 0.4rem;
    background: #00000044;
    border-radius: 9999px;
}
.search-results .desc { display: block; font-size: 0.7rem; opacity: 0.8; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.doc-nav .content { padding: 0 1.4rem 2rem 1.4rem; }
.doc-nav .content li { line-height: 1.8; }
.doc-nav .content a { color: var(--menu-text-color); text-decoration: none; user-select: none; }
.doc-nav .content a:hover { text-decoration: underline; }
.doc-nav .content a.active { font-weight: 700; }
.doc-nav .content .section { opacity: 0.85; }
.doc-nav .content ul ul { margin: 0.2rem 0; }
.doc-nav .content ul ul li {
    border-left: 1.7px solid var(--menu-indent-line-color);
    padding-left: 0.7rem;
}
.doc-scrollview { height: 100%; overflow-y: auto; margin-left: 300px; }
.doc-container { display: flex; }
.doc-content { flex: 1; padding: 1rem 3rem 3rem 3rem; max-width: 1100px; }
.doc-content p { line-height: 1.6; max-width: 100ch; }
.doc-content .module-meta { display: grid; grid-template-columns: max-content 1fr; gap: 0.1rem 0.8rem; margin: 0.6rem 0 1rem; }
.doc-content .module-meta dt { font-weight: 600; opacity: 0.8; }
.doc-content .module-meta dd { margin: 0; }
.doc-content .source { font-size: 0.8rem; color: var(--footer-text-color); }
.doc-node { padding-top: 1rem; overflow: hidden; word-break: break-word; }
.doc-node .title {
    display: flex;
    align-items: center;
    padding: 0.3rem;
    margin-bottom: 0.6rem;
    border-bottom: 1px solid var(--title-bottom-line-color);
}
.doc-node .title h1, .doc-node .title h2, .doc-node .title h3 { margin: 0; font-weight: 500; }
.doc-node .title h1 { font-size: 2rem; }
.doc-node .title h2 { font-size: 1.3rem; }
.doc-node .title h3 { font-size: 1.1rem; }
.doc-node .title h4 { font-size: 1rem; }
.doc-node .title .link { margin-left: auto; color: var(--code-signature-border-color); text-decoration: none; }
.doc-node .title .link:hover { color: var(--link-color); }
.doc-node .signature, .doc-node .notes {
    border-left: 3px solid var(--code-signature-border-color);
    background: var(--code-background-color);
    border-radius: 0 0.25rem 0.25rem 0;
    padding: 0.6rem 0.8rem;
    overflow-x: auto;
}
.doc-node .notes { border-left-style: dashed; font-size: 0.9rem; }
pre, code { font-family: "JetBrains Mono", "Fira Code", monospace; }
pre { margin: 0.4rem 0; }
code { background: var(--code-background-color); border-radius: 0.2rem; padding: 0 0.2rem; }
pre code { padding: 0; background: transparent; }
.tok-keyword { color: var(--tok-keyword); font-weight: 600; }
.tok-type { color: var(--tok-type); }
.tok-fn { color: var(--tok-fn); }
.tok-string { color: var(--tok-string); }
.tok-number { color: var(--tok-number); }
.tok-comment { color: var(--tok-comment); font-style: italic; }
.tok-op { color: var(--tok-op); }
.tok-punct { color: var(--tok-punct); }
.doc-node .methods { margin-left: 1.2rem; border-left: 1px solid var(--title-bottom-line-color); padding-left: 1rem; }
table { border-collapse: collapse; width: 100%; margin: 0.8rem 0 1.4rem; }
table th, table td { text-align: left; padding: 0.35rem 0.6rem; border-bottom: 1px solid var(--title-bottom-line-color); }
table th { border-bottom: 2px solid var(--code-signature-border-color); }
.doc-node .field-group { margin: 1rem 0 1.4rem; }
.doc-node .field-group table { margin: 0.35rem 0 0; }
.doc-node .fields-heading {
    margin: 0 0 0.35rem;
    padding-left: 0.55rem;
    border-left: 3px solid var(--code-signature-border-color);
    font-size: 1rem;
    font-weight: 600;
    line-height: 1.5;
    letter-spacing: normal;
    text-transform: none;
    opacity: 1;
}
.doc-node .field-group.private .fields-heading {
    border-left-color: var(--title-bottom-line-color);
    color: var(--footer-text-color);
}
.doc-content .group { margin-top: 2.4rem; font-size: 1.1rem; text-transform: uppercase; letter-spacing: 0.06em; opacity: 0.7; }
.doc-content .footer {
    margin-top: 3rem;
    padding-top: 1rem;
    border-top: 1px solid var(--title-bottom-line-color);
    color: var(--footer-text-color);
    font-size: 0.8rem;
}
@media (max-width: 900px) {
    .doc-nav { position: static; width: 100%; height: auto; }
    .doc-scrollview { margin-left: 0; }
    .doc-content { padding: 1rem; }
}
)CSS";

const char* kDarkModeJs = R"JS((function () {
    var root = document.documentElement;
    var saved = null;
    var savedPrivate = null;
    try {
        saved = localStorage.getItem('haze-doc-theme');
        savedPrivate = localStorage.getItem('haze-doc-show-private');
    } catch (e) {}
    if (saved === 'dark') root.classList.add('dark');
    if (savedPrivate === 'true') root.classList.add('show-private');
    function updateButton() {
        var button = document.getElementById('dark-mode-toggle');
        if (!button) return;
        var dark = root.classList.contains('dark');
        button.setAttribute('aria-checked', dark ? 'true' : 'false');
    }
    function updatePrivateButton() {
        var button = document.getElementById('private-toggle');
        if (!button) return;
        var shown = root.classList.contains('show-private');
        button.setAttribute('aria-checked', shown ? 'true' : 'false');
        button.title = shown ? 'Hide private declarations' : 'Show private declarations';
    }
    function refreshSearch() {
        var input = document.getElementById('search-input');
        if (input && input.value)
            input.dispatchEvent(new Event('input'));
    }
    document.addEventListener('DOMContentLoaded', function () {
        var button = document.getElementById('dark-mode-toggle');
        if (button) {
            button.addEventListener('click', function () {
                root.classList.toggle('dark');
                try {
                    localStorage.setItem('haze-doc-theme',
                        root.classList.contains('dark') ? 'dark' : 'light');
                } catch (e) {}
                updateButton();
            });
        }
        var privateButton = document.getElementById('private-toggle');
        if (privateButton) {
            privateButton.addEventListener('click', function () {
                root.classList.toggle('show-private');
                try {
                    localStorage.setItem('haze-doc-show-private',
                        root.classList.contains('show-private') ? 'true' : 'false');
                } catch (e) {}
                updatePrivateButton();
                refreshSearch();
            });
        }
        updateButton();
        updatePrivateButton();
    });
})();
)JS";

const char* kHighlightJs = R"JS((function () {
    var keywords = {
        fn: 1, pub: 1, pure: 1, type: 1, trait: 1, impl: 1, contract: 1, extern: 1,
        const: 1, let: 1, var: 1, return: 1, if: 1, else: 1, match: 1, for: 1,
        in: 1, while: 1, defer: 1, assert: 1, break: 1, continue: 1, as: 1, is: 1,
        of: 1, enum: 1, invariant: 1, pre: 1, post: 1, use: 1, test: 1, true: 1,
        false: 1, void: 1
    };
    var types = {
        i8: 1, i16: 1, i32: 1, i64: 1, u8: 1, u16: 1, u32: 1, u64: 1, f64: 1,
        bool: 1, str: 1, rune: 1, cstr: 1, ptr: 1, bytes: 1, List: 1, Map: 1,
        Option: 1, Result: 1, Self: 1
    };
    function escapeHtml(text) {
        return text.replace(/[&<>"]/g, function (c) {
            return {'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'}[c];
        });
    }
    function span(kind, text) {
        return '<span class="tok-' + kind + '">' + escapeHtml(text) + '</span>';
    }
    function isIdent(ch) { return /[A-Za-z_]/.test(ch); }
    function isIdentPart(ch) { return /[A-Za-z0-9_]/.test(ch); }
    function isDigit(ch) { return /[0-9]/.test(ch); }
    function isOp(ch) { return /[+\-*\/%=<>!&|^~?]/.test(ch); }
    function highlight(text) {
        var out = '';
        var i = 0;
        while (i < text.length) {
            var ch = text[i];
            if (/\s/.test(ch)) {
                out += escapeHtml(ch);
                i++;
                continue;
            }
            if (ch === '/' && text[i + 1] === '/') {
                var commentEnd = text.indexOf('\n', i);
                if (commentEnd === -1) commentEnd = text.length;
                out += span('comment', text.slice(i, commentEnd));
                i = commentEnd;
                continue;
            }
            if (ch === '"' || (ch === '$' && text[i + 1] === '"')) {
                var stringStart = i;
                if (ch === '$') i++;
                i++;
                while (i < text.length) {
                    if (text[i] === '\\') {
                        i += 2;
                        continue;
                    }
                    if (text[i] === '"') {
                        i++;
                        break;
                    }
                    i++;
                }
                out += span('string', text.slice(stringStart, i));
                continue;
            }
            if (isDigit(ch)) {
                var numberStart = i;
                while (i < text.length && /[0-9A-Fa-fxX_.]/.test(text[i])) i++;
                out += span('number', text.slice(numberStart, i));
                continue;
            }
            if (isIdent(ch)) {
                var identStart = i;
                i++;
                while (i < text.length && isIdentPart(text[i])) i++;
                var word = text.slice(identStart, i);
                var rest = text.slice(i);
                if (keywords[word] === 1) out += span('keyword', word);
                else if (types[word] === 1) out += span('type', word);
                else if (/^\s*\(/.test(rest)) out += span('fn', word);
                else if (/^[A-Z]/.test(word)) out += span('type', word);
                else out += escapeHtml(word);
                continue;
            }
            if (/[(){}\[\],.:;]/.test(ch)) {
                out += span('punct', ch);
                i++;
                continue;
            }
            if (isOp(ch)) {
                var opStart = i;
                while (i < text.length && isOp(text[i])) i++;
                out += span('op', text.slice(opStart, i));
                continue;
            }
            out += escapeHtml(ch);
            i++;
        }
        return out;
    }
    function run() {
        var codes = document.querySelectorAll('pre.signature > code, pre.notes > code');
        for (var i = 0; i < codes.length; i++)
            codes[i].innerHTML = highlight(codes[i].textContent);
    }
    if (document.readyState === 'loading')
        document.addEventListener('DOMContentLoaded', run);
    else
        run();
})();
)JS";

const char* kSearchJs = R"JS((function () {
    var input = document.getElementById('search-input');
    var results = document.getElementById('search-results');
    if (!input || !results) return;
    var index = window.HAZE_SEARCH_INDEX || [];
    var selected = -1;
    var links = [];
    function escapeHtml(value) {
        return String(value).replace(/[&<>"]/g, function (c) {
            return {'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'}[c];
        });
    }
    function close() {
        results.classList.remove('open');
        results.innerHTML = '';
        links = [];
        selected = -1;
    }
    function render() {
        var query = input.value.trim().toLowerCase();
        if (!query) { close(); return; }
        var matches = [];
        var showPrivate = document.documentElement.classList.contains('show-private');
        for (var i = 0; i < index.length; i++) {
            var entry = index[i];
            if (entry.private && !showPrivate) continue;
            var haystack = (entry.name + ' ' + entry.module + ' ' + entry.description).toLowerCase();
            if (haystack.indexOf(query) === -1) continue;
            matches.push(entry);
            if (matches.length >= 60) break;
        }
        selected = matches.length ? 0 : -1;
        links = [];
        if (!matches.length) {
            results.innerHTML = '<a style="opacity:.7">No matches</a>';
            results.classList.add('open');
            return;
        }
        var html = '';
        for (var k = 0; k < matches.length; k++) {
            var entry = matches[k];
            html += '<a href="' + entry.url + '" data-index="' + k + '"' +
                    (k === selected ? ' class="selected"' : '') + '>' +
                    '<span class="badge">' + escapeHtml(entry.kind) + '</span>' +
                    escapeHtml(entry.name) +
                    '<span class="desc">' + escapeHtml(entry.module + ' - ' + entry.description) +
                    '</span></a>';
        }
        results.innerHTML = html;
        results.classList.add('open');
        links = Array.prototype.slice.call(results.querySelectorAll('a[href]'));
    }
    input.addEventListener('input', render);
    input.addEventListener('keydown', function (event) {
        if (!links.length) return;
        if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
            event.preventDefault();
            links[selected].classList.remove('selected');
            selected += event.key === 'ArrowDown' ? 1 : -1;
            if (selected < 0) selected = links.length - 1;
            if (selected >= links.length) selected = 0;
            links[selected].classList.add('selected');
            links[selected].scrollIntoView({block: 'nearest'});
        } else if (event.key === 'Enter' && selected >= 0) {
            event.preventDefault();
            window.location.href = links[selected].getAttribute('href');
        } else if (event.key === 'Escape') {
            close();
        }
    });
    document.addEventListener('click', function (event) {
        if (!results.contains(event.target) && event.target !== input) close();
    });
    document.addEventListener('keydown', function (event) {
        if (event.repeat || event.altKey || event.shiftKey) return;
        if (!(event.ctrlKey || event.metaKey)) return;
        if (!event.key || event.key.toLowerCase() !== 'k') return;
        event.preventDefault();
        if (document.activeElement === input) {
            input.blur();
            close();
        } else {
            input.focus();
            input.select();
        }
    });
})();
)JS";

std::string render_module_markdown(const DocModule& module, const std::string& generated_at) {
    std::ostringstream out;
    out << "# " << module.name << "\n\n";
    if (!module.doc.empty())
        out << render_doc_markdown(module.doc) << "\n\n";
    out << render_metadata_markdown(module);
    out << "> Source: `" << module.source.generic_string() << "`\n\n";
    for (auto& group : group_order()) {
        bool any = false;
        for (auto& item : module.items)
            if (item_group(item) == group)
                any = true;
        if (!any)
            continue;
        out << "## " << group << "\n\n";
        for (auto& item : module.items) {
            if (item_group(item) != group)
                continue;
            out << "### `" << item.signature << "`\n\n";
            if (!item.doc.empty())
                out << render_doc_markdown(item.doc) << "\n\n";
            if (!item.notes.empty())
                out << "```\n" << join_notes(item.notes) << "\n```\n\n";
            if (!item.fields.empty()) {
                for (auto& section : field_sections(item.fields)) {
                    out << "**" << (section.pub ? "Public fields" : "Private fields")
                        << "**\n\n";
                    out << "| Field | Type | Description |\n| --- | --- | --- |\n";
                    for (auto* field : section.fields)
                        out << "| `" << field->name << "` | `" << field->type << "` | "
                            << field->doc << " |\n";
                    out << "\n";
                }
            }
            if (!item.variants.empty()) {
                out << "| Variant | Fields | Description |\n| --- | --- | --- |\n";
                for (auto& variant : item.variants) {
                    std::string fields;
                    for (size_t i = 0; i < variant.fields.size(); i++) {
                        if (i)
                            fields += ", ";
                        fields += (variant.fields[i].pub ? "pub " : "") + variant.fields[i].name +
                                  " " + variant.fields[i].type;
                    }
                    out << "| `" << variant.name << "` | `" << fields << "` | " << variant.doc
                        << " |\n";
                }
                out << "\n";
            }
            for (auto& method : item.methods) {
                out << "#### `" << method.signature << "`\n\n";
                if (!method.doc.empty())
                    out << render_doc_markdown(method.doc) << "\n\n";
                if (!method.notes.empty())
                    out << "```\n" << join_notes(method.notes) << "\n```\n\n";
            }
        }
    }
    out << "---\n\nGenerated on " << generated_at << ".\n";
    return out.str();
}

std::string render_module_asciidoc(const DocModule& module, const std::string& generated_at) {
    std::ostringstream out;
    out << "= " << module.name << "\n\n";
    if (!module.doc.empty())
        out << render_doc_asciidoc(module.doc) << "\n\n";
    out << render_metadata_asciidoc(module);
    out << "Source: `" << module.source.generic_string() << "`\n\n";
    for (auto& group : group_order()) {
        bool any = false;
        for (auto& item : module.items)
            if (item_group(item) == group)
                any = true;
        if (!any)
            continue;
        out << "== " << group << "\n\n";
        for (auto& item : module.items) {
            if (item_group(item) != group)
                continue;
            out << "=== `" << item.signature << "`\n\n";
            if (!item.doc.empty())
                out << render_doc_asciidoc(item.doc) << "\n\n";
            if (!item.notes.empty())
                out << "----\n" << join_notes(item.notes) << "\n----\n\n";
            if (!item.fields.empty()) {
                for (auto& section : field_sections(item.fields)) {
                    out << "*" << (section.pub ? "Public fields" : "Private fields")
                        << "*\n\n";
                    out << "[cols=\"1,1,2\",options=\"header\"]\n|===\n"
                           "| Field | Type | Description\n";
                    for (auto* field : section.fields)
                        out << "| `" << field->name << "` | `" << field->type << "` | "
                            << field->doc << "\n";
                    out << "|===\n\n";
                }
            }
            if (!item.variants.empty()) {
                out << "[cols=\"1,1,2\",options=\"header\"]\n|===\n| Variant | Fields | "
                       "Description\n";
                for (auto& variant : item.variants) {
                    std::string fields;
                    for (size_t i = 0; i < variant.fields.size(); i++) {
                        if (i)
                            fields += ", ";
                        fields += (variant.fields[i].pub ? "pub " : "") + variant.fields[i].name +
                                  " " + variant.fields[i].type;
                    }
                    out << "| `" << variant.name << "` | `" << fields << "` | " << variant.doc
                        << "\n";
                }
                out << "|===\n\n";
            }
            for (auto& method : item.methods) {
                out << "==== `" << method.signature << "`\n\n";
                if (!method.doc.empty())
                    out << render_doc_asciidoc(method.doc) << "\n\n";
                if (!method.notes.empty())
                    out << "----\n" << join_notes(method.notes) << "\n----\n\n";
            }
        }
    }
    out << "Generated on " << generated_at << ".\n";
    return out.str();
}

std::string render_index_markdown(const std::vector<DocModule>& modules, const std::string& ext,
                                  const std::string& generated_at) {
    std::ostringstream out;
    out << "# Haze modules\n\nDocumentation generated by `haze doc`.\n\n";
    for (auto& module : modules) {
        out << "- [" << module.name << "](" << module_output_name(module.name, ext) << ")\n";
    }
    out << "\n---\n\nGenerated on " << generated_at << ".\n";
    return out.str();
}

std::string render_index_asciidoc(const std::vector<DocModule>& modules, const std::string& ext,
                                  const std::string& generated_at) {
    std::ostringstream out;
    out << "= Haze modules\n\nDocumentation generated by `haze doc`.\n\n";
    for (auto& module : modules) {
        out << "* [" << module.name << "](" << module_output_name(module.name, ext) << ")\n";
    }
    out << "\nGenerated on " << generated_at << ".\n";
    return out.str();
}

bool has_hz_extension(const fs::path& path) {
    std::string ext = path.extension().string();
    for (char& c : ext)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".hz";
}

std::vector<fs::path> collect_files(const fs::path& input) {
    std::vector<fs::path> files;
    std::error_code ec;
    if (fs::is_regular_file(input, ec)) {
        if (!has_hz_extension(input))
            throw std::runtime_error("haze doc expects a .hz file or directory");
        files.push_back(input);
        return files;
    }
    if (!fs::is_directory(input, ec))
        throw std::runtime_error("input not found: " + input.string());
    for (fs::recursive_directory_iterator
             it(input, fs::directory_options::skip_permission_denied, ec),
         end;
         it != end; it.increment(ec)) {
        if (ec)
            break;
        if (!it->is_regular_file())
            continue;
        std::string filename = it->path().filename().string();
        if (!filename.empty() && filename.front() == '.')
            continue;
        if (has_hz_extension(it->path()))
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string module_name_for(const fs::path& file, const fs::path& root, bool from_dir) {
    fs::path rel;
    std::error_code ec;
    if (from_dir)
        rel = fs::relative(file, root, ec);
    else
        rel = file.filename();
    if (ec)
        rel = file.filename();
    if (rel.filename() == "core.hz")
        rel = rel.parent_path();
    else
        rel.replace_extension();
    std::string name = rel.generic_string();
    if (name.empty())
        name = file.stem().string();
    return name;
}

std::string project_name_for(const fs::path& input) {
    std::error_code ec;
    fs::path absolute = fs::weakly_canonical(fs::absolute(input, ec), ec);
    if (ec)
        absolute = fs::absolute(input);
    fs::path start = fs::is_directory(absolute, ec) ? absolute : absolute.parent_path();
    for (fs::path dir = start; !dir.empty(); dir = dir.parent_path()) {
        if (fs::is_regular_file(dir / "haze.toml", ec)) {
            std::istringstream in(read_file(dir / "haze.toml"));
            std::string line;
            bool in_package = false;
            while (std::getline(in, line)) {
                std::string text = trim(line);
                if (text.empty() || text.front() == '#')
                    continue;
                if (text.front() == '[') {
                    in_package = text.rfind("[package]", 0) == 0;
                    continue;
                }
                if (!in_package)
                    continue;
                size_t eq = text.find('=');
                if (eq == std::string::npos || trim(text.substr(0, eq)) != "name")
                    continue;
                std::string value = trim(text.substr(eq + 1));
                size_t first = value.find('"');
                size_t last = value.rfind('"');
                if (first != std::string::npos && last != std::string::npos && last > first)
                    return value.substr(first + 1, last - first - 1);
            }
        }
        if (dir == dir.parent_path())
            break;
    }
    fs::path fallback =
        fs::is_directory(absolute, ec) ? absolute.filename() : absolute.parent_path().filename();
    if (fallback.empty())
        fallback = absolute.stem();
    std::string name = fallback.generic_string();
    return name.empty() ? std::string("haze") : name;
}

} // namespace

int generate_docs(const std::string& input, const std::string& output, DocFormat format) {
    fs::path source = input;
    std::error_code ec;
    bool from_dir = fs::is_directory(source, ec);
    std::vector<fs::path> files = collect_files(source);
    if (files.empty())
        throw std::runtime_error("no .hz files found in " + input);

    std::vector<DocModule> modules;
    for (auto& file : files) {
        std::string name = module_name_for(file, source, from_dir);
        modules.push_back(build_module(file, name));
    }

    std::string ext = format == DocFormat::Markdown   ? "md"
                      : format == DocFormat::AsciiDoc ? "adoc"
                                                      : "html";
    for (auto& module : modules)
        module.outfile = module_output_name(module.name, ext);

    fs::path output_path =
        output.empty() ? fs::path(fs::path(input).stem().string() + "-docs") : fs::path(output);
    std::string generated_at = generated_timestamp();
    bool single_file =
        format != DocFormat::Html && !output.empty() && output_path.extension() == ("." + ext);
    if (single_file) {
        std::ostringstream out;
        for (size_t i = 0; i < modules.size(); i++) {
            if (i)
                out << (format == DocFormat::Markdown ? "\n\n---\n\n" : "\n\n<<<\n\n");
            out << (format == DocFormat::Markdown
                        ? render_module_markdown(modules[i], generated_at)
                        : render_module_asciidoc(modules[i], generated_at));
        }
        write_file(output_path, out.str());
        std::printf("haze: wrote %s\n", output_path.string().c_str());
        return 0;
    }

    fs::create_directories(output_path, ec);
    std::string project_name = project_name_for(source);
    if (format == DocFormat::Html) {
        write_file(output_path / "doc.css", kDocCss);
        write_file(output_path / "dark-mode.js", kDarkModeJs);
        write_file(output_path / "highlight.js", kHighlightJs);
        write_file(output_path / "search.js", kSearchJs);
        write_file(output_path / "search_index.js", render_search_index(modules));
        write_file(output_path / "index.html",
                   render_index_html(modules, project_name, generated_at));
        for (auto& module : modules)
            write_file(output_path / module.outfile,
                       render_module_html(module, modules, project_name, generated_at));
    } else if (format == DocFormat::Markdown) {
        write_file(output_path / ("index." + ext),
                   render_index_markdown(modules, ext, generated_at));
        for (auto& module : modules)
            write_file(output_path / module.outfile, render_module_markdown(module, generated_at));
    } else {
        write_file(output_path / ("index." + ext),
                   render_index_asciidoc(modules, ext, generated_at));
        for (auto& module : modules)
            write_file(output_path / module.outfile, render_module_asciidoc(module, generated_at));
    }
    std::printf("haze: wrote documentation for %zu module(s) to %s\n", modules.size(),
                output_path.string().c_str());
    return 0;
}

} // namespace haze
