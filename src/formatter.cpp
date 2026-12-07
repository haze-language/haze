#include "haze.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace haze {

namespace {

struct FmtToken {
    enum class Kind { Word, Number, String, Comment, Op, Punct, Raw };
    Kind kind = Kind::Punct;
    std::string text;
};

struct FmtLine {
    std::vector<FmtToken> tokens;
    bool raw = false;
    bool removed = false;
    int orig_col = 0;
    size_t align_pad_after = static_cast<size_t>(-1);
    size_t align_pad_before = static_cast<size_t>(-1);
    size_t align_pad = 0;
    size_t align_pad_before_width = 0;
};

bool is_wordlike(const FmtToken& t) {
    return t.kind == FmtToken::Kind::Word || t.kind == FmtToken::Kind::Number ||
           t.kind == FmtToken::Kind::String;
}

bool is_operator(const std::string& s) {
    static const std::vector<std::string> ops = {"=>", "==", "!=", "<=", ">=", "&&", "||", "<<",
                                                 ">>", "=",  "+=", "-=", "*=", "/=", "%=", "+",
                                                 "-",  "*",  "/",  "%",  "<",  ">",  "&",  "|",
                                                 "^",  "~",  "!",  "..", "++", "--"};
    for (auto& op : ops)
        if (s == op)
            return true;
    return false;
}

bool is_control_keyword(const std::string& s) {
    return s == "if" || s == "else" || s == "for" || s == "while" || s == "match" ||
           s == "return" || s == "extern";
}

std::string rstrip(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
    return s;
}

std::string lstrip(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        i++;
    return s.substr(i);
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

std::vector<std::string> split_lines(const std::string& src) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : src) {
        if (c == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    lines.push_back(cur);
    return lines;
}

std::vector<FmtToken> tokenize_line(const std::string& line, bool& multiline_string) {
    std::vector<FmtToken> out;
    size_t i = 0;
    while (i < line.size()) {
        char c = line[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if (c == '\\' && i + 1 < line.size() && line[i + 1] == '\\') {
            out.push_back(FmtToken{FmtToken::Kind::String, line.substr(i)});
            multiline_string = true;
            break;
        }
        if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
            out.push_back(FmtToken{FmtToken::Kind::Comment, line.substr(i)});
            break;
        }
        if (c == '$' && i + 1 < line.size() && line[i + 1] == '"') {
            size_t start = i;
            i += 2;
            int depth = 0;
            bool in_string = false;
            while (i < line.size()) {
                char ch = line[i];
                if (depth == 0) {
                    if (ch == '"') {
                        i++;
                        break;
                    }
                    if (ch == '\\' && i + 1 < line.size()) {
                        i += 2;
                        continue;
                    }
                    if (ch == '{' && i + 1 < line.size() && line[i + 1] == '{') {
                        i += 2;
                        continue;
                    }
                    if (ch == '{')
                        depth = 1;
                    i++;
                    continue;
                }
                if (in_string) {
                    if (ch == '\\' && i + 1 < line.size()) {
                        i += 2;
                        continue;
                    }
                    if (ch == '"')
                        in_string = false;
                    i++;
                    continue;
                }
                if (ch == '"') {
                    in_string = true;
                    i++;
                    continue;
                }
                if (ch == '{')
                    depth++;
                else if (ch == '}')
                    depth--;
                i++;
            }
            out.push_back(FmtToken{FmtToken::Kind::String, line.substr(start, i - start)});
            continue;
        }
        if (c == '"') {
            size_t start = i++;
            while (i < line.size()) {
                if (line[i] == '\\' && i + 1 < line.size()) {
                    i += 2;
                    continue;
                }
                if (line[i] == '"') {
                    i++;
                    break;
                }
                i++;
            }
            out.push_back(FmtToken{FmtToken::Kind::String, line.substr(start, i - start)});
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            size_t start = i++;
            while (i < line.size() &&
                   (std::isalnum(static_cast<unsigned char>(line[i])) || line[i] == '_'))
                i++;
            out.push_back(FmtToken{FmtToken::Kind::Word, line.substr(start, i - start)});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            size_t start = i;
            if (c == '0' && i + 1 < line.size() && (line[i + 1] == 'x' || line[i + 1] == 'X')) {
                i += 2;
                while (i < line.size() &&
                       (std::isxdigit(static_cast<unsigned char>(line[i])) || line[i] == '_'))
                    i++;
            } else {
                while (i < line.size() &&
                       (std::isdigit(static_cast<unsigned char>(line[i])) || line[i] == '_'))
                    i++;
                if (i < line.size() && line[i] == '.' &&
                    (i + 1 >= line.size() || line[i + 1] != '.')) {
                    i++;
                    while (i < line.size() &&
                           (std::isdigit(static_cast<unsigned char>(line[i])) || line[i] == '_'))
                        i++;
                }
                if (i < line.size() && (line[i] == 'e' || line[i] == 'E')) {
                    i++;
                    if (i < line.size() && (line[i] == '+' || line[i] == '-'))
                        i++;
                    while (i < line.size() &&
                           (std::isdigit(static_cast<unsigned char>(line[i])) || line[i] == '_'))
                        i++;
                }
            }
            out.push_back(FmtToken{FmtToken::Kind::Number, line.substr(start, i - start)});
            continue;
        }
        static const char* multi[] = {"=>", "==", "!=", "<=", ">=", "&&", "||", "+=", "-=",
                                      "*=", "/=", "%=", "++", "--", "<<", ">>", "..", "::"};
        bool matched = false;
        for (auto op : multi) {
            size_t n = std::char_traits<char>::length(op);
            if (line.compare(i, n, op) == 0) {
                out.push_back(FmtToken{FmtToken::Kind::Op, op});
                i += n;
                matched = true;
                break;
            }
        }
        if (matched)
            continue;
        out.push_back(FmtToken{FmtToken::Kind::Punct, std::string(1, c)});
        i++;
    }
    return out;
}

std::vector<FmtLine> scan_lines(const std::string& src) {
    std::vector<std::string> raw = split_lines(src);
    std::vector<FmtLine> lines;
    bool multiline_string = false;

    for (auto& source_line : raw) {
        FmtLine line;
        while (line.orig_col < static_cast<int>(source_line.size()) &&
               (source_line[static_cast<size_t>(line.orig_col)] == ' ' ||
                source_line[static_cast<size_t>(line.orig_col)] == '\t'))
            line.orig_col++;
        std::string text = rstrip(source_line);
        std::string trimmed = lstrip(text);

        if (multiline_string) {
            if (starts_with(trimmed, "\\\\")) {
                line.raw = true;
                line.tokens.push_back(FmtToken{FmtToken::Kind::Raw, trimmed});
                lines.push_back(std::move(line));
                continue;
            }
            multiline_string = false;
        }

        if (starts_with(trimmed, "\\\\")) {
            multiline_string = true;
            line.raw = true;
            line.tokens.push_back(FmtToken{FmtToken::Kind::Raw, trimmed});
            lines.push_back(std::move(line));
            continue;
        }

        line.tokens = tokenize_line(text, multiline_string);
        lines.push_back(std::move(line));
    }
    return lines;
}

bool line_starts_with(const FmtLine& line, const std::string& text) {
    for (auto& t : line.tokens) {
        if (t.kind == FmtToken::Kind::Comment)
            return false;
        return t.text == text;
    }
    return false;
}

size_t last_code_index(const FmtLine& line) {
    for (size_t i = line.tokens.size(); i > 0; i--)
        if (line.tokens[i - 1].kind != FmtToken::Kind::Comment)
            return i - 1;
    return line.tokens.size();
}

bool has_code(const FmtLine& line) {
    for (auto& t : line.tokens)
        if (t.kind != FmtToken::Kind::Comment)
            return true;
    return false;
}

std::string first_code_text(const FmtLine& line) {
    for (auto& t : line.tokens)
        if (t.kind != FmtToken::Kind::Comment)
            return t.text;
    return {};
}

std::string second_code_text(const FmtLine& line) {
    bool seen = false;
    for (auto& t : line.tokens) {
        if (t.kind == FmtToken::Kind::Comment)
            continue;
        if (seen)
            return t.text;
        seen = true;
    }
    return {};
}

std::string last_code_text(const FmtLine& line) {
    size_t i = last_code_index(line);
    if (i >= line.tokens.size())
        return {};
    return line.tokens[i].text;
}

bool has_code_token(const FmtLine& line, const std::string& text) {
    for (auto& t : line.tokens)
        if (t.kind != FmtToken::Kind::Comment && t.text == text)
            return true;
    return false;
}

bool is_brace_only(const FmtLine& line) {
    bool found = false;
    for (auto& t : line.tokens) {
        if (t.kind == FmtToken::Kind::Comment)
            continue;
        if (!found && t.text == "{") {
            found = true;
            continue;
        }
        return false;
    }
    return found;
}

bool is_control_line(const FmtLine& line) {
    std::string first = first_code_text(line);
    return first == "for" || first == "if" || first == "else";
}

bool is_braceless_header(const FmtLine& line) {
    if (last_code_text(line) == "=>")
        return true;
    if (!is_control_line(line))
        return false;
    return !has_code_token(line, "{");
}

int bracket_delta(const FmtLine& line) {
    int delta = 0;
    for (auto& t : line.tokens) {
        if (t.kind == FmtToken::Kind::Comment)
            break;
        if (t.text == "(" || t.text == "[")
            delta++;
        else if (t.text == ")" || t.text == "]")
            delta--;
    }
    return delta;
}

bool is_continuation_token(const std::string& text) {
    return is_operator(text) || text == "," || text == "." || text == "(" ||
           text == "[" || text == "?";
}

bool line_ends_header_continuation(const FmtLine& line) {
    std::string last = last_code_text(line);
    return is_continuation_token(last);
}

bool line_starts_header_continuation(const FmtLine& line) {
    std::string first = first_code_text(line);
    return first == "&&" || first == "||" || first == ".";
}

void join_open_braces(std::vector<FmtLine>& lines) {
    for (size_t i = 1; i < lines.size(); i++) {
        if (lines[i].raw || lines[i].removed)
            continue;
        size_t code_count = 0;
        size_t code_index = 0;
        for (size_t k = 0; k < lines[i].tokens.size(); k++) {
            if (lines[i].tokens[k].kind == FmtToken::Kind::Comment)
                continue;
            code_count++;
            code_index = k;
        }
        if (code_count != 1 || lines[i].tokens[code_index].text != "{")
            continue;

        size_t prev = i;
        while (prev > 0 && (lines[prev - 1].removed || !has_code(lines[prev - 1])))
            prev--;
        if (prev == 0 || lines[prev - 1].removed)
            continue;
        if (line_starts_with(lines[prev - 1], ":"))
            continue;

        size_t insert_at = last_code_index(lines[prev - 1]);
        if (insert_at >= lines[prev - 1].tokens.size())
            lines[prev - 1].tokens.push_back(lines[i].tokens[code_index]);
        else
            lines[prev - 1].tokens.insert(lines[prev - 1].tokens.begin() + insert_at + 1,
                                          lines[i].tokens[code_index]);
        lines[i].removed = true;
    }
}

void join_else_lines(std::vector<FmtLine>& lines) {
    for (size_t i = 1; i < lines.size(); i++) {
        if (lines[i].raw || lines[i].removed || !line_starts_with(lines[i], "else"))
            continue;
        size_t prev = i;
        while (prev > 0 && (lines[prev - 1].removed || !has_code(lines[prev - 1])))
            prev--;
        if (prev == 0)
            continue;
        size_t last = last_code_index(lines[prev - 1]);
        if (last >= lines[prev - 1].tokens.size() || lines[prev - 1].tokens[last].text != "}")
            continue;
        for (auto& t : lines[i].tokens)
            lines[prev - 1].tokens.push_back(t);
        lines[i].removed = true;
    }
}

bool line_is_chain_header(const FmtLine& line) {
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           (line.tokens[i].text == "pub" || line.tokens[i].text == "pure"))
        i++;
    if (i >= line.tokens.size())
        return false;
    const std::string& word = line.tokens[i].text;
    return word == "fn" || word == "for" || word == "contract";
}

bool line_starts_named_function(const FmtLine& line) {
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           (line.tokens[i].text == "pub" || line.tokens[i].text == "pure"))
        i++;
    if (i >= line.tokens.size() || line.tokens[i].kind != FmtToken::Kind::Word ||
        line.tokens[i].text != "fn")
        return false;
    i++;
    return i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word;
}

bool line_starts_function_decl(const FmtLine& line) {
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           (line.tokens[i].text == "pub" || line.tokens[i].text == "pure" ||
            line.tokens[i].text == "extern"))
        i++;
    if (i >= line.tokens.size() || line.tokens[i].kind != FmtToken::Kind::Word ||
        line.tokens[i].text != "fn")
        return false;
    i++;
    return i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word;
}

size_t function_param_open(const FmtLine& line) {
    size_t fn = line.tokens.size();
    for (size_t i = 0; i < line.tokens.size(); i++) {
        if (line.tokens[i].kind == FmtToken::Kind::Word && line.tokens[i].text == "fn") {
            fn = i;
            break;
        }
    }
    if (fn == line.tokens.size())
        return line.tokens.size();
    for (size_t i = fn + 1; i < line.tokens.size(); i++)
        if (line.tokens[i].kind != FmtToken::Kind::Comment && line.tokens[i].text == "(")
            return i;
    return line.tokens.size();
}

bool line_has_comment(const FmtLine& line) {
    for (auto& t : line.tokens)
        if (t.kind == FmtToken::Kind::Comment)
            return true;
    return false;
}

void move_braces_after_chains(std::vector<FmtLine>& lines) {
    for (size_t i = 0; i + 1 < lines.size(); i++) {
        if (lines[i].raw || lines[i].removed)
            continue;
        if (!line_is_chain_header(lines[i]))
            continue;

        size_t j = i + 1;
        while (j < lines.size() && !lines[j].raw && !lines[j].removed &&
               line_starts_with(lines[j], ":"))
            j++;
        if (j == i + 1)
            continue;

        FmtLine& last = lines[j - 1];
        size_t code = last_code_index(last);
        if (code >= last.tokens.size() || last.tokens[code].text != "{")
            continue;

        last.tokens.erase(last.tokens.begin() + code);
        FmtLine brace;
        brace.tokens.push_back(FmtToken{FmtToken::Kind::Punct, "{"});
        lines.insert(lines.begin() + j, std::move(brace));
        i = j;
    }
}

void flatten_single_return_functions(std::vector<FmtLine>& lines) {
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].removed || lines[i].raw || lines[i].orig_col != 0)
            continue;
        if (!line_starts_named_function(lines[i]))
            continue;
        if (line_has_comment(lines[i]))
            continue;

        size_t brace = lines.size();
        if (last_code_text(lines[i]) == "{") {
            brace = i;
        } else {
            for (size_t k = i + 1; k < lines.size(); k++) {
                if (lines[k].removed)
                    continue;
                if (lines[k].raw)
                    break;
                if (!has_code(lines[k]))
                    continue;
                if (line_starts_with(lines[k], ":"))
                    continue;
                if (is_brace_only(lines[k]))
                    brace = k;
                break;
            }
        }
        if (brace == lines.size() || line_has_comment(lines[brace]))
            continue;

        int depth = 0;
        size_t close = lines.size();
        for (size_t k = brace; k < lines.size(); k++) {
            if (lines[k].removed || lines[k].raw)
                continue;
            for (auto& t : lines[k].tokens) {
                if (t.kind == FmtToken::Kind::Comment)
                    continue;
                if (t.text == "{")
                    depth++;
                else if (t.text == "}")
                    depth--;
            }
            if (depth < 0)
                break;
            if (depth == 0) {
                close = k;
                break;
            }
        }
        if (close == lines.size() || close <= brace)
            continue;

        size_t ret = lines.size();
        bool skip = false;
        for (size_t k = brace + 1; k < close; k++) {
            if (lines[k].removed)
                continue;
            if (lines[k].raw || !has_code(lines[k]) || line_has_comment(lines[k])) {
                skip = true;
                break;
            }
            if (ret == lines.size()) {
                if (first_code_text(lines[k]) != "return") {
                    skip = true;
                    break;
                }
                ret = k;
            }
        }
        if (skip || ret == lines.size())
            continue;

        bool has_expr = false;
        for (auto& t : lines[ret].tokens) {
            if (t.kind == FmtToken::Kind::Comment || t.text == "return")
                continue;
            has_expr = true;
            break;
        }
        if (!has_expr)
            continue;

        int expression_braces = 0;
        int expression_brackets = 0;
        size_t expression_end = lines.size();
        for (size_t k = ret; k < close; k++) {
            bool saw_return = false;
            for (auto& t : lines[k].tokens) {
                if (t.kind == FmtToken::Kind::Comment)
                    continue;
                if (k == ret && !saw_return && t.text == "return") {
                    saw_return = true;
                    continue;
                }
                saw_return = true;
                if (t.text == "{")
                    expression_braces++;
                else if (t.text == "}")
                    expression_braces--;
                else if (t.text == "(" || t.text == "[")
                    expression_brackets++;
                else if (t.text == ")" || t.text == "]")
                    expression_brackets--;
            }
            if (expression_braces < 0 || expression_brackets < 0)
                break;
            std::string last = last_code_text(lines[k]);
            bool continues = expression_braces > 0 || expression_brackets > 0 || last == "," ||
                             last == "." || is_operator(last);
            if (!continues) {
                expression_end = k;
                break;
            }
        }
        if (expression_end == lines.size() || expression_end != close - 1)
            continue;

        size_t brace_token = last_code_index(lines[brace]);
        if (brace_token >= lines[brace].tokens.size() ||
            lines[brace].tokens[brace_token].text != "{")
            continue;
        lines[brace].tokens.erase(lines[brace].tokens.begin() + brace_token);
        lines[brace].tokens.push_back(FmtToken{FmtToken::Kind::Op, "=>"});

        bool removed_return = false;
        for (auto& t : lines[ret].tokens) {
            if (!removed_return && t.text == "return") {
                removed_return = true;
                continue;
            }
            lines[brace].tokens.push_back(t);
        }

        lines[ret].removed = true;
        lines[close].removed = true;
        i = close;
    }
}

bool token_is_unary(const std::vector<FmtToken>& tokens, size_t i) {
    if (tokens[i].text == "!")
        return true;
    if (tokens[i].text == "~")
        return true;
    if (tokens[i].text != "-")
        return false;
    if (i == 0)
        return true;
    const std::string& prev = tokens[i - 1].text;
    return is_operator(prev) || prev == "(" || prev == "[" || prev == "," || prev == ":" ||
           prev == "{" || prev == "return";
}

bool need_space(const std::vector<FmtToken>& tokens, size_t i, int initial_brackets = 0) {
    const std::string& cur = tokens[i].text;
    const std::string& prev = tokens[i - 1].text;

    if (cur == "," || cur == ")" || cur == "]" || cur == "::")
        return false;
    if (cur == ".") {
        // Member access binds directly to its receiver, but a leading-dot
        // variant literal needs separation from a preceding keyword or
        // operator.
        if (prev == "(" || prev == "[" || prev == "," || prev == ":" ||
            prev == "{" || prev == "." || prev == "::")
            return false;
        if (prev == "return" || prev == "is" || is_control_keyword(prev))
            return true;
        bool member = is_wordlike(tokens[i - 1]) || prev == ")" || prev == "]" ||
                      prev == "?";
        return !member;
    }
    if (prev == "@")
        return false;
    if (prev == "(" || prev == "[" || prev == "." || prev == "::")
        return false;
    if (cur == ":") {
        int brackets = initial_brackets;
        for (size_t k = 0; k < i; k++) {
            if (tokens[k].text == "[")
                brackets++;
            else if (tokens[k].text == "]")
                brackets--;
        }
        return brackets <= 0;
    }
    if (prev == ":")
        return true;
    if (prev == ",")
        return true;
    if (cur == "(") {
        if (is_control_keyword(prev) || prev == "var" || prev == "const")
            return true;
        if (is_operator(prev))
            return !token_is_unary(tokens, i - 1);
        return false;
    }
    if (cur == "[")
        return prev == "in" || is_control_keyword(prev) ||
               !(is_wordlike(tokens[i - 1]) || prev == ")" || prev == "]");
    if (cur == "{")
        return prev != "{";
    if (cur == "}")
        return prev != "{";
    if (prev == "{")
        return cur != "}";
    if (cur == ".." || prev == "..")
        return false;
    if (cur == "++" || cur == "--" || prev == "++" || prev == "--")
        return false;
    if (cur == "?")
        return false;
    if (is_operator(cur) || is_operator(prev)) {
        if (is_operator(prev) && token_is_unary(tokens, i - 1))
            return false;
        return true;
    }
    return true;
}

std::string format_use_tokens(const std::vector<FmtToken>& tokens) {
    std::string code = "use";
    bool path_started = false;
    bool in_names = false;
    for (size_t i = 1; i < tokens.size(); i++) {
        const FmtToken& token = tokens[i];
        if (token.kind == FmtToken::Kind::Comment) {
            code += "  ";
            code += token.text;
            break;
        }
        if (!in_names && token.text == "{") {
            code += " {";
            in_names = true;
            continue;
        }
        if (in_names) {
            if (token.text == "}") {
                code += "}";
                in_names = false;
            } else if (token.text == ",") {
                code += ", ";
            } else {
                code += token.text;
            }
            continue;
        }
        if (!path_started) {
            code += ' ';
            path_started = true;
        }
        code += token.text;
    }
    return code;
}

std::string format_tokens(const std::vector<FmtToken>& tokens,
                          size_t align_pad_after = static_cast<size_t>(-1),
                          size_t align_pad_before = static_cast<size_t>(-1), size_t align_pad = 0,
                          size_t align_pad_before_width = 0, int initial_brackets = 0) {
    if (!tokens.empty() && tokens[0].kind == FmtToken::Kind::Word && tokens[0].text == "use")
        return format_use_tokens(tokens);

    std::string code;
    size_t i = 0;
    for (; i < tokens.size(); i++) {
        if (tokens[i].kind == FmtToken::Kind::Comment) {
            if (!code.empty())
                code += "  ";
            code += tokens[i].text;
            i++;
            break;
        }
        if (i == align_pad_before && !code.empty())
            code.append(align_pad_before_width, ' ');
        if (!code.empty() && need_space(tokens, i, initial_brackets))
            code += ' ';
        code += tokens[i].text;
        if (i == align_pad_after)
            code.append(align_pad, ' ');
    }
    for (; i < tokens.size(); i++) {
        if (tokens[i].kind == FmtToken::Kind::Comment) {
            if (!code.empty())
                code += "  ";
            code += tokens[i].text;
        }
    }
    return code;
}

void collapse_for_true(std::vector<FmtLine>& lines) {
    for (auto& line : lines) {
        if (line.removed || line.raw)
            continue;
        for (size_t i = 0; i + 1 < line.tokens.size(); i++) {
            if (line.tokens[i].kind != FmtToken::Kind::Word || line.tokens[i].text != "for")
                continue;
            size_t next = i + 1;
            if (line.tokens[next].kind != FmtToken::Kind::Word || line.tokens[next].text != "true")
                break;
            size_t after = next + 1;
            bool collapse = after >= line.tokens.size() ||
                            line.tokens[after].kind == FmtToken::Kind::Comment ||
                            line.tokens[after].text == "{" || line.tokens[after].text == ":";
            if (collapse)
                line.tokens.erase(line.tokens.begin() + next);
            break;
        }
    }
}

std::string indent(int depth) {
    return std::string(static_cast<size_t>(depth < 0 ? 0 : depth) * 4, ' ');
}

size_t block_construct_index(const std::vector<FmtToken>& tokens) {
    size_t i = 0;
    while (i < tokens.size() && tokens[i].kind == FmtToken::Kind::Comment)
        i++;
    if (i >= tokens.size())
        return static_cast<size_t>(-1);

    if (tokens[i].text == "}") {
        i++;
        while (i < tokens.size() && tokens[i].kind == FmtToken::Kind::Comment)
            i++;
        if (i < tokens.size() && tokens[i].text == "else")
            return i;
        return static_cast<size_t>(-1);
    }

    size_t j = i;
    while (j < tokens.size() && tokens[j].kind == FmtToken::Kind::Word &&
           (tokens[j].text == "pub" || tokens[j].text == "pure" || tokens[j].text == "extern"))
        j++;
    if (j < tokens.size() && tokens[j].kind == FmtToken::Kind::Word) {
        const std::string& word = tokens[j].text;
        if (word == "fn" || word == "if" || word == "else" || word == "for" || word == "while" ||
            word == "match" || word == "contract" || word == "test" || word == "type")
            return j;
    }

    if (tokens[i].text == "return") {
        j = i + 1;
    } else if (tokens[i].text == "const" || tokens[i].text == "var" || tokens[i].text == "let") {
        int parens = 0;
        int brackets = 0;
        size_t assign = static_cast<size_t>(-1);
        for (size_t k = i + 1; k < tokens.size(); k++) {
            if (tokens[k].kind == FmtToken::Kind::Comment)
                break;
            if (tokens[k].text == "(")
                parens++;
            else if (tokens[k].text == ")")
                parens--;
            else if (tokens[k].text == "[")
                brackets++;
            else if (tokens[k].text == "]")
                brackets--;
            else if (tokens[k].text == "=" && parens == 0 && brackets == 0) {
                assign = k;
                break;
            }
        }
        if (assign == static_cast<size_t>(-1))
            return static_cast<size_t>(-1);
        j = assign + 1;
    } else {
        return static_cast<size_t>(-1);
    }

    while (j < tokens.size() && tokens[j].kind == FmtToken::Kind::Comment)
        j++;
    if (j < tokens.size() && tokens[j].kind == FmtToken::Kind::Word &&
        (tokens[j].text == "if" || tokens[j].text == "match" || tokens[j].text == "for" ||
         tokens[j].text == "while"))
        return j;
    return static_cast<size_t>(-1);
}

std::string last_non_comment_text(const std::vector<FmtToken>& tokens) {
    for (size_t i = tokens.size(); i > 0; i--)
        if (tokens[i - 1].kind != FmtToken::Kind::Comment)
            return tokens[i - 1].text;
    return {};
}

bool inline_block_open(const std::vector<FmtToken>& tokens) {
    size_t construct = block_construct_index(tokens);
    if (construct != static_cast<size_t>(-1)) {
        if (tokens[construct].text == "fn") {
            int parens = 0;
            int brackets = 0;
            for (size_t i = construct + 1; i < tokens.size(); i++) {
                if (tokens[i].kind == FmtToken::Kind::Comment)
                    break;
                if (tokens[i].text == "(")
                    parens++;
                else if (tokens[i].text == ")")
                    parens--;
                else if (tokens[i].text == "[")
                    brackets++;
                else if (tokens[i].text == "]")
                    brackets--;
                else if (tokens[i].text == "=>" && parens == 0 && brackets == 0)
                    return false;
            }
        }
        return true;
    }
    return last_non_comment_text(tokens) == "=>";
}

bool expand_inline_line(const FmtLine& line, std::vector<FmtLine>& out) {
    std::vector<FmtToken> current;
    std::vector<bool> braces;
    int parens = 0;
    int brackets = 0;
    bool complete_block = false;

    auto flush = [&]() {
        if (current.empty())
            return;
        FmtLine expanded;
        expanded.orig_col = line.orig_col;
        expanded.tokens = std::move(current);
        out.push_back(std::move(expanded));
        current.clear();
    };

    for (const auto& token : line.tokens) {
        if (token.kind == FmtToken::Kind::Comment) {
            current.push_back(token);
            continue;
        }
        if (token.text == "(") {
            parens++;
        } else if (token.text == ")") {
            if (parens > 0)
                parens--;
        } else if (token.text == "[") {
            brackets++;
        } else if (token.text == "]") {
            if (brackets > 0)
                brackets--;
        } else if (token.text == "{") {
            bool inside_literal = !braces.empty() && !braces.back();
            bool block =
                !inside_literal && parens == 0 && brackets == 0 && inline_block_open(current);
            braces.push_back(block);
            current.push_back(token);
            if (block)
                flush();
            continue;
        } else if (token.text == "}") {
            bool block = false;
            if (!braces.empty()) {
                block = braces.back();
                braces.pop_back();
            }
            if (block) {
                flush();
                complete_block = true;
            }
            current.push_back(token);
            continue;
        }
        current.push_back(token);
    }

    flush();
    return complete_block;
}

void expand_inline_blocks(std::vector<FmtLine>& lines) {
    std::vector<FmtLine> result;
    result.reserve(lines.size());
    for (auto& line : lines) {
        if (line.removed || line.raw || !has_code(line)) {
            result.push_back(std::move(line));
            continue;
        }
        std::vector<FmtLine> expanded;
        if (expand_inline_line(line, expanded)) {
            for (auto& entry : expanded)
                result.push_back(std::move(entry));
        } else {
            result.push_back(std::move(line));
        }
    }
    lines = std::move(result);
}

int brace_delta(const FmtLine& line) {
    int delta = 0;
    for (auto& token : line.tokens) {
        if (token.kind == FmtToken::Kind::Comment)
            continue;
        if (token.text == "{")
            delta++;
        else if (token.text == "}")
            delta--;
    }
    return delta;
}

bool has_top_level_arrow(const FmtLine& line, size_t& arrow) {
    int parens = 0;
    int brackets = 0;
    int braces = 0;
    for (size_t i = 0; i < line.tokens.size(); i++) {
        const FmtToken& token = line.tokens[i];
        if (token.kind == FmtToken::Kind::Comment)
            break;
        if (token.text == "(")
            parens++;
        else if (token.text == ")")
            parens--;
        else if (token.text == "[")
            brackets++;
        else if (token.text == "]")
            brackets--;
        else if (token.text == "{")
            braces++;
        else if (token.text == "}")
            braces--;
        else if (token.text == "=>" && parens == 0 && brackets == 0 && braces == 0) {
            arrow = i;
            return true;
        }
    }
    return false;
}

enum class SimpleVariant { Other, Success, Error, Some, None };

SimpleVariant classify_variant(const std::vector<FmtToken>& pattern) {
    if (pattern.size() == 1 && pattern[0].text == "None")
        return SimpleVariant::None;
    if (pattern.size() < 3 || pattern[1].text != "(" || pattern.back().text != ")")
        return SimpleVariant::Other;
    if (pattern[0].text == "Success")
        return SimpleVariant::Success;
    if (pattern[0].text == "Error")
        return SimpleVariant::Error;
    if (pattern[0].text == "Some")
        return SimpleVariant::Some;
    return SimpleVariant::Other;
}

bool variants_are_complementary(SimpleVariant a, SimpleVariant b) {
    return (a == SimpleVariant::Success && b == SimpleVariant::Error) ||
           (a == SimpleVariant::Error && b == SimpleVariant::Success) ||
           (a == SimpleVariant::Some && b == SimpleVariant::None) ||
           (a == SimpleVariant::None && b == SimpleVariant::Some);
}

void collapse_empty_match_arms(std::vector<FmtLine>& lines) {
    struct Arm {
        size_t line = 0;
        size_t arrow = 0;
        size_t body_begin = 0;
        size_t body_end = 0;
        bool empty = false;
        SimpleVariant variant = SimpleVariant::Other;
    };

    for (size_t match = lines.size(); match-- > 0;) {
        if (lines[match].removed || lines[match].raw)
            continue;
        if (first_code_text(lines[match]) != "match")
            continue;
        if (line_has_comment(lines[match]) || last_code_text(lines[match]) != "{")
            continue;

        int depth = 0;
        size_t close = lines.size();
        bool raw_inside = false;
        for (size_t i = match; i < lines.size(); i++) {
            if (lines[i].removed)
                continue;
            if (lines[i].raw) {
                if (i > match) {
                    raw_inside = true;
                    break;
                }
                continue;
            }
            depth += brace_delta(lines[i]);
            if (i > match && depth <= 0) {
                close = i;
                break;
            }
        }
        if (raw_inside || close == lines.size() || close == match)
            continue;

        std::vector<int> depth_before(close - match + 1, 0);
        depth = 0;
        for (size_t i = match; i <= close; i++) {
            depth_before[i - match] = depth;
            if (!lines[i].removed && !lines[i].raw)
                depth += brace_delta(lines[i]);
        }
        if (depth != 0)
            continue;

        std::vector<Arm> arms;
        for (size_t i = match + 1; i < close; i++) {
            if (lines[i].removed || lines[i].raw || !has_code(lines[i]))
                continue;
            if (depth_before[i - match] != 1)
                continue;
            size_t arrow = 0;
            if (!has_top_level_arrow(lines[i], arrow))
                continue;
            Arm arm;
            arm.line = i;
            arm.arrow = arrow;
            arms.push_back(arm);
        }
        if (arms.size() != 2)
            continue;

        bool bad = false;
        for (size_t a = 0; a < arms.size() && !bad; a++) {
            Arm& arm = arms[a];
            size_t end = a + 1 < arms.size() ? arms[a + 1].line : close;
            size_t closing_brace = end;
            for (size_t i = arm.line + 1; i < end; i++) {
                if (lines[i].removed || lines[i].raw)
                    continue;
                int delta = brace_delta(lines[i]);
                if (depth_before[i - match] == 2 && depth_before[i - match] + delta <= 1) {
                    closing_brace = i;
                    break;
                }
            }
            if (closing_brace == end) {
                bad = true;
                break;
            }

            if (last_code_index(lines[arm.line]) != arm.arrow + 1 ||
                lines[arm.line].tokens[arm.arrow + 1].text != "{" || line_has_comment(lines[arm.line])) {
                bad = true;
                break;
            }

            arm.body_begin = arm.line + 1;
            arm.body_end = closing_brace;
            arm.empty = true;
            for (size_t i = arm.body_begin; i < arm.body_end; i++) {
                if (lines[i].removed)
                    continue;
                if (lines[i].raw || has_code(lines[i]) || line_has_comment(lines[i])) {
                    arm.empty = false;
                    break;
                }
            }

            std::vector<FmtToken> pattern(lines[arm.line].tokens.begin(),
                                          lines[arm.line].tokens.begin() + arm.arrow);
            arm.variant = classify_variant(pattern);

            if (arm.variant == SimpleVariant::Other) {
                bad = true;
                break;
            }
        }
        if (bad)
            continue;

        const Arm* empty_arm = arms[0].empty ? &arms[0] : (arms[1].empty ? &arms[1] : nullptr);
        const Arm* full_arm = !arms[0].empty ? &arms[0] : (!arms[1].empty ? &arms[1] : nullptr);
        if (!empty_arm || !full_arm || !variants_are_complementary(empty_arm->variant, full_arm->variant))
            continue;

        bool in_nonempty_body = false;
        for (size_t i = match; i <= close && !bad; i++) {
            if (lines[i].removed)
                continue;
            if (lines[i].raw) {
                bad = true;
                break;
            }
            in_nonempty_body = i >= full_arm->body_begin && i < full_arm->body_end;
            if (line_has_comment(lines[i]) && !in_nonempty_body) {
                bad = true;
                break;
            }
            if (i != match && i != close && depth_before[i - match] == 1 && has_code(lines[i])) {
                bool is_arm_header = false;
                for (auto& arm : arms)
                    if (arm.line == i) {
                        is_arm_header = true;
                        break;
                    }
                if (!is_arm_header) {
                    bad = true;
                    break;
                }
            }
        }
        if (bad)
            continue;

        size_t open = last_code_index(lines[match]);
        std::vector<FmtToken> expression(lines[match].tokens.begin() + 1,
                                         lines[match].tokens.begin() + open);
        std::vector<FmtToken> pattern(lines[full_arm->line].tokens.begin(),
                                      lines[full_arm->line].tokens.begin() + full_arm->arrow);
        if (expression.empty() || pattern.empty())
            continue;

        FmtLine header;
        header.orig_col = lines[match].orig_col;
        header.tokens.push_back(FmtToken{FmtToken::Kind::Word, "if"});
        header.tokens.insert(header.tokens.end(), expression.begin(), expression.end());
        header.tokens.push_back(FmtToken{FmtToken::Kind::Word, "is"});
        header.tokens.insert(header.tokens.end(), pattern.begin(), pattern.end());
        header.tokens.push_back(FmtToken{FmtToken::Kind::Punct, "{"});

        int shift = static_cast<int>(lines[full_arm->line].orig_col) -
                    static_cast<int>(lines[match].orig_col);
        if (shift < 0)
            shift = 0;

        std::vector<FmtLine> replacement;
        int if_orig_col = header.orig_col;
        replacement.push_back(std::move(header));
        for (size_t i = full_arm->body_begin; i < full_arm->body_end; i++) {
            FmtLine body = std::move(lines[i]);
            body.orig_col -= shift;
            if (body.orig_col < 0)
                body.orig_col = 0;
            replacement.push_back(std::move(body));
        }
        FmtLine footer;
        footer.orig_col = if_orig_col;
        footer.tokens.push_back(FmtToken{FmtToken::Kind::Punct, "}"});
        replacement.push_back(std::move(footer));

        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(match),
                    lines.begin() + static_cast<std::ptrdiff_t>(close + 1));
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(match),
                     std::make_move_iterator(replacement.begin()),
                     std::make_move_iterator(replacement.end()));
    }
}

void wrap_long_arrow_lines(std::vector<FmtLine>& lines) {
    int depth = 0;
    int bracket_depth = 0;

    for (size_t i = 0; i < lines.size(); i++) {
        auto& line = lines[i];
        if (line.removed)
            continue;
        if (line.raw)
            continue;

        size_t indent_width = static_cast<size_t>(depth + (bracket_depth > 0 ? 1 : 0)) * 4;
        if (indent_width + format_tokens(line.tokens).size() > 100) {
            int braces = 0;
            int brackets = 0;
            size_t arrow = line.tokens.size();
            for (size_t k = 0; k < line.tokens.size(); k++) {
                const FmtToken& token = line.tokens[k];
                if (token.kind == FmtToken::Kind::Comment)
                    break;
                if (token.text == ":" && braces == 0 && brackets == 0)
                    break;
                if (token.text == "=>" && braces == 0 && brackets == 0) {
                    arrow = k;
                    break;
                }
                if (token.text == "{")
                    braces++;
                else if (token.text == "}")
                    braces--;
                else if (token.text == "(" || token.text == "[")
                    brackets++;
                else if (token.text == ")" || token.text == "]")
                    brackets--;
            }

            if (arrow + 1 < line.tokens.size()) {
                FmtLine body;
                body.orig_col = line.orig_col + 4;
                body.tokens.assign(line.tokens.begin() + arrow + 1, line.tokens.end());
                if (has_code(body)) {
                    line.tokens.erase(line.tokens.begin() + arrow + 1, line.tokens.end());
                    lines.insert(lines.begin() + i + 1, std::move(body));
                }
            }
        }

        for (auto& token : lines[i].tokens) {
            if (token.kind == FmtToken::Kind::Comment)
                continue;
            if (token.text == "{")
                depth++;
            else if (token.text == "}")
                depth--;
            else if (token.text == "(" || token.text == "[")
                bracket_depth++;
            else if (token.text == ")" || token.text == "]")
                bracket_depth--;
        }
        if (depth < 0)
            depth = 0;
        if (bracket_depth < 0)
            bracket_depth = 0;
    }
}

void fold_long_function_signatures(std::vector<FmtLine>& lines) {
    constexpr size_t kMaxSignatureLength = 95;

    int depth = 0;
    int bracket_depth = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        FmtLine& line = lines[i];
        if (line.removed || line.raw)
            continue;

        size_t indent_width = static_cast<size_t>(depth + (bracket_depth > 0 ? 1 : 0)) * 4;
        size_t open = line.tokens.size();
        size_t close = line.tokens.size();
        bool long_enough = false;

        if (line_starts_function_decl(line)) {
            open = function_param_open(line);
            if (open < line.tokens.size()) {
                int parens = 0;
                for (size_t k = open; k < line.tokens.size(); k++) {
                    const FmtToken& token = line.tokens[k];
                    if (token.kind == FmtToken::Kind::Comment)
                        break;
                    if (token.text == "(") {
                        parens++;
                    } else if (token.text == ")") {
                        parens--;
                        if (parens == 0) {
                            close = k;
                            break;
                        }
                    }
                }
            }
            if (close > open + 1) {
                int parens = 0;
                int brackets = 0;
                int braces = 0;
                size_t signature_end = line.tokens.size();
                for (size_t k = close + 1; k < line.tokens.size(); k++) {
                    const FmtToken& token = line.tokens[k];
                    if (token.kind == FmtToken::Kind::Comment)
                        break;
                    if (parens == 0 && brackets == 0 && braces == 0 &&
                        (token.text == "=>" || token.text == "{" || token.text == ":")) {
                        signature_end = k;
                        break;
                    }
                    if (token.text == "(")
                        parens++;
                    else if (token.text == ")")
                        parens--;
                    else if (token.text == "[")
                        brackets++;
                    else if (token.text == "]")
                        brackets--;
                    else if (token.text == "{")
                        braces++;
                    else if (token.text == "}")
                        braces--;
                }
                std::vector<FmtToken> signature(line.tokens.begin(),
                                                line.tokens.begin() + signature_end);
                long_enough =
                    indent_width + format_tokens(signature).size() > kMaxSignatureLength;
            }
        }

        if (long_enough) {
            std::vector<std::vector<FmtToken>> args;
            std::vector<FmtToken> current;
            int parens = 0;
            int brackets = 0;
            int braces = 0;
            for (size_t k = open + 1; k < close; k++) {
                const FmtToken& token = line.tokens[k];
                bool split = token.text == "," && parens == 0 && brackets == 0 && braces == 0;
                if (split) {
                    if (!current.empty())
                        args.push_back(std::move(current));
                    current.clear();
                    continue;
                }
                if (token.text == "(")
                    parens++;
                else if (token.text == ")")
                    parens--;
                else if (token.text == "[")
                    brackets++;
                else if (token.text == "]")
                    brackets--;
                else if (token.text == "{")
                    braces++;
                else if (token.text == "}")
                    braces--;
                current.push_back(token);
            }
            if (!current.empty())
                args.push_back(std::move(current));

            bool args_are_typed = !args.empty();
            for (auto& arg : args) {
                size_t code_count = 0;
                for (auto& token : arg)
                    if (token.kind != FmtToken::Kind::Comment)
                        code_count++;
                if (code_count < 2) {
                    args_are_typed = false;
                    break;
                }
            }

            if (args_are_typed) {
                for (auto& token : line.tokens) {
                    if (token.kind == FmtToken::Kind::Comment)
                        continue;
                    if (token.text == "{")
                        depth++;
                    else if (token.text == "}")
                        depth--;
                    else if (token.text == "(" || token.text == "[")
                        bracket_depth++;
                    else if (token.text == ")" || token.text == "]")
                        bracket_depth--;
                }
                if (depth < 0)
                    depth = 0;
                if (bracket_depth < 0)
                    bracket_depth = 0;

                std::vector<FmtToken> head(line.tokens.begin(),
                                           line.tokens.begin() + open + 1);
                std::vector<FmtToken> tail(line.tokens.begin() + close, line.tokens.end());
                line.tokens = std::move(head);

                std::vector<FmtLine> inserted;
                for (auto& arg : args) {
                    FmtLine param;
                    param.orig_col = line.orig_col + 4;
                    param.tokens = std::move(arg);
                    inserted.push_back(std::move(param));
                }
                FmtLine closing;
                closing.orig_col = line.orig_col;
                closing.tokens = std::move(tail);
                inserted.push_back(std::move(closing));

                size_t insert_at = i + 1;
                for (auto& entry : inserted)
                    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at++),
                                 std::move(entry));
                i = insert_at - 1;
                continue;
            }
        }

        for (auto& token : line.tokens) {
            if (token.kind == FmtToken::Kind::Comment)
                continue;
            if (token.text == "{")
                depth++;
            else if (token.text == "}")
                depth--;
            else if (token.text == "(" || token.text == "[")
                bracket_depth++;
            else if (token.text == ")" || token.text == "]")
                bracket_depth--;
        }
        if (depth < 0)
            depth = 0;
        if (bracket_depth < 0)
            bracket_depth = 0;
    }
}

size_t first_code_token(const FmtLine& line);

void add_function_parameter_commas(std::vector<FmtLine>& lines) {
    std::vector<int> paren_before(lines.size(), 0);
    int paren_depth = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        paren_before[i] = paren_depth;
        if (lines[i].removed || lines[i].raw)
            continue;
        for (auto& token : lines[i].tokens) {
            if (token.kind == FmtToken::Kind::Comment)
                continue;
            if (token.text == "(")
                paren_depth++;
            else if (token.text == ")")
                paren_depth--;
        }
        if (paren_depth < 0)
            paren_depth = 0;
    }

    for (size_t start = 0; start < lines.size(); start++) {
        if (lines[start].removed || lines[start].raw)
            continue;
        if (!line_starts_function_decl(lines[start]))
            continue;
        if (function_param_open(lines[start]) != last_code_index(lines[start]))
            continue;

        int base_paren = paren_before[start];
        size_t close = lines.size();
        for (size_t j = start + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (first_code_text(lines[j]) == ")" && paren_before[j] == base_paren + 1) {
                close = j;
                break;
            }
        }
        if (close == lines.size())
            continue;

        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (paren_before[j] != base_paren + 1)
                continue;
            size_t first = first_code_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first; k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;
            size_t last = last_code_index(lines[j]);
            if (last >= lines[j].tokens.size() || lines[j].tokens[last].text == ",")
                continue;
            lines[j].tokens.insert(lines[j].tokens.begin() + static_cast<std::ptrdiff_t>(last + 1),
                                   FmtToken{FmtToken::Kind::Punct, ","});
        }
    }
}

size_t first_code_token(const FmtLine& line) {
    for (size_t i = 0; i < line.tokens.size(); i++)
        if (line.tokens[i].kind != FmtToken::Kind::Comment)
            return i;
    return line.tokens.size();
}

size_t field_name_token(const FmtLine& line) {
    size_t first = first_code_token(line);
    if (first < line.tokens.size() && line.tokens[first].kind == FmtToken::Kind::Word &&
        line.tokens[first].text == "pub") {
        size_t name = first + 1;
        while (name < line.tokens.size() && line.tokens[name].kind == FmtToken::Kind::Comment)
            name++;
        if (name < line.tokens.size())
            return name;
    }
    return first;
}

bool line_starts_type_decl(const FmtLine& line) {
    if (last_code_text(line) != "{")
        return false;
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           (line.tokens[i].text == "pub" || line.tokens[i].text == "extern"))
        i++;
    return i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           line.tokens[i].text == "type";
}

bool line_starts_match_block(const FmtLine& line) {
    if (last_code_text(line) != "{")
        return false;
    for (auto& token : line.tokens)
        if (token.kind == FmtToken::Kind::Word && token.text == "match")
            return true;
    return false;
}

bool line_starts_decl_group(const FmtLine& line) {
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Word &&
           line.tokens[i].text == "pub")
        i++;
    if (i >= line.tokens.size() || line.tokens[i].kind != FmtToken::Kind::Word ||
        (line.tokens[i].text != "var" && line.tokens[i].text != "const"))
        return false;
    size_t open = i + 1;
    while (open < line.tokens.size() && line.tokens[open].kind == FmtToken::Kind::Comment)
        open++;
    return open < line.tokens.size() && line.tokens[open].text == "(" &&
           last_code_index(line) == open;
}

void strip_declaration_colons(std::vector<FmtLine>& lines) {
    std::vector<int> groups;
    int paren = 0;
    for (auto& line : lines) {
        if (line.removed || line.raw)
            continue;
        const bool starts_group = line_starts_decl_group(line);
        const bool inside_group = !groups.empty();
        if (!inside_group) {
            for (size_t i = 0; i + 1 < line.tokens.size(); i++) {
                if (line.tokens[i].kind != FmtToken::Kind::Word ||
                    (line.tokens[i].text != "var" && line.tokens[i].text != "const"))
                    continue;
                size_t name = i + 1;
                while (name < line.tokens.size() &&
                       line.tokens[name].kind == FmtToken::Kind::Comment)
                    name++;
                if (name >= line.tokens.size() || line.tokens[name].kind != FmtToken::Kind::Word)
                    break;
                size_t colon = name + 1;
                while (colon < line.tokens.size() &&
                       line.tokens[colon].kind == FmtToken::Kind::Comment)
                    colon++;
                if (colon < line.tokens.size() && line.tokens[colon].text == ":")
                    line.tokens.erase(line.tokens.begin() + static_cast<std::ptrdiff_t>(colon));
                break;
            }
        } else {
            size_t name = 0;
            while (name < line.tokens.size() && line.tokens[name].kind == FmtToken::Kind::Comment)
                name++;
            if (name < line.tokens.size() && line.tokens[name].kind == FmtToken::Kind::Word) {
                size_t colon = name + 1;
                while (colon < line.tokens.size() &&
                       line.tokens[colon].kind == FmtToken::Kind::Comment)
                    colon++;
                if (colon < line.tokens.size() && line.tokens[colon].text == ":")
                    line.tokens.erase(line.tokens.begin() + static_cast<std::ptrdiff_t>(colon));
            }
        }
        for (const auto& token : line.tokens) {
            if (token.kind == FmtToken::Kind::Comment)
                continue;
            if (token.text == "(")
                paren++;
            else if (token.text == ")")
                paren--;
        }
        if (starts_group) {
            groups.push_back(paren);
        } else if (!groups.empty()) {
            while (!groups.empty() && paren < groups.back())
                groups.pop_back();
        }
    }
}

bool starts_upper_word(const std::string& text) {
    return !text.empty() && std::isupper(static_cast<unsigned char>(text[0]));
}

bool token_is_word(const FmtToken& token, const std::string& text) {
    return token.kind == FmtToken::Kind::Word && token.text == text;
}

size_t first_code_token_in(const FmtLine& line) {
    size_t i = 0;
    while (i < line.tokens.size() && line.tokens[i].kind == FmtToken::Kind::Comment)
        i++;
    return i;
}

// Rewrites `Type.Variant` at the start of a pattern to the bare `Variant`.
bool strip_bare_pattern(std::vector<FmtToken>& tokens, size_t start, size_t end) {
    if (start + 2 >= end || start + 1 >= tokens.size())
        return false;
    if (tokens[start].kind != FmtToken::Kind::Word ||
        !starts_upper_word(tokens[start].text))
        return false;
    if (tokens[start + 1].text != ".")
        return false;
    size_t last = start;
    size_t i = start + 1;
    while (i + 1 < end && tokens[i].text == "." &&
           tokens[i + 1].kind == FmtToken::Kind::Word &&
           starts_upper_word(tokens[i + 1].text)) {
        last = i + 1;
        i += 2;
    }
    if (last == start)
        return false;
    tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(start),
                 tokens.begin() + static_cast<std::ptrdiff_t>(last));
    return true;
}

// Recognizes a `Type.Variant` construct chain. The qualifier is the name
// immediately before the variant, so module-qualified names still compare
// against the declared type.
bool qualified_variant_at(const std::vector<FmtToken>& tokens, size_t start,
                          std::string& qualifier, size_t& variant_pos) {
    if (start + 2 >= tokens.size())
        return false;
    if (tokens[start].kind != FmtToken::Kind::Word ||
        !starts_upper_word(tokens[start].text))
        return false;
    if (tokens[start + 1].text != ".")
        return false;
    size_t last = start;
    std::string previous = tokens[start].text;
    size_t i = start + 1;
    while (i + 1 < tokens.size() && tokens[i].text == "." &&
           tokens[i + 1].kind == FmtToken::Kind::Word &&
           starts_upper_word(tokens[i + 1].text)) {
        qualifier = previous;
        last = i + 1;
        previous = tokens[i + 1].text;
        i += 2;
    }
    if (last == start)
        return false;
    variant_pos = last;
    return true;
}

bool strip_dot_constructor(std::vector<FmtToken>& tokens, size_t start,
                           const std::string& expected) {
    if (expected.empty())
        return false;
    std::string qualifier;
    size_t variant_pos = 0;
    if (!qualified_variant_at(tokens, start, qualifier, variant_pos))
        return false;
    if (qualifier != expected)
        return false;
    tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(start + 1),
                 tokens.begin() + static_cast<std::ptrdiff_t>(variant_pos));
    tokens[start] = FmtToken{FmtToken::Kind::Punct, "."};
    return true;
}

std::string base_type_name(const std::vector<FmtToken>& tokens, size_t begin, size_t end) {
    for (size_t i = begin; i < end; i++) {
        if (tokens[i].kind == FmtToken::Kind::Comment)
            break;
        if (tokens[i].text == "?")
            return {};
        if (tokens[i].kind != FmtToken::Kind::Word)
            continue;
        if (tokens[i].text == "fn" || tokens[i].text == "pub" ||
            tokens[i].text == "pure" || tokens[i].text == "const" ||
            tokens[i].text == "var")
            return {};
        return tokens[i].text;
    }
    return {};
}

void strip_typed_declarations(std::vector<FmtLine>& lines, const std::vector<int>& depth_before) {
    for (size_t i = 0; i < lines.size(); i++) {
        FmtLine& line = lines[i];
        if (line.removed || line.raw || depth_before[i] <= 0)
            continue;
        size_t first = first_code_token_in(line);
        if (first >= line.tokens.size())
            continue;
        if (!token_is_word(line.tokens[first], "const") &&
            !token_is_word(line.tokens[first], "var"))
            continue;
        size_t name = first + 1;
        if (name >= line.tokens.size() || line.tokens[name].kind != FmtToken::Kind::Word)
            continue;
        int parens = 0;
        int brackets = 0;
        size_t eq = line.tokens.size();
        for (size_t k = name + 1; k < line.tokens.size(); k++) {
            const FmtToken& token = line.tokens[k];
            if (token.kind == FmtToken::Kind::Comment)
                break;
            if (token.text == "(")
                parens++;
            else if (token.text == ")")
                parens--;
            else if (token.text == "[")
                brackets++;
            else if (token.text == "]")
                brackets--;
            else if (token.text == "=" && parens == 0 && brackets == 0) {
                eq = k;
                break;
            }
        }
        if (eq == line.tokens.size() || eq == name + 1)
            continue;
        std::string expected = base_type_name(line.tokens, name + 1, eq);
        strip_dot_constructor(line.tokens, eq + 1, expected);
    }
}

void strip_function_bodies(std::vector<FmtLine>& lines, const std::vector<int>& depth_before) {
    struct FnCtx {
        int body_depth = 0;
        std::string ret;
    };
    std::vector<FnCtx> active;
    bool pending = false;
    std::string pending_ret;

    for (size_t i = 0; i < lines.size(); i++) {
        FmtLine& line = lines[i];
        if (line.removed || line.raw)
            continue;
        while (!active.empty() && depth_before[i] < active.back().body_depth)
            active.pop_back();

        if (line_starts_function_decl(line)) {
            pending = true;
            pending_ret.clear();
            size_t open = function_param_open(line);
            size_t close = line.tokens.size();
            if (open < line.tokens.size()) {
                int parens = 0;
                for (size_t k = open; k < line.tokens.size(); k++) {
                    if (line.tokens[k].kind == FmtToken::Kind::Comment)
                        break;
                    if (line.tokens[k].text == "(")
                        parens++;
                    else if (line.tokens[k].text == ")") {
                        parens--;
                        if (parens == 0) {
                            close = k;
                            break;
                        }
                    }
                }
            }
            if (close < line.tokens.size()) {
                size_t ret_end = close + 1;
                while (ret_end < line.tokens.size() &&
                       line.tokens[ret_end].text != ":" &&
                       line.tokens[ret_end].text != "=>" &&
                       line.tokens[ret_end].text != "{")
                    ret_end++;
                pending_ret = base_type_name(line.tokens, close + 1, ret_end);
            }
            if (last_non_comment_text(line.tokens) == "{") {
                active.push_back(FnCtx{depth_before[i] + 1, pending_ret});
                pending = false;
            } else {
                size_t arrow = 0;
                if (has_top_level_arrow(line, arrow)) {
                    strip_dot_constructor(line.tokens, arrow + 1, pending_ret);
                    pending = false;
                }
            }
            continue;
        }

        if (pending) {
            size_t first = first_code_token_in(line);
            if (first < line.tokens.size()) {
                if (line.tokens[first].text == "{") {
                    active.push_back(FnCtx{depth_before[i] + 1, pending_ret});
                    pending = false;
                } else if (line.tokens[first].text == "=>") {
                    strip_dot_constructor(line.tokens, first + 1, pending_ret);
                    pending = false;
                } else if (line.tokens[first].text != ":") {
                    pending = false;
                }
            }
            if (pending)
                continue;
        }

        if (active.empty() || depth_before[i] < active.back().body_depth)
            continue;
        for (size_t k = 0; k < line.tokens.size(); k++) {
            if (!token_is_word(line.tokens[k], "return"))
                continue;
            strip_dot_constructor(line.tokens, k + 1, active.back().ret);
        }
    }
}

void strip_variant_qualifiers(std::vector<FmtLine>& lines) {
    std::vector<int> depth_before(lines.size(), 0);
    int depth = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        depth_before[i] = depth;
        if (lines[i].removed || lines[i].raw)
            continue;
        for (const auto& token : lines[i].tokens) {
            if (token.kind == FmtToken::Kind::Comment)
                continue;
            if (token.text == "{")
                depth++;
            else if (token.text == "}")
                depth--;
        }
        if (depth < 0)
            depth = 0;
    }

    std::vector<size_t> match_starts;
    bool match_pending = false;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].removed || lines[i].raw)
            continue;
        for (const auto& token : lines[i].tokens) {
            if (token_is_word(token, "match")) {
                match_pending = true;
                break;
            }
        }
        if (match_pending && last_non_comment_text(lines[i].tokens) == "{") {
            match_starts.push_back(i);
            match_pending = false;
        }
    }

    for (size_t i : match_starts) {
        int base = depth_before[i];
        size_t close = lines.size();
        for (size_t j = i + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (depth_before[j] == base) {
                close = j;
                break;
            }
        }
        for (size_t j = i + 1; j < close; j++) {
            FmtLine& line = lines[j];
            if (line.removed || line.raw || depth_before[j] != base + 1)
                continue;
            size_t arrow = 0;
            if (!has_top_level_arrow(line, arrow))
                continue;
            strip_bare_pattern(line.tokens, 0, arrow);
        }
    }

    for (auto& line : lines) {
        if (line.removed || line.raw)
            continue;
        for (size_t i = 0; i < line.tokens.size(); i++) {
            if (!token_is_word(line.tokens[i], "is"))
                continue;
            strip_bare_pattern(line.tokens, i + 1, line.tokens.size());
            break;
        }
    }

    strip_typed_declarations(lines, depth_before);
    strip_function_bodies(lines, depth_before);
}

void align_declarations(std::vector<FmtLine>& lines) {
    constexpr size_t kMaxMatchPadding = 24;

    std::vector<int> depth_before(lines.size(), 0);
    std::vector<int> depth_after(lines.size(), 0);
    std::vector<int> paren_before(lines.size(), 0);
    std::vector<int> bracket_before(lines.size(), 0);
    std::vector<size_t> type_starts;
    std::vector<size_t> match_starts;
    std::vector<size_t> decl_starts;
    std::vector<size_t> param_starts;

    int depth = 0;
    int paren_depth = 0;
    int bracket_depth = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        depth_before[i] = depth;
        paren_before[i] = paren_depth;
        bracket_before[i] = bracket_depth;
        if (!lines[i].removed && !lines[i].raw) {
            if (line_starts_type_decl(lines[i]))
                type_starts.push_back(i);
            else if (line_starts_match_block(lines[i]))
                match_starts.push_back(i);
            else if (line_starts_decl_group(lines[i]))
                decl_starts.push_back(i);
            else if (line_starts_function_decl(lines[i]) &&
                     function_param_open(lines[i]) == last_code_index(lines[i]))
                param_starts.push_back(i);
            for (auto& token : lines[i].tokens) {
                if (token.kind == FmtToken::Kind::Comment)
                    continue;
                if (token.text == "{")
                    depth++;
                else if (token.text == "}")
                    depth--;
                else if (token.text == "(")
                    paren_depth++;
                else if (token.text == ")")
                    paren_depth--;
                else if (token.text == "[")
                    bracket_depth++;
                else if (token.text == "]")
                    bracket_depth--;
            }
            if (depth < 0)
                depth = 0;
            if (paren_depth < 0)
                paren_depth = 0;
            if (bracket_depth < 0)
                bracket_depth = 0;
        }
        depth_after[i] = depth;
    }

    for (size_t start : type_starts) {
        int base = depth_before[start];
        size_t close = lines.size();
        for (size_t j = start + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (depth_after[j] == base) {
                close = j;
                break;
            }
        }
        if (close == lines.size())
            continue;

        size_t max_name = 0;
        bool any = false;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base + 1)
                continue;
            size_t first = field_name_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first_code_token(lines[j]); k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;
            any = true;
            size_t width = lines[j].tokens[first].text.size();
            if (first != first_code_token(lines[j]))
                width += 4;
            max_name = std::max(max_name, width);
        }
        if (!any)
            continue;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base + 1)
                continue;
            size_t first = field_name_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first_code_token(lines[j]); k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;
            size_t width = lines[j].tokens[first].text.size();
            if (first != first_code_token(lines[j]))
                width += 4;
            lines[j].align_pad_after = first;
            lines[j].align_pad = max_name - width;
        }
    }

    for (size_t start : param_starts) {
        int base_depth = depth_before[start];
        int base_paren = paren_before[start];
        size_t close = lines.size();
        for (size_t j = start + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (first_code_text(lines[j]) == ")" && paren_before[j] == base_paren + 1) {
                close = j;
                break;
            }
        }
        if (close == lines.size())
            continue;

        size_t max_name = 0;
        bool any = false;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base_depth || paren_before[j] != base_paren + 1)
                continue;
            size_t first = first_code_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first; k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;
            any = true;
            max_name = std::max(max_name, lines[j].tokens[first].text.size());
        }
        if (!any)
            continue;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base_depth || paren_before[j] != base_paren + 1)
                continue;
            size_t first = first_code_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first; k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;
            lines[j].align_pad_after = first;
            lines[j].align_pad = max_name - lines[j].tokens[first].text.size();
        }
    }

    for (size_t start : decl_starts) {
        int base_depth = depth_before[start];
        int base_paren = paren_before[start];
        int base_bracket = bracket_before[start];
        size_t close = lines.size();
        for (size_t j = start + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (first_code_text(lines[j]) == ")" && paren_before[j] == base_paren + 1) {
                close = j;
                break;
            }
        }
        if (close == lines.size())
            continue;

        struct DeclEntry {
            size_t line;
            size_t first;
            size_t name_width;
            size_t eq;
            size_t prefix_width;
        };
        std::vector<DeclEntry> entries;
        size_t max_name = 0;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base_depth || paren_before[j] != base_paren + 1 ||
                bracket_before[j] != base_bracket)
                continue;
            size_t first = first_code_token(lines[j]);
            if (first >= lines[j].tokens.size() ||
                lines[j].tokens[first].kind != FmtToken::Kind::Word)
                continue;
            size_t code_count = 0;
            for (size_t k = first; k < lines[j].tokens.size(); k++)
                if (lines[j].tokens[k].kind != FmtToken::Kind::Comment)
                    code_count++;
            if (code_count < 2)
                continue;

            size_t eq = lines[j].tokens.size();
            for (size_t k = first + 1; k < lines[j].tokens.size(); k++) {
                if (lines[j].tokens[k].kind == FmtToken::Kind::Comment)
                    break;
                if (lines[j].tokens[k].text == "=") {
                    eq = k;
                    break;
                }
            }
            size_t prefix_width = 0;
            if (eq != lines[j].tokens.size()) {
                std::vector<FmtToken> prefix(lines[j].tokens.begin() + first,
                                             lines[j].tokens.begin() + eq);
                prefix_width = format_tokens(prefix).size();
            }
            size_t name_width = lines[j].tokens[first].text.size();
            entries.push_back(DeclEntry{j, first, name_width, eq, prefix_width});
            max_name = std::max(max_name, name_width);
        }
        if (entries.empty())
            continue;

        size_t max_prefix = 0;
        for (auto& entry : entries)
            if (entry.eq != lines[entry.line].tokens.size())
                max_prefix =
                    std::max(max_prefix, entry.prefix_width + (max_name - entry.name_width));
        for (auto& entry : entries) {
            lines[entry.line].align_pad_after = entry.first;
            lines[entry.line].align_pad = max_name - entry.name_width;
            if (entry.eq == lines[entry.line].tokens.size())
                continue;
            size_t width = entry.prefix_width + (max_name - entry.name_width);
            lines[entry.line].align_pad_before = entry.eq;
            lines[entry.line].align_pad_before_width = width < max_prefix ? max_prefix - width : 0;
        }
    }

    for (size_t start : match_starts) {
        int base = depth_before[start];
        size_t close = lines.size();
        for (size_t j = start + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw)
                continue;
            if (depth_after[j] == base) {
                close = j;
                break;
            }
        }
        if (close == lines.size())
            continue;

        size_t max_width = 0;
        size_t min_width = static_cast<size_t>(-1);
        std::vector<std::pair<size_t, size_t>> arms;
        for (size_t j = start + 1; j < close; j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            if (depth_before[j] != base + 1)
                continue;
            size_t arrow = lines[j].tokens.size();
            for (size_t k = 0; k < lines[j].tokens.size(); k++) {
                if (lines[j].tokens[k].kind == FmtToken::Kind::Comment)
                    break;
                if (lines[j].tokens[k].text == "=>") {
                    arrow = k;
                    break;
                }
            }
            if (arrow == lines[j].tokens.size())
                continue;
            std::vector<FmtToken> prefix(lines[j].tokens.begin(), lines[j].tokens.begin() + arrow);
            size_t width = format_tokens(prefix).size();
            arms.emplace_back(j, width);
            max_width = std::max(max_width, width);
            min_width = std::min(min_width, width);
        }
        if (arms.empty() || max_width - min_width > kMaxMatchPadding)
            continue;
        for (auto& arm : arms) {
            size_t arrow = lines[arm.first].tokens.size();
            for (size_t k = 0; k < lines[arm.first].tokens.size(); k++) {
                if (lines[arm.first].tokens[k].kind == FmtToken::Kind::Comment)
                    break;
                if (lines[arm.first].tokens[k].text == "=>") {
                    arrow = k;
                    break;
                }
            }
            lines[arm.first].align_pad_before = arrow;
            lines[arm.first].align_pad_before_width = max_width - arm.second;
        }
    }
}

} // namespace

std::string format_source(const std::string& source) {
    std::vector<FmtLine> lines = scan_lines(source);

    join_open_braces(lines);
    join_else_lines(lines);
    collapse_for_true(lines);
    move_braces_after_chains(lines);
    expand_inline_blocks(lines);
    strip_variant_qualifiers(lines);
    collapse_empty_match_arms(lines);
    flatten_single_return_functions(lines);
    fold_long_function_signatures(lines);
    add_function_parameter_commas(lines);
    wrap_long_arrow_lines(lines);
    strip_declaration_colons(lines);
    align_declarations(lines);

    struct Braceless {
        std::string keyword;
        int header_orig = 0;
        int header_depth = 0;
        int base_depth = 0;
        bool arrow = false;
        bool body_started = false;
        bool body_braced = false;
        bool child_is_body = false;
        bool awaiting_else = false;
        bool header_open = false;
        int header_bracket = 0;
    };

    std::vector<Braceless> braceless;

    auto next_code_line_is_else = [&](size_t index) {
        for (size_t j = index + 1; j < lines.size(); j++) {
            if (lines[j].removed || lines[j].raw || !has_code(lines[j]))
                continue;
            return first_code_text(lines[j]) == "else";
        }
        return false;
    };

    auto finish_top = [&](size_t index) {
        if (braceless.empty())
            return;
        if (braceless.back().keyword == "if" && next_code_line_is_else(index)) {
            braceless.back().body_started = false;
            braceless.back().body_braced = false;
            braceless.back().awaiting_else = true;
            return;
        }
        bool propagate = braceless.back().child_is_body;
        braceless.pop_back();
        while (propagate && !braceless.empty()) {
            if (braceless.back().keyword == "if" && next_code_line_is_else(index)) {
                braceless.back().body_started = false;
                braceless.back().body_braced = false;
                braceless.back().awaiting_else = true;
                return;
            }
            propagate = braceless.back().child_is_body;
            braceless.pop_back();
        }
    };

    auto active_body_depth = [&]() {
        int count = 0;
        for (auto& ctx : braceless)
            if (ctx.body_started)
                count++;
        return count;
    };

    std::vector<std::string> output;
    int depth = 0;
    int bracket_depth = 0;
    bool previous_blank = false;

    for (size_t index = 0; index < lines.size(); index++) {
        auto& line = lines[index];
        if (line.removed)
            continue;

        bool blank = false;
        if (line.raw) {
            blank = line.tokens.empty() || line.tokens[0].text.empty();
        } else {
            blank = !has_code(line) &&
                    std::none_of(line.tokens.begin(), line.tokens.end(), [](const FmtToken& t) {
                        return t.kind == FmtToken::Kind::Comment;
                    });
        }
        if (blank) {
            if (!output.empty() && !previous_blank) {
                output.push_back("");
                previous_blank = true;
            }
            continue;
        }
        previous_blank = false;

        if (line.raw) {
            std::string text = line.tokens.empty() ? "" : line.tokens[0].text;
            int raw_depth = depth + active_body_depth();
            if (!braceless.empty() && !braceless.back().body_started &&
                !braceless.back().awaiting_else)
                raw_depth = braceless.back().header_depth + 1;
            output.push_back(rstrip(indent(raw_depth) + text));
            continue;
        }

        bool code_line = has_code(line);
        bool header_continuation = false;
        if (code_line && !braceless.empty() && !braceless.back().body_started &&
            !braceless.back().awaiting_else) {
            auto& ctx = braceless.back();
            if (!ctx.arrow && !line_starts_with(line, ":") &&
                (ctx.header_open || line_starts_header_continuation(line)))
                header_continuation = true;
        }
        bool started_body = false;
        bool else_line = false;
        bool discard_pending = false;
        size_t started_ctx_index = 0;

        if (code_line) {
            if (!braceless.empty() && braceless.back().awaiting_else) {
                if (first_code_text(line) == "else")
                    else_line = true;
                else
                    braceless.pop_back();
            }

            if (!else_line && !braceless.empty() && !braceless.back().body_started) {
                auto& ctx = braceless.back();
                if (line_starts_with(line, ":")) {
                    // Contract or invariant chain belonging to this header.
                } else if (is_brace_only(line)) {
                    discard_pending = true;
                } else if (header_continuation) {
                    // Still part of a multi-line if/for header.
                } else if (ctx.arrow || line.orig_col > ctx.header_orig) {
                    ctx.body_started = true;
                    ctx.base_depth = depth;
                    started_body = true;
                    started_ctx_index = braceless.size() - 1;
                } else {
                    braceless.pop_back();
                }
            }
        }

        int leading_closers = 0;
        size_t first_code = 0;
        bool have_first = false;
        for (size_t k = 0; k < line.tokens.size(); k++) {
            if (line.tokens[k].kind == FmtToken::Kind::Comment)
                break;
            if (!have_first) {
                first_code = k;
                have_first = true;
            }
            if (line.tokens[k].text == "}") {
                leading_closers++;
                continue;
            }
            break;
        }

        int continuation = bracket_depth;
        if (have_first) {
            size_t k = first_code;
            while (k < line.tokens.size() && line.tokens[k].kind != FmtToken::Kind::Comment &&
                   (line.tokens[k].text == ")" || line.tokens[k].text == "]")) {
                continuation--;
                k++;
            }
            const std::string& first = line.tokens[first_code].text;
            if (first == "." || first == "::" || is_operator(first))
                continuation = std::max(continuation, 1);
        }
        if (continuation < 0)
            continuation = 0;

        int line_depth = depth - leading_closers + continuation + active_body_depth();
        if (line_depth < 0)
            line_depth = 0;
        if (header_continuation && !braceless.empty()) {
            line_depth = braceless.back().header_depth + 1;
        } else if (line_starts_with(line, ":") && !braceless.empty() &&
                   !braceless.back().body_started) {
            line_depth = braceless.back().header_depth + 1;
        } else if (line_starts_with(line, ":")) {
            line_depth = depth + 1;
        }
        if (!code_line && !braceless.empty() && !braceless.back().body_started &&
            !braceless.back().awaiting_else)
            line_depth = braceless.back().header_depth + 1;

        std::string text =
            format_tokens(line.tokens, line.align_pad_after, line.align_pad_before, line.align_pad,
                          line.align_pad_before_width, std::max(bracket_depth, 0));
        output.push_back(rstrip(indent(line_depth) + text));

        for (auto& t : line.tokens)
            if (t.kind != FmtToken::Kind::Comment) {
                if (t.text == "{")
                    depth++;
                else if (t.text == "}")
                    depth--;
                else if (t.text == "(" || t.text == "[")
                    bracket_depth++;
                else if (t.text == ")" || t.text == "]")
                    bracket_depth--;
            }
        if (depth < 0)
            depth = 0;
        if (bracket_depth < 0)
            bracket_depth = 0;

        if (header_continuation && !braceless.empty()) {
            auto& ctx = braceless.back();
            ctx.header_open =
                bracket_depth > ctx.header_bracket || line_ends_header_continuation(line);
        }

        if (!code_line)
            continue;

        if (discard_pending) {
            if (braceless.back().child_is_body && braceless.size() >= 2)
                braceless[braceless.size() - 2].body_braced = true;
            braceless.pop_back();
        } else if (else_line) {
            if (has_code_token(line, "{")) {
                if (braceless.back().child_is_body && braceless.size() >= 2)
                    braceless[braceless.size() - 2].body_braced = true;
                braceless.pop_back();
            } else {
                bool else_if = second_code_text(line) == "if";
                auto& ctx = braceless.back();
                ctx.keyword = else_if ? "if" : "else";
                ctx.arrow = false;
                ctx.header_orig = line.orig_col;
                ctx.header_depth = line_depth;
                ctx.base_depth = depth;
                ctx.body_started = false;
                ctx.body_braced = false;
                ctx.awaiting_else = false;
                ctx.header_open =
                    !ctx.arrow &&
                    (bracket_delta(line) > 0 || line_ends_header_continuation(line));
                ctx.header_bracket = bracket_depth - bracket_delta(line);
            }
        } else if (is_braceless_header(line) && first_code_text(line) != "else") {
            Braceless ctx;
            ctx.keyword = is_control_line(line) ? first_code_text(line) : "arrow";
            ctx.arrow = last_code_text(line) == "=>";
            ctx.header_orig = line.orig_col;
            ctx.header_depth = line_depth;
            ctx.base_depth = depth;
            ctx.child_is_body = started_body;
            ctx.header_open =
                !ctx.arrow && (bracket_delta(line) > 0 || line_ends_header_continuation(line));
            ctx.header_bracket = bracket_depth - bracket_delta(line);
            braceless.push_back(ctx);
        }

        if (started_body && started_ctx_index < braceless.size() &&
            depth > braceless[started_ctx_index].base_depth)
            braceless[started_ctx_index].body_braced = true;

        if (!braceless.empty() && braceless.back().body_started) {
            auto& ctx = braceless.back();
            bool complete = false;
            if (ctx.body_braced) {
                complete = depth <= ctx.base_depth;
            } else if (depth <= ctx.base_depth && bracket_depth == 0) {
                std::string last = last_code_text(line);
                complete = last == "++" || last == "--" || (last != "," && !is_operator(last));
            }
            if (complete)
                finish_top(index);
        }
    }

    while (!output.empty() && output.back().empty())
        output.pop_back();

    if (output.empty())
        return "";

    std::string result;
    for (size_t i = 0; i < output.size(); i++) {
        if (i)
            result.push_back('\n');
        result += output[i];
    }
    result.push_back('\n');
    return result;
}

} // namespace haze
