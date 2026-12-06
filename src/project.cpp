#include "haze.h"
#include "haze_version.h"
#include "libqbe.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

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

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string shell_quote(const std::string& s) {
#if defined(_WIN32)
    std::string out = "\"";
    for (char c : s) {
        if (c == '"')
            out += "\\\"";
        else
            out.push_back(c);
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";
        else
            out.push_back(c);
    }
    out += "'";
    return out;
#endif
}

int run_tool(const std::vector<std::string>& argv, const fs::path& cwd = {}) {
    std::ostringstream cmd;
    if (!cwd.empty()) {
#if defined(_WIN32)
        cmd << "cd /d ";
#else
        cmd << "cd ";
#endif
        cmd << shell_quote(cwd.string()) << " && ";
    }
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
    int rc = std::system(cmd.str().c_str());
#if defined(_WIN32)
    return rc;
#else
    if (rc == -1)
        return 1;
    if (WIFEXITED(rc))
        return WEXITSTATUS(rc);
    return 1;
#endif
}

std::string run_capture(const std::vector<std::string>& argv, const fs::path& cwd = {}) {
    std::ostringstream cmd;
    if (!cwd.empty()) {
#if defined(_WIN32)
        cmd << "cd /d ";
#else
        cmd << "cd ";
#endif
        cmd << shell_quote(cwd.string()) << " && ";
    }
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
#if defined(_WIN32)
    FILE* pipe = _popen(cmd.str().c_str(), "r");
#else
    FILE* pipe = popen(cmd.str().c_str(), "r");
#endif
    if (!pipe)
        return {};
    std::string out;
    char buffer[4096];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0)
        out.append(buffer, n);
#if defined(_WIN32)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    return trim(out);
}

bool command_exists(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path)
        return false;
#if defined(_WIN32)
    char sep = ';';
#else
    char sep = ':';
#endif
    std::string all(path);
    size_t start = 0;
    while (start <= all.size()) {
        size_t end = all.find(sep, start);
        if (end == std::string::npos)
            end = all.size();
        fs::path dir = all.substr(start, end - start);
        if (!dir.empty()) {
            std::error_code ec;
            fs::path candidate = dir / name;
            if (fs::is_regular_file(candidate, ec))
                return true;
#if defined(_WIN32)
            if (fs::is_regular_file(dir / (name + ".exe"), ec))
                return true;
#endif
        }
        if (end == all.size())
            break;
        start = end + 1;
    }
    return false;
}

std::string sanitize_package_name(const std::string& raw) {
    std::string out;
    bool last_sep = true;
    for (char c : lower(raw)) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(c);
            last_sep = false;
        } else if (!last_sep) {
            out.push_back('_');
            last_sep = true;
        }
    }
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    if (out.empty())
        out = "haze_project";
    if (std::isdigit(static_cast<unsigned char>(out[0])))
        out = "p_" + out;
    return out;
}

std::string strip_comment(const std::string& line) {
    bool in_string = false;
    bool escape = false;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (in_string) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            continue;
        }
        if (c == '#')
            return line.substr(0, i);
    }
    return line;
}

std::string parse_quoted(const std::string& value, size_t& i) {
    if (i >= value.size() || value[i] != '"')
        return {};
    i++;
    std::string out;
    while (i < value.size()) {
        char c = value[i++];
        if (c == '"')
            break;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (i >= value.size())
            break;
        char e = value[i++];
        switch (e) {
        case 'n':
            out.push_back('\n');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case '"':
            out.push_back('"');
            break;
        case '\\':
            out.push_back('\\');
            break;
        default:
            out.push_back(e);
            break;
        }
    }
    return out;
}

std::string quote_string(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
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
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out += "\"";
    return out;
}

using Dependency = ManifestDependency;

struct LockFile {
    std::vector<Dependency> packages;
};

std::string infer_vcs(const std::string& url) {
    std::string u = lower(url);
    if (u.rfind("veins://", 0) == 0 || u.rfind("vn://", 0) == 0)
        return "vn";
    if (u.rfind("svn://", 0) == 0 || u.rfind("svn+ssh://", 0) == 0 ||
        u.rfind("svn+https://", 0) == 0 || u.find("/svn/") != std::string::npos ||
        u.find("subversion") != std::string::npos || u.find("svn.") != std::string::npos)
        return "svn";
    return "git";
}

std::string dependency_name(const std::string& url) {
    std::string u = url;
    while (!u.empty() && (u.back() == '/' || u.back() == '\\'))
        u.pop_back();
    size_t slash = u.find_last_of("/\\:");
    std::string name = slash == std::string::npos ? u : u.substr(slash + 1);
    if (name.size() > 4 && lower(name.substr(name.size() - 4)) == ".git")
        name = name.substr(0, name.size() - 4);
    return sanitize_package_name(name);
}

struct TomlField;
struct TomlValue {
    enum class Kind { String, Integer, Float, Bool, Array, Table };
    Kind kind = Kind::String;
    std::string str;
    long long ival = 0;
    double fval = 0.0;
    bool bval = false;
    std::vector<TomlValue> items;
    std::vector<TomlField> fields;
    Pos pos{1, 1};
    Pos end{1, 1};
};

struct TomlField {
    std::string key;
    Pos key_pos{1, 1};
    Pos key_end{1, 1};
    TomlValue value;
};

struct TomlEntry {
    std::string section;
    std::string key;
    Pos key_pos{1, 1};
    Pos key_end{1, 1};
    TomlValue value;
};

struct TomlSection {
    std::string name;
    Pos pos{1, 1};
    Pos end{1, 1};
};

std::string toml_type_name(TomlValue::Kind kind) {
    switch (kind) {
    case TomlValue::Kind::String:
        return "a string";
    case TomlValue::Kind::Integer:
        return "an integer";
    case TomlValue::Kind::Float:
        return "a float";
    case TomlValue::Kind::Bool:
        return "a boolean";
    case TomlValue::Kind::Array:
        return "an array";
    case TomlValue::Kind::Table:
        return "an inline table";
    }
    return "a value";
}

bool parse_integer_literal(const std::string& token, long long& out) {
    std::string digits;
    size_t i = 0;
    if (i < token.size() && (token[i] == '+' || token[i] == '-'))
        digits += token[i++];
    if (i >= token.size())
        return false;
    int base = 10;
    if (token[i] == '0' && i + 1 < token.size() && (token[i + 1] == 'x' || token[i + 1] == 'X')) {
        base = 16;
        i += 2;
    } else if (token[i] == '0' && i + 1 < token.size() &&
               (token[i + 1] == 'o' || token[i + 1] == 'O')) {
        base = 8;
        i += 2;
    } else if (token[i] == '0' && i + 1 < token.size() &&
               (token[i + 1] == 'b' || token[i + 1] == 'B')) {
        base = 2;
        i += 2;
    }
    if (i >= token.size())
        return false;
    bool last_underscore = true;
    for (; i < token.size(); i++) {
        char c = token[i];
        if (c == '_') {
            if (last_underscore)
                return false;
            last_underscore = true;
            continue;
        }
        int digit = -1;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        if (digit < 0 || digit >= base)
            return false;
        digits += c;
        last_underscore = false;
    }
    if (last_underscore)
        return false;
    try {
        size_t used = 0;
        long long value = std::stoll(digits, &used, base);
        if (used != digits.size())
            return false;
        out = value;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool parse_float_literal(const std::string& token, double& out) {
    std::string lower_token;
    for (char c : token)
        lower_token += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool special = lower_token == "inf" || lower_token == "+inf" || lower_token == "-inf" ||
                   lower_token == "nan" || lower_token == "+nan" || lower_token == "-nan";
    if (!special && token.find_first_of(".eE") == std::string::npos)
        return false;
    std::string clean;
    for (char c : token) {
        if (c != '_')
            clean += c;
    }
    char* end = nullptr;
    double value = std::strtod(clean.c_str(), &end);
    if (end != clean.c_str() + clean.size())
        return false;
    out = value;
    return true;
}

class TomlParser {
public:
    explicit TomlParser(const std::string& text) : text_(text) {}

    void parse(std::vector<TomlEntry>& entries, std::vector<TomlSection>& sections) {
        while (true) {
            skip_blank();
            if (eof())
                break;
            if (peek() == '[')
                parse_table(sections);
            else
                parse_assignment(entries);
            end_of_line();
        }
    }

private:
    const std::string& text_;
    size_t i_ = 0;
    int line_ = 1;
    int col_ = 1;
    std::string section_;

    bool eof() const {
        return i_ >= text_.size();
    }

    char peek(size_t ahead = 0) const {
        return i_ + ahead < text_.size() ? text_[i_ + ahead] : '\0';
    }

    char take() {
        char c = text_[i_++];
        if (c == '\n') {
            line_++;
            col_ = 1;
        } else {
            col_++;
        }
        return c;
    }

    Pos here() const {
        return Pos{line_, col_};
    }

    [[noreturn]] void fail(const Pos& pos, const std::string& message) const {
        throw Error(pos, message);
    }

    void skip_ws() {
        while (!eof() && (peek() == ' ' || peek() == '\t'))
            take();
    }

    void skip_comment() {
        if (!eof() && peek() == '#')
            while (!eof() && peek() != '\n')
                take();
    }

    void skip_blank() {
        while (!eof()) {
            if (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') {
                take();
                continue;
            }
            if (peek() == '#') {
                skip_comment();
                continue;
            }
            break;
        }
    }

    void skip_array_ws() {
        while (!eof()) {
            if (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') {
                take();
                continue;
            }
            if (peek() == '#') {
                skip_comment();
                continue;
            }
            break;
        }
    }

    void end_of_line() {
        skip_ws();
        skip_comment();
        if (eof())
            return;
        if (peek() == '\r')
            take();
        if (eof())
            return;
        if (peek() == '\n') {
            take();
            return;
        }
        fail(here(), "unexpected characters after value");
    }

    static bool is_bare_key_char(char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-';
    }

    std::string parse_key_part() {
        if (eof())
            fail(here(), "expected a key");
        if (peek() == '"')
            return parse_basic_string();
        if (peek() == '\'')
            return parse_literal_string();
        if (!is_bare_key_char(peek()))
            fail(here(), "expected a key");
        std::string key;
        while (!eof() && is_bare_key_char(peek()))
            key += take();
        return key;
    }

    std::string parse_key_path() {
        std::string key = parse_key_part();
        while (true) {
            size_t saved_i = i_;
            int saved_line = line_;
            int saved_col = col_;
            skip_ws();
            if (!eof() && peek() == '.') {
                take();
                skip_ws();
                key += '.';
                key += parse_key_part();
                continue;
            }
            i_ = saved_i;
            line_ = saved_line;
            col_ = saved_col;
            return key;
        }
    }

    void parse_table(std::vector<TomlSection>& sections) {
        Pos start = here();
        take();
        if (!eof() && peek() == '[')
            fail(here(), "array-of-tables ([[...]]) is not supported in haze.toml");
        skip_ws();
        std::string name = parse_key_path();
        skip_ws();
        if (eof() || peek() != ']')
            fail(here(), "expected ']' to close the table header");
        take();
        Pos end = here();
        for (auto& existing : sections) {
            if (existing.name != name)
                continue;
            Error err(start, "table '[" + name + "]' is defined more than once");
            err.at(end);
            err.label(existing.pos, existing.end, "first defined here");
            throw err;
        }
        sections.push_back(TomlSection{name, start, end});
        section_ = name;
    }

    void parse_assignment(std::vector<TomlEntry>& entries) {
        Pos key_start = here();
        std::string key = parse_key_path();
        Pos key_end = here();
        skip_ws();
        if (eof() || peek() != '=')
            fail(here(), "expected '=' after key '" + key + "'");
        take();
        skip_ws();
        TomlValue value = parse_value();
        for (auto& existing : entries) {
            if (existing.section != section_ || existing.key != key)
                continue;
            Error err(key_start, "key '" + key + "' is defined more than once");
            err.at(key_end);
            err.label(existing.key_pos, existing.key_end, "first defined here");
            throw err;
        }
        entries.push_back(TomlEntry{section_, key, key_start, key_end, std::move(value)});
    }

    TomlValue parse_value() {
        Pos start = here();
        if (eof())
            fail(start, "expected a value");
        char c = peek();
        TomlValue value;
        if (c == '"') {
            value.kind = TomlValue::Kind::String;
            value.str =
                (peek(1) == '"' && peek(2) == '"') ? parse_multiline_basic() : parse_basic_string();
        } else if (c == '\'') {
            value.kind = TomlValue::Kind::String;
            value.str = (peek(1) == '\'' && peek(2) == '\'') ? parse_multiline_literal()
                                                             : parse_literal_string();
        } else if (c == '[') {
            value = parse_array();
        } else if (c == '{') {
            value = parse_inline_table();
        } else {
            value = parse_scalar();
        }
        value.pos = start;
        value.end = here();
        return value;
    }

    unsigned long read_hex(int count, const Pos& at) {
        unsigned long value = 0;
        for (int i = 0; i < count; i++) {
            if (eof() || !std::isxdigit(static_cast<unsigned char>(peek())))
                fail(at, "invalid unicode escape sequence");
            char c = take();
            unsigned long digit = 0;
            if (c >= '0' && c <= '9')
                digit = static_cast<unsigned long>(c - '0');
            else if (c >= 'a' && c <= 'f')
                digit = static_cast<unsigned long>(c - 'a' + 10);
            else
                digit = static_cast<unsigned long>(c - 'A' + 10);
            value = value * 16 + digit;
        }
        return value;
    }

    void append_unicode(std::string& out, unsigned long code) {
        if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            fail(here(), "invalid unicode code point");
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    void parse_escape(std::string& out) {
        Pos escape = here();
        char e = take();
        switch (e) {
        case 'b':
            out += '\b';
            break;
        case 't':
            out += '\t';
            break;
        case 'n':
            out += '\n';
            break;
        case 'f':
            out += '\f';
            break;
        case 'r':
            out += '\r';
            break;
        case '"':
            out += '"';
            break;
        case '\\':
            out += '\\';
            break;
        case 'u':
            append_unicode(out, read_hex(4, escape));
            break;
        case 'U':
            append_unicode(out, read_hex(8, escape));
            break;
        default:
            fail(escape, "invalid escape sequence '\\" + std::string(1, e) + "'");
        }
    }

    std::string parse_basic_string() {
        Pos start = here();
        take();
        std::string out;
        while (!eof()) {
            char c = take();
            if (c == '"')
                return out;
            if (c == '\n' || c == '\r')
                break;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (eof())
                break;
            parse_escape(out);
        }
        fail(start, "unterminated string");
    }

    std::string parse_literal_string() {
        Pos start = here();
        take();
        std::string out;
        while (!eof()) {
            char c = take();
            if (c == '\'')
                return out;
            if (c == '\n' || c == '\r')
                break;
            out += c;
        }
        fail(start, "unterminated string");
    }

    std::string parse_multiline_basic() {
        Pos start = here();
        take();
        take();
        take();
        if (!eof() && peek() == '\r')
            take();
        if (!eof() && peek() == '\n')
            take();
        std::string out;
        while (!eof()) {
            if (peek() == '"' && peek(1) == '"' && peek(2) == '"') {
                take();
                take();
                take();
                return out;
            }
            char c = take();
            if (c != '\\') {
                out += c;
                continue;
            }
            if (!eof() && (peek() == '\n' || peek() == '\r')) {
                while (!eof() &&
                       (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n'))
                    take();
                continue;
            }
            if (eof())
                break;
            parse_escape(out);
        }
        fail(start, "unterminated multi-line string");
    }

    std::string parse_multiline_literal() {
        Pos start = here();
        take();
        take();
        take();
        if (!eof() && peek() == '\r')
            take();
        if (!eof() && peek() == '\n')
            take();
        std::string out;
        while (!eof()) {
            if (peek() == '\'' && peek(1) == '\'' && peek(2) == '\'') {
                take();
                take();
                take();
                return out;
            }
            out += take();
        }
        fail(start, "unterminated multi-line string");
    }

    TomlValue parse_scalar() {
        Pos start = here();
        std::string token;
        while (!eof()) {
            char c = peek();
            if (std::isspace(static_cast<unsigned char>(c)) || c == ',' || c == ']' || c == '}' ||
                c == '#')
                break;
            token += take();
        }
        if (token.empty())
            fail(start, "expected a value");

        TomlValue value;
        if (token == "true" || token == "false") {
            value.kind = TomlValue::Kind::Bool;
            value.bval = token == "true";
            return value;
        }
        if (parse_integer_literal(token, value.ival)) {
            value.kind = TomlValue::Kind::Integer;
            return value;
        }
        if (parse_float_literal(token, value.fval)) {
            value.kind = TomlValue::Kind::Float;
            return value;
        }

        Error err(start, "invalid value '" + token + "'");
        err.at(here());
        if (token.find_first_not_of("+-._0123456789") == std::string::npos)
            err.hint("numbers must be valid TOML integers or floats");
        else
            err.hint("string values must be written in quotes, e.g. \"" + token + "\"");
        throw err;
    }

    TomlValue parse_array() {
        TomlValue value;
        value.kind = TomlValue::Kind::Array;
        value.pos = here();
        take();
        while (true) {
            skip_array_ws();
            if (eof())
                fail(value.pos, "unterminated array");
            if (peek() == ']') {
                take();
                return value;
            }
            value.items.push_back(parse_value());
            skip_array_ws();
            if (eof())
                fail(value.pos, "unterminated array");
            if (peek() == ',') {
                take();
                continue;
            }
            if (peek() == ']') {
                take();
                return value;
            }
            fail(here(), "expected ',' or ']' in array");
        }
    }

    TomlValue parse_inline_table() {
        TomlValue value;
        value.kind = TomlValue::Kind::Table;
        value.pos = here();
        take();
        skip_ws();
        if (!eof() && peek() == '}') {
            take();
            return value;
        }
        while (true) {
            skip_ws();
            if (eof())
                fail(value.pos, "unterminated inline table");
            if (peek() == '\n' || peek() == '\r')
                fail(here(), "inline tables must stay on one line");
            Pos key_pos = here();
            std::string key = parse_key_path();
            Pos key_end = here();
            skip_ws();
            if (eof() || peek() != '=')
                fail(here(), "expected '=' after key '" + key + "'");
            take();
            skip_ws();
            TomlValue field_value = parse_value();
            for (auto& field : value.fields) {
                if (field.key != key)
                    continue;
                Error err(key_pos, "key '" + key + "' is defined more than once");
                err.at(key_end);
                err.label(field.key_pos, field.key_end, "first defined here");
                throw err;
            }
            value.fields.push_back(TomlField{key, key_pos, key_end, std::move(field_value)});
            skip_ws();
            if (eof())
                fail(value.pos, "unterminated inline table");
            if (peek() == ',') {
                take();
                skip_ws();
                if (!eof() && peek() == '}')
                    fail(here(), "trailing comma in inline table");
                continue;
            }
            if (peek() == '}') {
                take();
                return value;
            }
            fail(here(), "expected ',' or '}' in inline table");
        }
    }
};

std::string expect_string_value(const TomlValue& value, const std::string& name) {
    if (value.kind != TomlValue::Kind::String) {
        Error err(value.pos,
                  "expected a string for '" + name + "', found " + toml_type_name(value.kind));
        err.at(value.end);
        throw err;
    }
    return value.str;
}

bool expect_bool_value(const TomlValue& value, const std::string& name) {
    if (value.kind != TomlValue::Kind::Bool) {
        Error err(value.pos,
                  "expected true or false for '" + name + "', found " + toml_type_name(value.kind));
        err.at(value.end);
        throw err;
    }
    return value.bval;
}

std::string expect_non_empty_string(const TomlValue& value, const std::string& name) {
    std::string text = expect_string_value(value, name);
    if (text.empty()) {
        Error err(value.pos, "'" + name + "' cannot be empty");
        err.at(value.end);
        throw err;
    }
    return text;
}

std::vector<std::string> expect_string_array(const TomlEntry& entry) {
    if (entry.value.kind != TomlValue::Kind::Array) {
        Error err(entry.value.pos, "expected an array of strings for '" + entry.key + "', found " +
                                       toml_type_name(entry.value.kind));
        err.at(entry.value.end);
        throw err;
    }
    std::vector<std::string> out;
    for (auto& item : entry.value.items) {
        if (item.kind != TomlValue::Kind::String) {
            Error err(item.pos, "expected a string, found " + toml_type_name(item.kind));
            err.at(item.end);
            err.note("every element of '" + entry.key + "' must be a string");
            throw err;
        }
        out.push_back(item.str);
    }
    return out;
}

size_t edit_distance(const std::string& a, const std::string& b) {
    std::vector<size_t> previous(b.size() + 1);
    std::vector<size_t> current(b.size() + 1);
    for (size_t j = 0; j <= b.size(); j++)
        previous[j] = j;
    for (size_t i = 1; i <= a.size(); i++) {
        current[0] = i;
        for (size_t j = 1; j <= b.size(); j++) {
            size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            current[j] = std::min({previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost});
        }
        previous.swap(current);
    }
    return previous[b.size()];
}

std::string suggest(const std::string& name, std::initializer_list<const char*> options) {
    std::string best;
    size_t best_distance = std::string::npos;
    for (const char* option : options) {
        size_t distance = edit_distance(name, option);
        if (distance < best_distance) {
            best_distance = distance;
            best = option;
        }
    }
    size_t limit = name.size() < 4 ? 1 : (name.size() < 10 ? 2 : 3);
    return best_distance <= limit ? best : std::string();
}

std::string table_for_key(const std::string& key) {
    static const char* package_keys[] = {"name", "version", "haze", "license", "entry"};
    static const char* build_keys[] = {"target",  "cc",   "runtime",  "release",
                                       "dynamic", "libs", "lib-dirs", "cc-flags"};
    for (const char* candidate : package_keys)
        if (key == candidate)
            return "package";
    for (const char* candidate : build_keys)
        if (key == candidate)
            return "build";
    return {};
}

[[noreturn]] void unknown_key(const TomlEntry& entry, std::initializer_list<const char*> allowed) {
    Error err(entry.key_pos, "unknown key '" + entry.key + "' in [" + entry.section + "]");
    err.at(entry.key_end);
    std::string near = suggest(entry.key, allowed);
    if (!near.empty())
        err.hint("did you mean '" + near + "'?");
    std::string list;
    for (const char* name : allowed) {
        if (!list.empty())
            list += ", ";
        list += name;
    }
    err.note("valid keys in [" + entry.section + "] are: " + list);
    throw err;
}

bool valid_dependency_name(const std::string& name) {
    if (name.empty() || name == "." || name == "..")
        return false;
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.')
            return false;
    }
    return true;
}

void parse_package_entry(Manifest& manifest, const TomlEntry& entry) {
    if (entry.key == "name") {
        manifest.name = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "version") {
        manifest.version = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "haze") {
        manifest.haze = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "license") {
        manifest.license = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "entry") {
        manifest.entry = expect_non_empty_string(entry.value, entry.key);
        manifest.entry_pos = entry.value.pos;
        manifest.entry_end = entry.value.end;
        bool drive_letter = manifest.entry.size() >= 2 &&
                            std::isalpha(static_cast<unsigned char>(manifest.entry[0])) &&
                            manifest.entry[1] == ':';
        if (fs::path(manifest.entry).is_absolute() || drive_letter) {
            Error err(entry.value.pos, "entry point must be relative to the project root");
            err.at(entry.value.end);
            err.hint("write entry = \"src/main.hz\" instead of an absolute path");
            throw err;
        }
        if (lower(fs::path(manifest.entry).extension().string()) != ".hz") {
            Error err(entry.value.pos, "entry point must be a .hz file");
            err.at(entry.value.end);
            err.hint("write entry = \"" + manifest.entry + ".hz\"");
            throw err;
        }
    } else {
        unknown_key(entry, {"name", "version", "haze", "license", "entry"});
    }
}

void parse_build_entry(Manifest& manifest, const TomlEntry& entry) {
    BuildConfig& build = manifest.build;
    if (entry.key == "target") {
        std::string target = expect_string_value(entry.value, entry.key);
        std::string canonical = canonical_target(target);
        if (!qbe_target_supported(canonical.c_str())) {
            Error err(entry.value.pos, "unknown target '" + target + "'");
            err.at(entry.value.end);
            err.note(std::string("supported targets: ") + qbe_target_list());
            throw err;
        }
        build.target = target;
    } else if (entry.key == "cc") {
        build.cc = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "runtime") {
        build.runtime = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "automation") {
        build.automation = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.key == "release") {
        build.release = expect_bool_value(entry.value, entry.key);
    } else if (entry.key == "dynamic") {
        build.dynamic = expect_bool_value(entry.value, entry.key);
    } else if (entry.key == "libs") {
        build.libs = expect_string_array(entry);
    } else if (entry.key == "lib-dirs") {
        build.lib_dirs = expect_string_array(entry);
    } else if (entry.key == "cc-flags") {
        build.cc_flags = expect_string_array(entry);
    } else {
        unknown_key(entry, {"target", "cc", "runtime", "automation", "release", "dynamic", "libs",
                            "lib-dirs", "cc-flags"});
    }
}

void parse_dependency_entry(Manifest& manifest, const TomlEntry& entry) {
    if (!valid_dependency_name(entry.key)) {
        Error err(entry.key_pos, "invalid dependency name '" + entry.key + "'");
        err.at(entry.key_end);
        err.hint("dependency names may use letters, digits, '_', '-', and '.'");
        throw err;
    }

    ManifestDependency dep;
    dep.name = entry.key;
    Pos vcs_pos = entry.value.pos;
    Pos vcs_end = entry.value.end;

    if (entry.value.kind == TomlValue::Kind::String) {
        dep.url = expect_non_empty_string(entry.value, entry.key);
    } else if (entry.value.kind == TomlValue::Kind::Table) {
        for (auto& field : entry.value.fields) {
            if (field.key == "vcs") {
                dep.vcs = expect_non_empty_string(field.value, field.key);
                vcs_pos = field.value.pos;
                vcs_end = field.value.end;
            } else if (field.key == "url") {
                dep.url = expect_non_empty_string(field.value, field.key);
            } else if (field.key == "rev") {
                dep.rev = expect_string_value(field.value, field.key);
            } else {
                Error err(field.key_pos, "unknown field '" + field.key + "'");
                err.at(field.key_end);
                std::string near = suggest(field.key, {"vcs", "url", "rev"});
                if (!near.empty())
                    err.hint("did you mean '" + near + "'?");
                err.note("a dependency table accepts: vcs, url, rev");
                throw err;
            }
        }
        if (dep.url.empty()) {
            Error err(entry.value.pos, "dependency '" + entry.key + "' is missing 'url'");
            err.at(entry.value.end);
            err.hint("write " + entry.key +
                     " = { vcs = \"git\", url = \"https://example.com/repo.git\" }");
            throw err;
        }
    } else {
        Error err(entry.value.pos,
                  "dependency '" + entry.key + "' must be a URL string or an inline table");
        err.at(entry.value.end);
        err.hint("write " + entry.key + " = \"https://example.com/repo.git\"");
        throw err;
    }

    if (dep.vcs.empty()) {
        dep.vcs = infer_vcs(dep.url);
    } else {
        dep.vcs = lower(dep.vcs);
        if (dep.vcs != "git" && dep.vcs != "vn" && dep.vcs != "svn") {
            Error err(vcs_pos, "unknown vcs '" + dep.vcs + "'");
            err.at(vcs_end);
            err.note("supported version control systems: git, vn, svn");
            throw err;
        }
    }
    manifest.dependencies.push_back(std::move(dep));
}

Manifest parse_manifest(const std::string& text, const std::string& path) {
    std::vector<TomlEntry> entries;
    std::vector<TomlSection> sections;
    TomlParser(text).parse(entries, sections);

    Manifest manifest;
    manifest.path = path;
    manifest.source = text;

    for (auto& section : sections) {
        if (section.name == "package" || section.name == "build" || section.name == "dependencies")
            continue;
        Error err(section.pos, "unknown table '[" + section.name + "]'");
        err.at(section.end);
        std::string near = suggest(section.name, {"package", "build", "dependencies"});
        if (!near.empty())
            err.hint("did you mean '[" + near + "]'?");
        err.note("valid tables are [package], [build], and [dependencies]");
        throw err;
    }

    bool has_package = false;
    Pos package_pos{1, 1};
    for (auto& section : sections) {
        if (section.name == "package") {
            has_package = true;
            package_pos = section.pos;
        }
    }

    for (auto& entry : entries) {
        if (entry.section.empty()) {
            Error err(entry.key_pos, "key '" + entry.key + "' must be inside a table");
            err.at(entry.key_end);
            size_t dot = entry.key.find('.');
            if (dot != std::string::npos) {
                std::string table = entry.key.substr(0, dot);
                if (table == "package" || table == "build" || table == "dependencies")
                    err.hint("dotted keys are not supported; write [" + table + "] and put '" +
                             entry.key.substr(dot + 1) + "' under it");
            }
            std::string where = table_for_key(entry.key);
            if (!where.empty())
                err.hint("move '" + entry.key + " = ...' into [" + where + "]");
            throw err;
        }
        if (entry.section == "package")
            parse_package_entry(manifest, entry);
        else if (entry.section == "build")
            parse_build_entry(manifest, entry);
        else
            parse_dependency_entry(manifest, entry);
    }

    if (has_package && manifest.name.empty()) {
        Error err(package_pos, "missing required key 'name' in [package]");
        err.hint("add name = \"my_project\" under [package]");
        throw err;
    }

    return manifest;
}

LockFile parse_lock(const std::string& text) {
    LockFile lock;
    Dependency current;
    bool in_package = false;
    auto flush = [&]() {
        if (in_package && !current.name.empty() && !current.url.empty())
            lock.packages.push_back(current);
        current = Dependency{};
    };
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        std::string line = trim(strip_comment(raw));
        if (line.empty())
            continue;
        if (line == "[[package]]") {
            flush();
            in_package = true;
            continue;
        }
        if (line.front() == '[') {
            flush();
            in_package = false;
            continue;
        }
        if (!in_package)
            continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        std::string parsed;
        if (!value.empty() && value.front() == '"') {
            size_t i = 0;
            parsed = parse_quoted(value, i);
        } else {
            parsed = value;
        }
        if (key == "name")
            current.name = parsed;
        else if (key == "vcs")
            current.vcs = parsed;
        else if (key == "url")
            current.url = parsed;
        else if (key == "rev")
            current.rev = parsed;
    }
    flush();
    return lock;
}

std::string render_lock(const std::vector<Dependency>& deps) {
    std::ostringstream out;
    out << "# This file is generated by haze. Do not edit it by hand.\n";
    out << "version = 1\n";
    for (auto& dep : deps) {
        out << "\n[[package]]\n";
        out << "name = " << quote_string(dep.name) << "\n";
        out << "vcs = " << quote_string(dep.vcs) << "\n";
        out << "url = " << quote_string(dep.url) << "\n";
        out << "rev = " << quote_string(dep.rev) << "\n";
    }
    return out.str();
}

std::string render_dependency(const Dependency& dep) {
    return dep.name + " = { vcs = " + quote_string(dep.vcs) + ", url = " + quote_string(dep.url) +
           " }";
}

std::string add_dependency_to_manifest(const std::string& text, const Dependency& dep) {
    std::istringstream in(text);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line))
        lines.push_back(line);

    size_t deps_header = lines.size();
    for (size_t i = 0; i < lines.size(); i++) {
        if (trim(strip_comment(lines[i])) == "[dependencies]") {
            deps_header = i;
            break;
        }
    }

    if (deps_header == lines.size()) {
        while (!lines.empty() && trim(lines.back()).empty())
            lines.pop_back();
        lines.push_back("");
        lines.push_back("[dependencies]");
        lines.push_back(render_dependency(dep));
    } else {
        size_t section_end = lines.size();
        for (size_t i = deps_header + 1; i < lines.size(); i++) {
            std::string t = trim(strip_comment(lines[i]));
            if (!t.empty() && t.front() == '[') {
                section_end = i;
                break;
            }
        }
        bool replaced = false;
        for (size_t i = deps_header + 1; i < section_end; i++) {
            std::string t = trim(strip_comment(lines[i]));
            size_t eq = t.find('=');
            if (eq == std::string::npos)
                continue;
            if (trim(t.substr(0, eq)) == dep.name) {
                lines[i] = render_dependency(dep);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            size_t insert_at = deps_header + 1;
            for (size_t i = deps_header + 1; i < section_end; i++) {
                if (!trim(strip_comment(lines[i])).empty())
                    insert_at = i + 1;
            }
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at),
                         render_dependency(dep));
        }
    }

    std::ostringstream out;
    for (size_t i = 0; i < lines.size(); i++) {
        out << lines[i];
        if (i + 1 < lines.size())
            out << '\n';
    }
    if (!lines.empty())
        out << '\n';
    return out.str();
}

std::string remove_dependency_from_manifest(const std::string& text, const std::string& name) {
    std::istringstream in(text);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line))
        lines.push_back(line);

    bool in_deps = false;
    std::vector<std::string> kept;
    for (auto& current : lines) {
        std::string t = trim(strip_comment(current));
        if (!t.empty() && t.front() == '[') {
            in_deps = t == "[dependencies]";
            kept.push_back(current);
            continue;
        }
        if (in_deps) {
            size_t eq = t.find('=');
            if (eq != std::string::npos && trim(t.substr(0, eq)) == name)
                continue;
        }
        kept.push_back(current);
    }

    std::ostringstream out;
    for (size_t i = 0; i < kept.size(); i++) {
        out << kept[i];
        if (i + 1 < kept.size())
            out << '\n';
    }
    if (!kept.empty())
        out << '\n';
    return out.str();
}

fs::path find_project_root(const fs::path& start) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::absolute(start, ec), ec);
    if (ec)
        p = fs::absolute(start);
    if (!fs::is_directory(p, ec))
        p = p.parent_path();
    for (;;) {
        if (fs::is_regular_file(p / "haze.toml", ec))
            return p;
        if (p == p.parent_path())
            break;
        p = p.parent_path();
    }
    return {};
}

fs::path require_project_root(const fs::path& start = {}) {
    fs::path root = find_project_root(start.empty() ? fs::current_path() : start);
    if (root.empty())
        throw std::runtime_error("no haze.toml found; run 'haze init' first");
    return root;
}

void write_manifest(const fs::path& root, const Manifest& manifest) {
    std::ostringstream out;
    out << "[package]\n";
    out << "name = " << quote_string(manifest.name) << "\n";
    out << "version = " << quote_string(manifest.version) << "\n";
    out << "haze = " << quote_string(manifest.haze) << "\n";
    out << "license = " << quote_string(manifest.license) << "\n";
    if (!manifest.entry.empty())
        out << "entry = " << quote_string(manifest.entry) << "\n";
    out << "\n[build]\n";
    out << "# target = \"amd64_sysv\"\n";
    out << "# release = true\n";
    out << "# libs = [\"m\"]\n";
    out << "# lib-dirs = [\"vendor/lib\"]\n";
    out << "# cc-flags = []\n";
    out << "\n[dependencies]\n";
    for (auto& dep : manifest.dependencies)
        out << render_dependency(dep) << "\n";
    write_file(root / "haze.toml", out.str());
}

void write_lock(const fs::path& root, const std::vector<Dependency>& deps) {
    write_file(root / "haze.lock", render_lock(deps));
}

std::vector<Dependency> lock_for_manifest(const fs::path& root, const Manifest& manifest,
                                          const std::map<std::string, Dependency>& revisions) {
    std::vector<Dependency> deps;
    for (auto& source : manifest.dependencies) {
        Dependency dep = source;
        auto it = revisions.find(dep.name);
        if (it != revisions.end())
            dep.rev = it->second.rev;
        deps.push_back(std::move(dep));
    }
    return deps;
}

std::map<std::string, Dependency> read_lock_map(const fs::path& root) {
    std::map<std::string, Dependency> out;
    if (!fs::is_regular_file(root / "haze.lock"))
        return out;
    LockFile lock = parse_lock(read_file(root / "haze.lock"));
    for (auto& dep : lock.packages)
        out[dep.name] = dep;
    return out;
}

std::string current_revision(const Dependency& dep, const fs::path& dir) {
    if (dep.vcs == "git") {
        std::string rev = run_capture({"git", "-C", dir.string(), "rev-parse", "HEAD"});
        if (rev.empty())
            throw std::runtime_error("cannot determine git revision for '" + dep.name + "'");
        return rev;
    }
    if (dep.vcs == "vn") {
        std::string rev = run_capture({"vn", "hash"}, dir);
        if (rev.empty())
            throw std::runtime_error("cannot determine veins revision for '" + dep.name + "'");
        return rev;
    }
    if (dep.vcs == "svn") {
        std::string rev = run_capture({"svn", "info", "--show-item", "revision", dir.string()});
        if (rev.empty()) {
            std::string info = run_capture({"svn", "info", dir.string()});
            std::istringstream in(info);
            std::string line;
            while (std::getline(in, line)) {
                auto at = line.find("Revision:");
                if (at != std::string::npos) {
                    rev = trim(line.substr(at + 9));
                    break;
                }
            }
        }
        if (rev.empty())
            throw std::runtime_error("cannot determine svn revision for '" + dep.name + "'");
        return rev;
    }
    throw std::runtime_error("unsupported vcs '" + dep.vcs + "' for '" + dep.name + "'");
}

void clone_dependency(const fs::path& root, const Dependency& dep) {
    fs::path dest = root / "lib" / dep.name;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        if (fs::is_directory(dest, ec))
            return;
        throw std::runtime_error("dependency path exists and is not a directory: " + dest.string());
    }
    fs::create_directories(root / "lib", ec);

    int rc = 1;
    if (dep.vcs == "git") {
        if (!command_exists("git"))
            throw std::runtime_error("git is required to add '" + dep.name + "'");
        std::printf("haze: cloning %s (git) into %s\n", dep.url.c_str(), dest.string().c_str());
        rc = run_tool({"git", "clone", dep.url, dest.string()});
    } else if (dep.vcs == "vn") {
        if (!command_exists("vn"))
            throw std::runtime_error("vn is required to add '" + dep.name + "'");
        std::printf("haze: cloning %s (veins) into %s\n", dep.url.c_str(), dest.string().c_str());
        rc = run_tool({"vn", "clone", dep.url, dest.string()});
    } else if (dep.vcs == "svn") {
        if (!command_exists("svn"))
            throw std::runtime_error("svn is required to add '" + dep.name + "'");
        std::printf("haze: checking out %s (svn) into %s\n", dep.url.c_str(),
                    dest.string().c_str());
        rc = run_tool({"svn", "checkout", dep.url, dest.string()});
    } else {
        throw std::runtime_error("unsupported vcs '" + dep.vcs + "'");
    }
    if (rc != 0)
        throw std::runtime_error("failed to fetch dependency '" + dep.name + "'");
}

void checkout_revision(const fs::path& root, const Dependency& dep, const std::string& rev,
                       bool fetch) {
    if (rev.empty())
        return;
    fs::path dir = root / "lib" / dep.name;
    if (!fs::is_directory(dir))
        return;
    if (dep.vcs == "git") {
        if (fetch)
            run_tool({"git", "-C", dir.string(), "fetch", "--all", "--tags"});
        if (run_tool({"git", "-C", dir.string(), "checkout", "--detach", rev}) != 0)
            throw std::runtime_error("cannot check out " + rev + " for '" + dep.name + "'");
    } else if (dep.vcs == "vn") {
        if (fetch)
            run_tool({"vn", "fetch"}, dir);
        if (run_tool({"vn", "co", rev}, dir) != 0)
            throw std::runtime_error("cannot check out " + rev + " for '" + dep.name + "'");
    } else if (dep.vcs == "svn") {
        if (run_tool({"svn", "update", "-r", rev, dir.string()}) != 0)
            throw std::runtime_error("cannot update to revision " + rev + " for '" + dep.name +
                                     "'");
    }
}

void update_dependency(const fs::path& root, const Dependency& dep) {
    fs::path dir = root / "lib" / dep.name;
    clone_dependency(root, dep);
    int rc = 0;
    if (dep.vcs == "git")
        rc = run_tool({"git", "-C", dir.string(), "pull", "--ff-only"});
    else if (dep.vcs == "vn")
        rc = run_tool({"vn", "pull"}, dir);
    else if (dep.vcs == "svn")
        rc = run_tool({"svn", "update", dir.string()});
    else
        throw std::runtime_error("unsupported vcs '" + dep.vcs + "'");
    if (rc != 0)
        throw std::runtime_error("failed to update dependency '" + dep.name + "'");
}

std::string vcs_command(const std::string& vcs) {
    if (vcs == "git")
        return "git";
    if (vcs == "vn")
        return "vn";
    if (vcs == "svn")
        return "svn";
    return {};
}

} // namespace

std::string find_manifest_root(const std::string& start) {
    fs::path root = find_project_root(fs::path(start));
    return root.empty() ? std::string() : root.string();
}

bool load_manifest(const std::string& root, Manifest& manifest) {
    fs::path path = fs::path(root) / "haze.toml";
    std::string text;
    try {
        text = read_file(path);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "haze: %s\n", e.what());
        return false;
    }
    try {
        manifest = parse_manifest(text, path.string());
        return true;
    } catch (const Error& e) {
        std::fputs(format_source_error(path.string(), text, e, color_enabled(stderr)).c_str(),
                   stderr);
        return false;
    }
}

int project_init(const std::string& name) {
    std::error_code ec;
    fs::path target = name.empty() ? fs::current_path() : fs::path(name);
    fs::path root = name.empty() ? target : fs::absolute(target, ec);
    if (!name.empty()) {
        if (fs::exists(root, ec) && !fs::is_directory(root, ec))
            throw std::runtime_error("'" + name + "' already exists and is not a directory");
        fs::create_directories(root, ec);
    }
    if (fs::is_regular_file(root / "haze.toml", ec))
        throw std::runtime_error("a haze project already exists at " + root.string());

    fs::create_directories(root / "src", ec);
    std::string pkg = sanitize_package_name(root.filename().string());
    if (pkg == "haze_project" && !name.empty())
        pkg = sanitize_package_name(name);

    Manifest manifest;
    manifest.name = pkg;
    manifest.version = "0.1.0";
    manifest.haze = HAZE_VERSION;
    manifest.license = "GPL-3.0-only";
    manifest.entry = "src/main.hz";
    write_manifest(root, manifest);

    std::ostringstream main;
    main << "fn main() {\n";
    main << "    print(\"Hello from " << pkg << "!\")\n";
    main << "}\n";
    write_file(root / "src" / "main.hz", main.str());

    std::printf("haze: created project '%s' in %s\n", pkg.c_str(), root.string().c_str());
    return 0;
}

int project_add(const std::string& url, const std::string& vcs_name, const std::string& name) {
    if (url.empty())
        throw std::runtime_error("haze add expects a repository URL");
    fs::path root = require_project_root();
    Manifest manifest;
    if (!load_manifest(root.string(), manifest))
        return 1;
    Dependency dep;
    dep.name = name.empty() ? dependency_name(url) : sanitize_package_name(name);
    dep.vcs = vcs_name.empty() ? infer_vcs(url) : lower(vcs_name);
    dep.url = url;
    if (vcs_command(dep.vcs).empty())
        throw std::runtime_error("unknown vcs '" + dep.vcs + "' (expected git, vn, or svn)");

    if (fs::exists(root / "lib" / dep.name))
        throw std::runtime_error("dependency '" + dep.name + "' already exists in ./lib");

    clone_dependency(root, dep);
    dep.rev = current_revision(dep, root / "lib" / dep.name);

    bool replaced = false;
    for (auto& existing : manifest.dependencies) {
        if (existing.name == dep.name) {
            existing = dep;
            replaced = true;
        }
    }
    if (!replaced)
        manifest.dependencies.push_back(dep);

    std::string updated = add_dependency_to_manifest(read_file(root / "haze.toml"), dep);
    write_file(root / "haze.toml", updated);

    auto revisions = read_lock_map(root);
    revisions[dep.name] = dep;
    write_lock(root, lock_for_manifest(root, manifest, revisions));

    std::printf("haze: added %s (%s) at %s\n", dep.name.c_str(), dep.vcs.c_str(), dep.rev.c_str());
    return 0;
}

int project_remove(const std::string& name) {
    if (name.empty())
        throw std::runtime_error("haze remove expects a dependency name");
    fs::path root = require_project_root();
    Manifest manifest;
    if (!load_manifest(root.string(), manifest))
        return 1;
    bool found = false;
    std::vector<Dependency> kept;
    for (auto& dep : manifest.dependencies) {
        if (dep.name == name) {
            found = true;
            continue;
        }
        kept.push_back(dep);
    }
    if (!found)
        throw std::runtime_error("dependency '" + name + "' is not in haze.toml");

    manifest.dependencies = kept;
    write_file(root / "haze.toml",
               remove_dependency_from_manifest(read_file(root / "haze.toml"), name));

    auto revisions = read_lock_map(root);
    revisions.erase(name);
    write_lock(root, lock_for_manifest(root, manifest, revisions));

    std::error_code ec;
    fs::remove_all(root / "lib" / name, ec);
    std::printf("haze: removed dependency '%s'\n", name.c_str());
    return 0;
}

int project_restore(const std::string& name) {
    fs::path root = require_project_root();
    if (!fs::is_regular_file(root / "haze.lock")) {
        std::printf("haze: no haze.lock; resolving dependencies from haze.toml\n");
        return project_upgrade(name);
    }
    LockFile lock = parse_lock(read_file(root / "haze.lock"));
    if (lock.packages.empty()) {
        std::printf("haze: haze.lock contains no dependencies\n");
        return 0;
    }
    bool matched = false;
    for (auto& dep : lock.packages) {
        if (!name.empty() && dep.name != name)
            continue;
        matched = true;
        bool present = fs::is_directory(root / "lib" / dep.name);
        if (!present)
            clone_dependency(root, dep);
        checkout_revision(root, dep, dep.rev, true);
        std::printf("haze: restored %s at %s\n", dep.name.c_str(), dep.rev.c_str());
    }
    if (!name.empty() && !matched)
        throw std::runtime_error("dependency '" + name + "' is not in haze.lock");
    return 0;
}

int project_upgrade(const std::string& name) {
    fs::path root = require_project_root();
    Manifest manifest;
    if (!load_manifest(root.string(), manifest))
        return 1;
    if (manifest.dependencies.empty()) {
        std::printf("haze: no dependencies to upgrade\n");
        return 0;
    }
    auto revisions = read_lock_map(root);
    bool matched = name.empty();
    for (auto& base : manifest.dependencies) {
        if (!name.empty() && base.name != name)
            continue;
        matched = true;
        Dependency dep = base;
        auto existing = revisions.find(dep.name);
        if (existing != revisions.end()) {
            if (!dep.vcs.empty() && !existing->second.vcs.empty())
                dep.vcs = existing->second.vcs;
            if (dep.url.empty())
                dep.url = existing->second.url;
        }
        update_dependency(root, dep);
        dep.rev = current_revision(dep, root / "lib" / dep.name);
        revisions[dep.name] = dep;
        std::printf("haze: upgraded %s to %s\n", dep.name.c_str(), dep.rev.c_str());
    }
    if (!matched)
        throw std::runtime_error("dependency '" + name + "' is not in haze.toml");
    write_lock(root, lock_for_manifest(root, manifest, revisions));
    return 0;
}

std::string infer_vcs_name(const std::string& url) {
    return infer_vcs(url);
}

std::string repository_name(const std::string& url) {
    return dependency_name(url);
}

} // namespace haze
