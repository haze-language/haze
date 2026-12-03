#include "haze.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>

namespace haze {

namespace {
class Lexer {
public:
    explicit Lexer(const std::string& src) : src_(src) {}

    std::vector<Token> run() {
        std::vector<Token> out;
        for (;;) {
            Token t = next();
            t.end = Pos{line_, col_};
            out.push_back(t);
            if (t.kind == Tok::End)
                break;
        }
        return out;
    }

private:
    const std::string& src_;
    size_t i_ = 0;
    int line_ = 1;
    int col_ = 1;

    char peek(size_t n = 0) const {
        return i_ + n < src_.size() ? src_[i_ + n] : '\0';
    }
    char take() {
        char c = peek();
        if (i_ < src_.size()) {
            i_++;
            if (c == '\n') {
                line_++;
                col_ = 1;
            } else {
                col_++;
            }
        }
        return c;
    }
    bool match(const char* s) {
        size_t n = std::char_traits<char>::length(s);
        if (src_.compare(i_, n, s) != 0)
            return false;
        for (size_t k = 0; k < n; k++)
            take();
        return true;
    }

    Token tok(Tok k, Pos p) {
        Token t;
        t.kind = k;
        t.pos = p;
        return t;
    }

    void skip_space() {
        for (;;) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') {
                take();
                continue;
            }
            if (c == '/' && peek(1) == '/') {
                while (peek() && peek() != '\n')
                    take();
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                take();
                take();
                while (peek() && !(peek() == '*' && peek(1) == '/'))
                    take();
                if (peek()) {
                    take();
                    take();
                }
                continue;
            }
            break;
        }
    }

    Token multiline_string(Pos p) {
        take();
        take();
        std::string s;
        bool first_line = true;
        for (;;) {
            if (!first_line)
                s.push_back('\n');
            first_line = false;
            while (peek() && peek() != '\n' && peek() != '\r')
                s.push_back(take());

            if (peek() == '\r') {
                take();
                if (peek() == '\n')
                    take();
            } else if (peek() == '\n') {
                take();
            } else {
                break;
            }

            while (peek() == ' ' || peek() == '\t')
                take();
            if (peek() == '\\' && peek(1) == '\\') {
                take();
                take();
                continue;
            }
            break;
        }
        Token t = tok(Tok::Str, p);
        t.text = std::move(s);
        return t;
    }

    Token interp_string(Pos p) {
        take();
        take();
        std::string out;
        int depth = 0;
        bool in_string = false;
        for (;;) {
            if (!peek())
                throw Error(p, "unterminated interpolated string");
            char c = peek();
            if (depth == 0) {
                if (c == '"') {
                    take();
                    break;
                }
                if (c == '\\') {
                    out.push_back(take());
                    if (peek())
                        out.push_back(take());
                    continue;
                }
                if (c == '{' && peek(1) == '{') {
                    out.push_back(take());
                    out.push_back(take());
                    continue;
                }
                if (c == '{') {
                    out.push_back(take());
                    depth = 1;
                    continue;
                }
                out.push_back(take());
                continue;
            }

            if (in_string) {
                if (c == '"') {
                    in_string = false;
                    out.push_back(take());
                    continue;
                }
                if (c == '\\') {
                    out.push_back(take());
                    if (peek())
                        out.push_back(take());
                    continue;
                }
                out.push_back(take());
                continue;
            }

            if (c == '"') {
                in_string = true;
                out.push_back(take());
                continue;
            }
            if (c == '{') {
                depth++;
                out.push_back(take());
                continue;
            }
            if (c == '}') {
                depth--;
                out.push_back(take());
                continue;
            }
            out.push_back(take());
        }
        Token t = tok(Tok::InterpStr, p);
        t.text = std::move(out);
        return t;
    }

    Token next() {
        skip_space();
        Pos p{line_, col_};
        char c = peek();
        if (!c)
            return tok(Tok::End, p);

        if (c == '\\' && peek(1) == '\\')
            return multiline_string(p);

        if (c == '$' && peek(1) == '"')
            return interp_string(p);

        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::string s;
            while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')
                s.push_back(take());
            Token t = tok(Tok::Ident, p);
            t.text = std::move(s);
            return t;
        }

        if (std::isdigit(static_cast<unsigned char>(c))) {
            std::string s;
            int base = 10;
            bool is_float = false;
            if (c == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
                s.push_back(take());
                s.push_back(take());
                base = 16;
                while (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_')
                    s.push_back(take());
            } else {
                while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')
                    s.push_back(take());
                if (peek() == '.' && peek(1) != '.') {
                    is_float = true;
                    s.push_back(take());
                    while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')
                        s.push_back(take());
                }
                if (peek() == 'e' || peek() == 'E') {
                    is_float = true;
                    s.push_back(take());
                    if (peek() == '+' || peek() == '-')
                        s.push_back(take());
                    if (!std::isdigit(static_cast<unsigned char>(peek())))
                        throw Error(p, "invalid floating-point literal");
                    while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')
                        s.push_back(take());
                }
            }
            std::string clean;
            for (char ch : s)
                if (ch != '_')
                    clean.push_back(ch);
            if (is_float) {
                errno = 0;
                char* end = nullptr;
                double v = std::strtod(clean.c_str(), &end);
                if (errno || !end || *end)
                    throw Error(p, "invalid floating-point literal");
                Token t = tok(Tok::Float, p);
                t.fval = v;
                return t;
            }
            errno = 0;
            char* end = nullptr;
            unsigned long long v = std::strtoull(clean.c_str(), &end, base);
            if (errno || !end || *end)
                throw Error(p, "invalid integer literal");
            Token t = tok(Tok::Int, p);
            t.ival = static_cast<long long>(v);
            t.uval = v;
            return t;
        }

        if (c == '"') {
            take();
            std::string s;
            while (peek() && peek() != '"') {
                char ch = take();
                if (ch != '\\') {
                    s.push_back(ch);
                    continue;
                }
                char e = take();
                switch (e) {
                case 'n':
                    s.push_back('\n');
                    break;
                case 't':
                    s.push_back('\t');
                    break;
                case 'r':
                    s.push_back('\r');
                    break;
                case '0':
                    s.push_back('\0');
                    break;
                case '\\':
                    s.push_back('\\');
                    break;
                case '"':
                    s.push_back('"');
                    break;
                case 'x': {
                    int v = 0;
                    for (int k = 0; k < 2; k++) {
                        char h = peek();
                        if (!std::isxdigit(static_cast<unsigned char>(h)))
                            throw Error(p, "invalid \\x escape");
                        take();
                        v = v * 16 + (std::isdigit(static_cast<unsigned char>(h))
                                          ? h - '0'
                                          : std::tolower(static_cast<unsigned char>(h)) - 'a' + 10);
                    }
                    s.push_back(static_cast<char>(v));
                    break;
                }
                case '\n':
                    break;
                default:
                    s.push_back(e);
                    break;
                }
            }
            if (peek() != '"')
                throw Error(p, "unterminated string literal");
            take();
            Token t = tok(Tok::Str, p);
            t.text = std::move(s);
            return t;
        }

        if (match("=>"))
            return tok(Tok::Arrow, p);
        if (match("=="))
            return tok(Tok::EqEq, p);
        if (match("!="))
            return tok(Tok::NotEq, p);
        if (match("<="))
            return tok(Tok::Le, p);
        if (match(">="))
            return tok(Tok::Ge, p);
        if (match("&&"))
            return tok(Tok::AndAnd, p);
        if (match("||"))
            return tok(Tok::OrOr, p);
        if (match("<<"))
            return tok(Tok::Shl, p);
        if (match(">>"))
            return tok(Tok::Shr, p);
        if (match("+="))
            return tok(Tok::PlusEq, p);
        if (match("-="))
            return tok(Tok::MinusEq, p);
        if (match("*="))
            return tok(Tok::StarEq, p);
        if (match("/="))
            return tok(Tok::SlashEq, p);
        if (match("%="))
            return tok(Tok::PercentEq, p);
        if (match("++"))
            return tok(Tok::PlusPlus, p);
        if (match("--"))
            return tok(Tok::MinusMinus, p);
        if (match(".."))
            return tok(Tok::DotDot, p);
        if (match("::"))
            return tok(Tok::ColonColon, p);

        take();
        switch (c) {
        case '+':
            return tok(Tok::Plus, p);
        case '-':
            return tok(Tok::Minus, p);
        case '*':
            return tok(Tok::Star, p);
        case '/':
            return tok(Tok::Slash, p);
        case '%':
            return tok(Tok::Percent, p);
        case '&':
            return tok(Tok::Amp, p);
        case '^':
            return tok(Tok::Caret, p);
        case '~':
            return tok(Tok::Tilde, p);
        case '=':
            return tok(Tok::Assign, p);
        case '.':
            return tok(Tok::Dot, p);
        case ',':
            return tok(Tok::Comma, p);
        case '(':
            return tok(Tok::LParen, p);
        case ')':
            return tok(Tok::RParen, p);
        case '{':
            return tok(Tok::LBrace, p);
        case '}':
            return tok(Tok::RBrace, p);
        case '[':
            return tok(Tok::LBracket, p);
        case ']':
            return tok(Tok::RBracket, p);
        case ':':
            return tok(Tok::Colon, p);
        case '|':
            return tok(Tok::Pipe, p);
        case '!':
            return tok(Tok::Bang, p);
        case '<':
            return tok(Tok::Lt, p);
        case '>':
            return tok(Tok::Gt, p);
        case '?':
            return tok(Tok::Question, p);
        case '@':
            return tok(Tok::At, p);
        default:
            throw Error(p, std::string("unexpected character '") + c + "'");
        }
    }
};
} // namespace

std::vector<Token> lex(const std::string& src) {
    return Lexer(src).run();
}

} // namespace haze
