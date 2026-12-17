#pragma once

// Lexer for ApexScript: line/column tracking, comments, numbers, strings and
// all operators used by the parser.

#include <string>
#include <vector>

#include "script/error.h"

namespace apex::script {

enum class TokenType : u8 {
    End = 0,
    Identifier,
    Number,
    String,
    Let,
    Var,
    Const,
    Fn,
    If,
    Else,
    While,
    For,
    Return,
    Break,
    Continue,
    True,
    False,
    Nil,
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Comma,
    Semicolon,
    Colon,
    Dot,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Assign,
    PlusAssign,
    MinusAssign,
    StarAssign,
    SlashAssign,
    PercentAssign,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    AndAnd,
    OrOr,
    Bang,
};

struct Token {
    TokenType type = TokenType::End;
    std::string text;
    f64 number = 0.0;
    i32 line = 1;
    i32 column = 1;
};

[[nodiscard]] const char *tokenTypeName(TokenType type) noexcept;

[[nodiscard]] bool tokenize(const char *source, const char *file,
                            std::vector<Token> &tokens, ScriptError &error);

} // namespace apex::script
