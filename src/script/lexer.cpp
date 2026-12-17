#include "script/lexer.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace apex::script {

const char *tokenTypeName(TokenType type) noexcept
{
    switch (type) {
    case TokenType::End: return "end of file";
    case TokenType::Identifier: return "identifier";
    case TokenType::Number: return "number";
    case TokenType::String: return "string";
    case TokenType::Let: return "'let'";
    case TokenType::Var: return "'var'";
    case TokenType::Const: return "'const'";
    case TokenType::Fn: return "'fn'";
    case TokenType::If: return "'if'";
    case TokenType::Else: return "'else'";
    case TokenType::While: return "'while'";
    case TokenType::For: return "'for'";
    case TokenType::Return: return "'return'";
    case TokenType::Break: return "'break'";
    case TokenType::Continue: return "'continue'";
    case TokenType::True: return "'true'";
    case TokenType::False: return "'false'";
    case TokenType::Nil: return "'nil'";
    case TokenType::LParen: return "'('";
    case TokenType::RParen: return "')'";
    case TokenType::LBrace: return "'{'";
    case TokenType::RBrace: return "'}'";
    case TokenType::LBracket: return "'['";
    case TokenType::RBracket: return "']'";
    case TokenType::Comma: return "','";
    case TokenType::Semicolon: return "';'";
    case TokenType::Colon: return "':'";
    case TokenType::Dot: return "'.'";
    case TokenType::Plus: return "'+'";
    case TokenType::Minus: return "'-'";
    case TokenType::Star: return "'*'";
    case TokenType::Slash: return "'/'";
    case TokenType::Percent: return "'%'";
    case TokenType::Assign: return "'='";
    case TokenType::PlusAssign: return "'+='";
    case TokenType::MinusAssign: return "'-='";
    case TokenType::StarAssign: return "'*='";
    case TokenType::SlashAssign: return "'/='";
    case TokenType::PercentAssign: return "'%='";
    case TokenType::Equal: return "'=='";
    case TokenType::NotEqual: return "'!='";
    case TokenType::Less: return "'<'";
    case TokenType::LessEqual: return "'<='";
    case TokenType::Greater: return "'>'";
    case TokenType::GreaterEqual: return "'>='";
    case TokenType::AndAnd: return "'&&'";
    case TokenType::OrOr: return "'||'";
    case TokenType::Bang: return "'!'";
    }
    return "token";
}

namespace {

struct Keyword {
    const char *text;
    TokenType type;
};

const Keyword kKeywords[] = {
    {"let", TokenType::Let},       {"var", TokenType::Var},       {"const", TokenType::Const},
    {"fn", TokenType::Fn},         {"if", TokenType::If},         {"else", TokenType::Else},
    {"while", TokenType::While},   {"for", TokenType::For},       {"return", TokenType::Return},
    {"break", TokenType::Break},   {"continue", TokenType::Continue},
    {"true", TokenType::True},     {"false", TokenType::False},   {"nil", TokenType::Nil},
};

bool isIdentifierStart(char c) noexcept
{
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool isIdentifierChar(char c) noexcept
{
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

} // namespace

bool tokenize(const char *source, const char *file, std::vector<Token> &tokens,
              ScriptError &error)
{
    tokens.clear();
    if (source == nullptr) {
        setError(error, file, nullptr, 1, 1, "empty script source");
        return false;
    }
    const char *p = source;
    i32 line = 1;
    i32 column = 1;
    auto advance = [&]() noexcept -> char {
        const char c = *p++;
        if (c == '\n') {
            ++line;
            column = 1;
        } else if (c != '\0') {
            ++column;
        }
        return c;
    };
    while (*p != '\0') {
        const char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            (void)advance();
            continue;
        }
        if (c == '/' && p[1] == '/') {
            while (*p != '\0' && *p != '\n') {
                (void)advance();
            }
            continue;
        }
        if (c == '/' && p[1] == '*') {
            const i32 startLine = line;
            const i32 startColumn = column;
            (void)advance();
            (void)advance();
            bool closed = false;
            while (*p != '\0') {
                if (p[0] == '*' && p[1] == '/') {
                    (void)advance();
                    (void)advance();
                    closed = true;
                    break;
                }
                (void)advance();
            }
            if (!closed) {
                setError(error, file, nullptr, startLine, startColumn,
                         "unterminated block comment");
                return false;
            }
            continue;
        }
        const i32 tokenLine = line;
        const i32 tokenColumn = column;
        if (isIdentifierStart(c)) {
            std::string text;
            while (isIdentifierChar(*p)) {
                text.push_back(advance());
            }
            TokenType type = TokenType::Identifier;
            for (const Keyword &keyword : kKeywords) {
                if (text == keyword.text) {
                    type = keyword.type;
                    break;
                }
            }
            tokens.push_back(Token{type, text, 0.0, tokenLine, tokenColumn});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
            std::string text;
            while (std::isdigit(static_cast<unsigned char>(*p)) != 0) {
                text.push_back(advance());
            }
            if (*p == '.' && std::isdigit(static_cast<unsigned char>(p[1])) != 0) {
                text.push_back(advance());
                while (std::isdigit(static_cast<unsigned char>(*p)) != 0) {
                    text.push_back(advance());
                }
            }
            if (*p == 'e' || *p == 'E') {
                const char *saved = p;
                i32 savedLine = line;
                i32 savedColumn = column;
                std::string exponent;
                exponent.push_back(advance());
                if (*p == '+' || *p == '-') {
                    exponent.push_back(advance());
                }
                if (std::isdigit(static_cast<unsigned char>(*p)) == 0) {
                    p = saved;
                    line = savedLine;
                    column = savedColumn;
                } else {
                    while (std::isdigit(static_cast<unsigned char>(*p)) != 0) {
                        exponent.push_back(advance());
                    }
                    text += exponent;
                }
            }
            char *end = nullptr;
            const f64 value = std::strtod(text.c_str(), &end);
            if (end == nullptr || *end != '\0' || !std::isfinite(value)) {
                setError(error, file, nullptr, tokenLine, tokenColumn,
                         "invalid number literal '" + text + "'");
                return false;
            }
            tokens.push_back(Token{TokenType::Number, text, value, tokenLine, tokenColumn});
            continue;
        }
        if (c == '"') {
            (void)advance();
            std::string text;
            bool closed = false;
            while (*p != '\0') {
                char ch = advance();
                if (ch == '"') {
                    closed = true;
                    break;
                }
                if (ch == '\n') {
                    setError(error, file, nullptr, tokenLine, tokenColumn,
                             "unterminated string literal");
                    return false;
                }
                if (ch == '\\') {
                    if (*p == '\0') {
                        break;
                    }
                    const char escaped = advance();
                    switch (escaped) {
                    case 'n': text.push_back('\n'); break;
                    case 't': text.push_back('\t'); break;
                    case 'r': text.push_back('\r'); break;
                    case '\\': text.push_back('\\'); break;
                    case '"': text.push_back('"'); break;
                    case '0': text.push_back('\0'); break;
                    default:
                        setError(error, file, nullptr, line, column - 1,
                                 std::string("invalid escape sequence '\\") + escaped + "'");
                        return false;
                    }
                } else {
                    text.push_back(ch);
                }
            }
            if (!closed) {
                setError(error, file, nullptr, tokenLine, tokenColumn,
                         "unterminated string literal");
                return false;
            }
            tokens.push_back(Token{TokenType::String, text, 0.0, tokenLine, tokenColumn});
            continue;
        }
        auto push = [&](TokenType type, const char *text, u32 length) {
            (void)advance();
            if (length == 2) {
                (void)advance();
            }
            tokens.push_back(Token{type, std::string(text, length), 0.0, tokenLine, tokenColumn});
        };
        switch (c) {
        case '(': push(TokenType::LParen, "(", 1); break;
        case ')': push(TokenType::RParen, ")", 1); break;
        case '{': push(TokenType::LBrace, "{", 1); break;
        case '}': push(TokenType::RBrace, "}", 1); break;
        case '[': push(TokenType::LBracket, "[", 1); break;
        case ']': push(TokenType::RBracket, "]", 1); break;
        case ',': push(TokenType::Comma, ",", 1); break;
        case ';': push(TokenType::Semicolon, ";", 1); break;
        case ':': push(TokenType::Colon, ":", 1); break;
        case '.': push(TokenType::Dot, ".", 1); break;
        case '+':
            if (p[1] == '=') push(TokenType::PlusAssign, "+=", 2);
            else push(TokenType::Plus, "+", 1);
            break;
        case '-':
            if (p[1] == '=') push(TokenType::MinusAssign, "-=", 2);
            else push(TokenType::Minus, "-", 1);
            break;
        case '*':
            if (p[1] == '=') push(TokenType::StarAssign, "*=", 2);
            else push(TokenType::Star, "*", 1);
            break;
        case '/':
            if (p[1] == '=') push(TokenType::SlashAssign, "/=", 2);
            else push(TokenType::Slash, "/", 1);
            break;
        case '%':
            if (p[1] == '=') push(TokenType::PercentAssign, "%=", 2);
            else push(TokenType::Percent, "%", 1);
            break;
        case '=':
            if (p[1] == '=') push(TokenType::Equal, "==", 2);
            else push(TokenType::Assign, "=", 1);
            break;
        case '!':
            if (p[1] == '=') push(TokenType::NotEqual, "!=", 2);
            else push(TokenType::Bang, "!", 1);
            break;
        case '<':
            if (p[1] == '=') push(TokenType::LessEqual, "<=", 2);
            else push(TokenType::Less, "<", 1);
            break;
        case '>':
            if (p[1] == '=') push(TokenType::GreaterEqual, ">=", 2);
            else push(TokenType::Greater, ">", 1);
            break;
        case '&':
            if (p[1] == '&') {
                push(TokenType::AndAnd, "&&", 2);
            } else {
                setError(error, file, nullptr, tokenLine, tokenColumn,
                         "unexpected character '&' (use '&&')");
                return false;
            }
            break;
        case '|':
            if (p[1] == '|') {
                push(TokenType::OrOr, "||", 2);
            } else {
                setError(error, file, nullptr, tokenLine, tokenColumn,
                         "unexpected character '|' (use '||')");
                return false;
            }
            break;
        default: {
            char text[8];
            std::snprintf(text, sizeof(text), "'%c'", c);
            setError(error, file, nullptr, tokenLine, tokenColumn,
                     std::string("unexpected character ") + text);
            return false;
        }
        }
    }
    tokens.push_back(Token{TokenType::End, "", 0.0, line, column});
    return true;
}

} // namespace apex::script
