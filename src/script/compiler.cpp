#include "script/compiler.h"

#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "script/bindings.h"
#include "script/lexer.h"

namespace apex::script {

const char *opName(Op op) noexcept
{
    switch (op) {
    case Op::LoadConst: return "load_const";
    case Op::LoadNil: return "load_nil";
    case Op::LoadTrue: return "load_true";
    case Op::LoadFalse: return "load_false";
    case Op::LoadLocal: return "load_local";
    case Op::StoreLocal: return "store_local";
    case Op::LoadGlobal: return "load_global";
    case Op::StoreGlobal: return "store_global";
    case Op::Pop: return "pop";
    case Op::Dup: return "dup";
    case Op::Dup2: return "dup2";
    case Op::GetField: return "get_field";
    case Op::SetField: return "set_field";
    case Op::GetIndex: return "get_index";
    case Op::SetIndex: return "set_index";
    case Op::NewTable: return "new_table";
    case Op::ArrayAppend: return "array_append";
    case Op::TableFieldSet: return "table_field_set";
    case Op::TableIndexSet: return "table_index_set";
    case Op::Add: return "add";
    case Op::Sub: return "sub";
    case Op::Mul: return "mul";
    case Op::Div: return "div";
    case Op::Mod: return "mod";
    case Op::Neg: return "neg";
    case Op::Not: return "not";
    case Op::Equal: return "equal";
    case Op::NotEqual: return "not_equal";
    case Op::Less: return "less";
    case Op::LessEqual: return "less_equal";
    case Op::Greater: return "greater";
    case Op::GreaterEqual: return "greater_equal";
    case Op::Jump: return "jump";
    case Op::JumpIfFalse: return "jump_if_false";
    case Op::JumpIfFalseKeep: return "jump_if_false_keep";
    case Op::JumpIfTrueKeep: return "jump_if_true_keep";
    case Op::Call: return "call";
    case Op::CallBuiltin: return "call_builtin";
    case Op::Return: return "return";
    case Op::ReturnNil: return "return_nil";
    }
    return "?";
}

namespace {

// ---------------------------------------------------------------------------
// AST
// ---------------------------------------------------------------------------

struct Expr {
    enum class Kind : u8 {
        Nil,
        Bool,
        Number,
        String,
        Variable,
        Unary,
        Binary,
        Logical,
        Call,
        Member,
        Index,
        Table,
        Array,
    };
    struct Entry {
        std::string key;
        Expr *keyExpr = nullptr;
        Expr *value = nullptr;
        bool arrayElement = false;
    };

    Kind kind = Kind::Nil;
    i32 line = 0;
    i32 column = 0;
    bool boolean = false;
    f64 number = 0.0;
    std::string text;
    Expr *left = nullptr;
    Expr *right = nullptr;
    std::vector<Expr *> args;
    std::vector<Entry> entries;
};

struct Stmt {
    enum class Kind : u8 {
        Let,
        Expr,
        Assign,
        If,
        While,
        For,
        Return,
        Break,
        Continue,
        Block,
        Fn,
    };
    enum class Target : u8 { Variable, Member, Index };

    Kind kind = Kind::Expr;
    i32 line = 0;
    i32 column = 0;
    bool isConst = false;
    std::string name;
    Expr *expr = nullptr;
    Target target = Target::Variable;
    std::string field;
    Expr *object = nullptr;
    Expr *index = nullptr;
    std::string op;
    Stmt *thenBranch = nullptr;
    Stmt *elseBranch = nullptr;
    Stmt *bodyBlock = nullptr;
    Stmt *init = nullptr;
    Stmt *step = nullptr;
    std::vector<Stmt *> body;
    std::vector<std::string> params;
};

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

class Parser {
public:
    Parser(const std::vector<Token> &tokens, const char *file, ScriptError &error)
        : tokens_(tokens), file_(file), error_(error)
    {
    }

    bool parseProgram(std::vector<Stmt *> &out)
    {
        while (!check(TokenType::End) && !failed_) {
            Stmt *stmt = parseTopLevel();
            if (stmt != nullptr) {
                out.push_back(stmt);
            }
        }
        return !failed_;
    }

private:
    const Token &peek(u32 offset = 0) const noexcept
    {
        const usize index = pos_ + offset;
        return index < tokens_.size() ? tokens_[index] : tokens_.back();
    }

    bool check(TokenType type) const noexcept { return peek().type == type; }

    const Token &advance() noexcept
    {
        if (pos_ < tokens_.size()) {
            return tokens_[pos_++];
        }
        return tokens_.back();
    }

    bool match(TokenType type) noexcept
    {
        if (!check(type)) {
            return false;
        }
        (void)advance();
        return true;
    }

    bool expect(TokenType type, const char *what)
    {
        if (check(type)) {
            (void)advance();
            return true;
        }
        return fail(peek(), std::string("expected ") + what + ", got " +
                              tokenTypeName(peek().type));
    }

    bool fail(const Token &token, const std::string &message)
    {
        if (!failed_) {
            setError(error_, file_, nullptr, token.line, token.column, message);
            failed_ = true;
        }
        return false;
    }

    Expr *newExpr(Expr::Kind kind, const Token &token)
    {
        auto expr = std::make_unique<Expr>();
        expr->kind = kind;
        expr->line = token.line;
        expr->column = token.column;
        Expr *ptr = expr.get();
        exprs_.push_back(std::move(expr));
        return ptr;
    }

    Stmt *newStmt(Stmt::Kind kind, const Token &token)
    {
        auto stmt = std::make_unique<Stmt>();
        stmt->kind = kind;
        stmt->line = token.line;
        stmt->column = token.column;
        Stmt *ptr = stmt.get();
        stmts_.push_back(std::move(stmt));
        return ptr;
    }

    Stmt *parseTopLevel()
    {
        if (match(TokenType::Fn)) {
            return parseFunction(peek());
        }
        if (check(TokenType::Let) || check(TokenType::Var) || check(TokenType::Const)) {
            const Token keyword = advance();
            return parseDeclaration(keyword);
        }
        (void)fail(peek(), "top-level only allows 'let', 'const' and 'fn' declarations");
        return nullptr;
    }

    Stmt *parseFunction(const Token &keyword)
    {
        Stmt *stmt = newStmt(Stmt::Kind::Fn, keyword);
        if (!expect(TokenType::Identifier, "function name")) {
            return nullptr;
        }
        stmt->name = tokens_[pos_ - 1].text;
        if (!expect(TokenType::LParen, "'(' after function name")) {
            return nullptr;
        }
        if (!check(TokenType::RParen)) {
            do {
                if (!expect(TokenType::Identifier, "parameter name")) {
                    return nullptr;
                }
                stmt->params.push_back(tokens_[pos_ - 1].text);
            } while (match(TokenType::Comma));
        }
        if (!expect(TokenType::RParen, "')' after parameters")) {
            return nullptr;
        }
        if (!expect(TokenType::LBrace, "'{' before function body")) {
            return nullptr;
        }
        stmt->body = parseBlockBody();
        if (failed_) {
            return nullptr;
        }
        if (!expect(TokenType::RBrace, "'}' after function body")) {
            return nullptr;
        }
        return stmt;
    }

    Stmt *parseDeclaration(const Token &keyword)
    {
        Stmt *stmt = newStmt(Stmt::Kind::Let, keyword);
        stmt->isConst = keyword.type == TokenType::Const;
        if (!expect(TokenType::Identifier, "variable name")) {
            return nullptr;
        }
        stmt->name = tokens_[pos_ - 1].text;
        if (match(TokenType::Assign)) {
            stmt->expr = parseExpression();
            if (stmt->expr == nullptr) {
                return nullptr;
            }
        }
        if (!expect(TokenType::Semicolon, "';' after declaration")) {
            return nullptr;
        }
        return stmt;
    }

    std::vector<Stmt *> parseBlockBody()
    {
        std::vector<Stmt *> body;
        while (!check(TokenType::RBrace) && !check(TokenType::End) && !failed_) {
            Stmt *stmt = parseStatement();
            if (stmt != nullptr) {
                body.push_back(stmt);
            }
        }
        if (check(TokenType::End) && !failed_) {
            (void)fail(peek(), "unterminated block, expected '}'");
        }
        return body;
    }

    Stmt *parseBlock()
    {
        const Token start = peek();
        if (!expect(TokenType::LBrace, "'{'")) {
            return nullptr;
        }
        Stmt *stmt = newStmt(Stmt::Kind::Block, start);
        stmt->body = parseBlockBody();
        if (!expect(TokenType::RBrace, "'}'")) {
            return nullptr;
        }
        return stmt;
    }

    Stmt *parseStatement()
    {
        if (check(TokenType::Let) || check(TokenType::Var) || check(TokenType::Const)) {
            const Token keyword = advance();
            return parseDeclaration(keyword);
        }
        if (match(TokenType::If)) {
            return parseIf(tokens_[pos_ - 1]);
        }
        if (match(TokenType::While)) {
            return parseWhile(tokens_[pos_ - 1]);
        }
        if (match(TokenType::For)) {
            return parseFor(tokens_[pos_ - 1]);
        }
        if (match(TokenType::Return)) {
            const Token keyword = tokens_[pos_ - 1];
            Stmt *stmt = newStmt(Stmt::Kind::Return, keyword);
            if (!check(TokenType::Semicolon)) {
                stmt->expr = parseExpression();
                if (stmt->expr == nullptr) {
                    return nullptr;
                }
            }
            if (!expect(TokenType::Semicolon, "';' after return")) {
                return nullptr;
            }
            return stmt;
        }
        if (match(TokenType::Break)) {
            const Token keyword = tokens_[pos_ - 1];
            if (!expect(TokenType::Semicolon, "';' after break")) {
                return nullptr;
            }
            return newStmt(Stmt::Kind::Break, keyword);
        }
        if (match(TokenType::Continue)) {
            const Token keyword = tokens_[pos_ - 1];
            if (!expect(TokenType::Semicolon, "';' after continue")) {
                return nullptr;
            }
            return newStmt(Stmt::Kind::Continue, keyword);
        }
        if (match(TokenType::Fn)) {
            (void)fail(tokens_[pos_ - 1], "functions must be declared at the top level");
            return nullptr;
        }
        if (check(TokenType::LBrace)) {
            return parseBlock();
        }
        return parseSimpleStatement(true);
    }

    Stmt *parseIf(const Token &keyword)
    {
        Stmt *stmt = newStmt(Stmt::Kind::If, keyword);
        if (!expect(TokenType::LParen, "'(' after 'if'")) {
            return nullptr;
        }
        stmt->expr = parseExpression();
        if (stmt->expr == nullptr) {
            return nullptr;
        }
        if (!expect(TokenType::RParen, "')' after condition")) {
            return nullptr;
        }
        stmt->thenBranch = parseBlock();
        if (stmt->thenBranch == nullptr) {
            return nullptr;
        }
        if (match(TokenType::Else)) {
            if (match(TokenType::If)) {
                stmt->elseBranch = parseIf(tokens_[pos_ - 1]);
            } else {
                stmt->elseBranch = parseBlock();
            }
        }
        return stmt;
    }

    Stmt *parseWhile(const Token &keyword)
    {
        Stmt *stmt = newStmt(Stmt::Kind::While, keyword);
        if (!expect(TokenType::LParen, "'(' after 'while'")) {
            return nullptr;
        }
        stmt->expr = parseExpression();
        if (stmt->expr == nullptr) {
            return nullptr;
        }
        if (!expect(TokenType::RParen, "')' after condition")) {
            return nullptr;
        }
        stmt->bodyBlock = parseBlock();
        return stmt->bodyBlock != nullptr ? stmt : nullptr;
    }

    Stmt *parseFor(const Token &keyword)
    {
        Stmt *stmt = newStmt(Stmt::Kind::For, keyword);
        if (!expect(TokenType::LParen, "'(' after 'for'")) {
            return nullptr;
        }
        if (!check(TokenType::Semicolon)) {
            if (check(TokenType::Let) || check(TokenType::Var) || check(TokenType::Const)) {
                const Token declKeyword = advance();
                stmt->init = parseDeclaration(declKeyword);
                if (stmt->init == nullptr) {
                    return nullptr;
                }
            } else {
                stmt->init = parseSimpleStatement(true);
                if (stmt->init == nullptr) {
                    return nullptr;
                }
            }
        } else {
            (void)advance();
        }
        if (!check(TokenType::Semicolon)) {
            stmt->expr = parseExpression();
            if (stmt->expr == nullptr) {
                return nullptr;
            }
        }
        if (!expect(TokenType::Semicolon, "';' after for condition")) {
            return nullptr;
        }
        if (!check(TokenType::RParen)) {
            stmt->step = parseSimpleStatement(false);
            if (stmt->step == nullptr) {
                return nullptr;
            }
        }
        if (!expect(TokenType::RParen, "')' after for step")) {
            return nullptr;
        }
        stmt->bodyBlock = parseBlock();
        return stmt->bodyBlock != nullptr ? stmt : nullptr;
    }

    Stmt *parseSimpleStatement(bool consumeSemicolon)
    {
        const Token start = peek();
        Expr *first = parseExpression();
        if (first == nullptr) {
            return nullptr;
        }
        TokenType next = peek().type;
        const bool assignment = next == TokenType::Assign || next == TokenType::PlusAssign ||
                                next == TokenType::MinusAssign || next == TokenType::StarAssign ||
                                next == TokenType::SlashAssign || next == TokenType::PercentAssign;
        if (assignment) {
            const Token opToken = advance();
            if (first->kind != Expr::Kind::Variable && first->kind != Expr::Kind::Member &&
                first->kind != Expr::Kind::Index) {
                (void)fail(opToken, "invalid assignment target");
                return nullptr;
            }
            Expr *rhs = parseExpression();
            if (rhs == nullptr) {
                return nullptr;
            }
            if (consumeSemicolon && !expect(TokenType::Semicolon, "';' after assignment")) {
                return nullptr;
            }
            Stmt *stmt = newStmt(Stmt::Kind::Assign, start);
            stmt->op = opToken.text;
            stmt->expr = rhs;
            if (first->kind == Expr::Kind::Variable) {
                stmt->target = Stmt::Target::Variable;
                stmt->name = first->text;
            } else if (first->kind == Expr::Kind::Member) {
                stmt->target = Stmt::Target::Member;
                stmt->object = first->left;
                stmt->field = first->text;
            } else {
                stmt->target = Stmt::Target::Index;
                stmt->object = first->left;
                stmt->index = first->right;
            }
            return stmt;
        }
        if (consumeSemicolon && !expect(TokenType::Semicolon, "';' after expression")) {
            return nullptr;
        }
        Stmt *stmt = newStmt(Stmt::Kind::Expr, start);
        stmt->expr = first;
        return stmt;
    }

    Expr *parseExpression() { return parseOr(); }

    Expr *parseOr()
    {
        Expr *left = parseAnd();
        while (left != nullptr && match(TokenType::OrOr)) {
            const Token op = tokens_[pos_ - 1];
            Expr *right = parseAnd();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Logical, op);
            node->text = "||";
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseAnd()
    {
        Expr *left = parseEquality();
        while (left != nullptr && match(TokenType::AndAnd)) {
            const Token op = tokens_[pos_ - 1];
            Expr *right = parseEquality();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Logical, op);
            node->text = "&&";
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseEquality()
    {
        Expr *left = parseComparison();
        while (left != nullptr && (check(TokenType::Equal) || check(TokenType::NotEqual))) {
            const Token op = advance();
            Expr *right = parseComparison();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Binary, op);
            node->text = op.type == TokenType::Equal ? "==" : "!=";
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseComparison()
    {
        Expr *left = parseTerm();
        while (left != nullptr &&
               (check(TokenType::Less) || check(TokenType::LessEqual) ||
                check(TokenType::Greater) || check(TokenType::GreaterEqual))) {
            const Token op = advance();
            Expr *right = parseTerm();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Binary, op);
            node->text = op.text;
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseTerm()
    {
        Expr *left = parseFactor();
        while (left != nullptr && (check(TokenType::Plus) || check(TokenType::Minus))) {
            const Token op = advance();
            Expr *right = parseFactor();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Binary, op);
            node->text = op.text;
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseFactor()
    {
        Expr *left = parseUnary();
        while (left != nullptr &&
               (check(TokenType::Star) || check(TokenType::Slash) || check(TokenType::Percent))) {
            const Token op = advance();
            Expr *right = parseUnary();
            if (right == nullptr) {
                return nullptr;
            }
            Expr *node = newExpr(Expr::Kind::Binary, op);
            node->text = op.text;
            node->left = left;
            node->right = right;
            left = node;
        }
        return left;
    }

    Expr *parseUnary()
    {
        if (check(TokenType::Bang) || check(TokenType::Minus) || check(TokenType::Plus)) {
            const Token op = advance();
            Expr *operand = parseUnary();
            if (operand == nullptr) {
                return nullptr;
            }
            if (op.type == TokenType::Plus) {
                return operand;
            }
            Expr *node = newExpr(Expr::Kind::Unary, op);
            node->text = op.text;
            node->left = operand;
            return node;
        }
        return parsePostfix();
    }

    Expr *parsePostfix()
    {
        Expr *expr = parsePrimary();
        while (expr != nullptr && !failed_) {
            if (match(TokenType::LParen)) {
                const Token paren = tokens_[pos_ - 1];
                std::vector<Expr *> args;
                if (!check(TokenType::RParen)) {
                    do {
                        Expr *arg = parseExpression();
                        if (arg == nullptr) {
                            return nullptr;
                        }
                        args.push_back(arg);
                    } while (match(TokenType::Comma));
                }
                if (!expect(TokenType::RParen, "')' after arguments")) {
                    return nullptr;
                }
                std::string callee;
                if (expr->kind == Expr::Kind::Variable) {
                    callee = expr->text;
                } else if (expr->kind == Expr::Kind::Member && expr->left != nullptr &&
                           expr->left->kind == Expr::Kind::Variable) {
                    callee = expr->left->text + "." + expr->text;
                } else {
                    (void)fail(paren, "expression is not callable");
                    return nullptr;
                }
                Expr *call = newExpr(Expr::Kind::Call, paren);
                call->line = expr->kind == Expr::Kind::Member && expr->left != nullptr
                                 ? expr->left->line
                                 : expr->line;
                call->column = expr->kind == Expr::Kind::Member && expr->left != nullptr
                                   ? expr->left->column
                                   : expr->column;
                call->text = callee;
                call->args = std::move(args);
                expr = call;
            } else if (match(TokenType::Dot)) {
                const Token dot = tokens_[pos_ - 1];
                if (!expect(TokenType::Identifier, "field name after '.'")) {
                    return nullptr;
                }
                Expr *member = newExpr(Expr::Kind::Member, dot);
                member->left = expr;
                member->text = tokens_[pos_ - 1].text;
                expr = member;
            } else if (match(TokenType::LBracket)) {
                const Token bracket = tokens_[pos_ - 1];
                Expr *index = parseExpression();
                if (index == nullptr) {
                    return nullptr;
                }
                if (!expect(TokenType::RBracket, "']' after index")) {
                    return nullptr;
                }
                Expr *node = newExpr(Expr::Kind::Index, bracket);
                node->left = expr;
                node->right = index;
                expr = node;
            } else {
                break;
            }
        }
        return expr;
    }

    Expr *parseTable(const Token &start)
    {
        Expr *table = newExpr(Expr::Kind::Table, start);
        while (!check(TokenType::RBrace) && !check(TokenType::End) && !failed_) {
            Expr::Entry entry;
            if (peek().type == TokenType::Identifier && peek(1).type == TokenType::Colon) {
                entry.key = advance().text;
                (void)advance();
                entry.value = parseExpression();
            } else if (peek().type == TokenType::String && peek(1).type == TokenType::Colon) {
                entry.key = advance().text;
                (void)advance();
                entry.value = parseExpression();
            } else if (match(TokenType::LBracket)) {
                entry.keyExpr = parseExpression();
                if (entry.keyExpr == nullptr) {
                    return nullptr;
                }
                if (!expect(TokenType::RBracket, "']' after table key")) {
                    return nullptr;
                }
                if (!expect(TokenType::Colon, "':' after table key")) {
                    return nullptr;
                }
                entry.value = parseExpression();
            } else {
                entry.arrayElement = true;
                entry.value = parseExpression();
            }
            if (entry.value == nullptr) {
                return nullptr;
            }
            table->entries.push_back(std::move(entry));
            if (!match(TokenType::Comma) && !match(TokenType::Semicolon)) {
                break;
            }
        }
        if (!expect(TokenType::RBrace, "'}' after table literal")) {
            return nullptr;
        }
        return table;
    }

    Expr *parseArray(const Token &start)
    {
        Expr *array = newExpr(Expr::Kind::Array, start);
        if (!check(TokenType::RBracket)) {
            do {
                if (check(TokenType::RBracket)) {
                    break;
                }
                Expr *value = parseExpression();
                if (value == nullptr) {
                    return nullptr;
                }
                Expr::Entry entry;
                entry.arrayElement = true;
                entry.value = value;
                array->entries.push_back(std::move(entry));
            } while (match(TokenType::Comma));
        }
        if (!expect(TokenType::RBracket, "']' after array literal")) {
            return nullptr;
        }
        return array;
    }

    Expr *parsePrimary()
    {
        const Token token = advance();
        switch (token.type) {
        case TokenType::Number: {
            Expr *expr = newExpr(Expr::Kind::Number, token);
            expr->number = token.number;
            return expr;
        }
        case TokenType::String: {
            Expr *expr = newExpr(Expr::Kind::String, token);
            expr->text = token.text;
            return expr;
        }
        case TokenType::True:
        case TokenType::False: {
            Expr *expr = newExpr(Expr::Kind::Bool, token);
            expr->boolean = token.type == TokenType::True;
            return expr;
        }
        case TokenType::Nil:
            return newExpr(Expr::Kind::Nil, token);
        case TokenType::Identifier: {
            Expr *expr = newExpr(Expr::Kind::Variable, token);
            expr->text = token.text;
            return expr;
        }
        case TokenType::LParen: {
            Expr *inner = parseExpression();
            if (inner == nullptr) {
                return nullptr;
            }
            if (!expect(TokenType::RParen, "')'")) {
                return nullptr;
            }
            return inner;
        }
        case TokenType::LBrace:
            return parseTable(token);
        case TokenType::LBracket:
            return parseArray(token);
        default:
            (void)fail(token, std::string("unexpected ") + tokenTypeName(token.type) +
                                 " in expression");
            return nullptr;
        }
    }

    const std::vector<Token> &tokens_;
    const char *file_ = "";
    ScriptError &error_;
    usize pos_ = 0;
    bool failed_ = false;
    std::vector<std::unique_ptr<Expr>> exprs_;
    std::vector<std::unique_ptr<Stmt>> stmts_;
};

// ---------------------------------------------------------------------------
// Bytecode compiler
// ---------------------------------------------------------------------------

class Compiler {
public:
    Compiler(const std::vector<Stmt *> &topLevel, const char *file, Program &program,
             ScriptError &error)
        : topLevel_(topLevel), file_(file), program_(program), error_(error)
    {
    }

    bool compile()
    {
        if (!collectSymbols()) {
            return false;
        }
        current_ = &program_.init;
        current_->name = "<init>";
        current_->arity = 0;
        locals_.clear();
        nextSlot_ = 0;
        scopeDepth_ = 0;
        loops_.clear();
        for (Stmt *stmt : topLevel_) {
            if (stmt->kind == Stmt::Kind::Fn) {
                if (!compileFunction(*stmt)) {
                    return false;
                }
                current_ = &program_.init;
                locals_.clear();
                nextSlot_ = 0;
                scopeDepth_ = 0;
                loops_.clear();
            } else {
                const i32 global = findGlobal(stmt->name);
                if (global < 0) {
                    return fail(stmt->line, stmt->column, "internal: missing global");
                }
                if (stmt->expr != nullptr) {
                    if (!compileExpr(*stmt->expr)) {
                        return false;
                    }
                } else {
                    emit(Op::LoadNil, 0, 0, stmt->line, stmt->column);
                }
                emit(Op::StoreGlobal, static_cast<u32>(global), 0, stmt->line, stmt->column);
            }
        }
        emit(Op::ReturnNil, 0, 0, 1, 1);
        current_->localCount = 0;
        return !failed_;
    }

private:
    struct Local {
        std::string name;
        u32 depth = 0;
        bool isConst = false;
        u32 slot = 0;
    };

    struct LoopContext {
        bool isFor = false;
        usize continueTarget = 0;
        std::vector<usize> breaks;
        std::vector<usize> continues;
    };

    bool fail(i32 line, i32 column, const std::string &message)
    {
        if (!failed_) {
            setError(error_, file_, current_ != nullptr ? current_->name.c_str() : nullptr,
                     line, column, message);
            failed_ = true;
        }
        return false;
    }

    bool collectSymbols()
    {
        for (Stmt *stmt : topLevel_) {
            if (stmt->kind == Stmt::Kind::Fn) {
                if (isReservedName(stmt->name.c_str(), static_cast<u32>(stmt->name.size()))) {
                    return fail(stmt->line, stmt->column,
                                "reserved name '" + stmt->name + "' cannot be a function");
                }
                if (findFunction(stmt->name) >= 0) {
                    return fail(stmt->line, stmt->column,
                                "duplicate function '" + stmt->name + "'");
                }
                Function function;
                function.name = stmt->name;
                function.arity = static_cast<u32>(stmt->params.size());
                function.line = stmt->line;
                function.column = stmt->column;
                program_.functions.push_back(std::move(function));
            } else if (stmt->kind == Stmt::Kind::Let) {
                if (isReservedName(stmt->name.c_str(), static_cast<u32>(stmt->name.size()))) {
                    return fail(stmt->line, stmt->column,
                                "reserved name '" + stmt->name + "' cannot be a variable");
                }
                if (findGlobal(stmt->name) >= 0) {
                    return fail(stmt->line, stmt->column,
                                "duplicate global '" + stmt->name + "'");
                }
                program_.globalNames.push_back(stmt->name);
                program_.globalConst.push_back(stmt->isConst ? 1u : 0u);
            }
        }
        return true;
    }

    i32 findFunction(const std::string &name) const noexcept
    {
        for (usize i = 0; i < program_.functions.size(); ++i) {
            if (program_.functions[i].name == name) {
                return static_cast<i32>(i);
            }
        }
        return -1;
    }

    i32 findGlobal(const std::string &name) const noexcept
    {
        for (usize i = 0; i < program_.globalNames.size(); ++i) {
            if (program_.globalNames[i] == name) {
                return static_cast<i32>(i);
            }
        }
        return -1;
    }

    i32 findLocal(const std::string &name) const noexcept
    {
        for (usize i = locals_.size(); i > 0; --i) {
            if (locals_[i - 1u].name == name) {
                return static_cast<i32>(i - 1u);
            }
        }
        return -1;
    }

    usize emit(Op op, u32 a = 0, u32 b = 0, i32 line = 0, i32 column = 0)
    {
        Instruction instruction;
        instruction.op = op;
        instruction.a = a;
        instruction.b = b;
        instruction.line = line;
        instruction.column = column;
        current_->code.push_back(instruction);
        return current_->code.size() - 1u;
    }

    usize emitJump(Op op, i32 line, i32 column) { return emit(op, 0, 0, line, column); }

    void patch(usize index, usize target)
    {
        if (index < current_->code.size()) {
            current_->code[index].a = static_cast<u32>(target);
        }
    }

    void beginScope() noexcept { ++scopeDepth_; }

    void endScope() noexcept
    {
        while (!locals_.empty() && locals_.back().depth >= scopeDepth_) {
            locals_.pop_back();
        }
        if (scopeDepth_ > 0) {
            --scopeDepth_;
        }
    }

    bool declareLocal(const Stmt &stmt, u32 &slot)
    {
        if (isReservedName(stmt.name.c_str(), static_cast<u32>(stmt.name.size()))) {
            return fail(stmt.line, stmt.column,
                        "reserved name '" + stmt.name + "' cannot be a variable");
        }
        for (const Local &local : locals_) {
            if (local.depth == scopeDepth_ && local.name == stmt.name) {
                return fail(stmt.line, stmt.column,
                            "duplicate local '" + stmt.name + "' in the same scope");
            }
        }
        slot = nextSlot_++;
        locals_.push_back(Local{stmt.name, scopeDepth_, stmt.isConst, slot});
        return true;
    }

    bool compileFunction(const Stmt &fn)
    {
        const i32 index = findFunction(fn.name);
        if (index < 0) {
            return fail(fn.line, fn.column, "internal: missing function");
        }
        Function &function = program_.functions[static_cast<usize>(index)];
        current_ = &function;
        function.code.clear();
        function.arity = static_cast<u32>(fn.params.size());
        function.localCount = 0;
        locals_.clear();
        nextSlot_ = 0;
        scopeDepth_ = 1;
        loops_.clear();
        for (const std::string &param : fn.params) {
            if (isReservedName(param.c_str(), static_cast<u32>(param.size()))) {
                return fail(fn.line, fn.column,
                            "reserved name '" + param + "' cannot be a parameter");
            }
            for (const Local &local : locals_) {
                if (local.name == param) {
                    return fail(fn.line, fn.column, "duplicate parameter '" + param + "'");
                }
            }
            const u32 slot = nextSlot_++;
            locals_.push_back(Local{param, 1, false, slot});
        }
        for (Stmt *stmt : fn.body) {
            if (!compileStmt(*stmt)) {
                return false;
            }
        }
        emit(Op::ReturnNil, 0, 0, fn.line, fn.column);
        function.localCount = nextSlot_;
        return true;
    }

    bool compileStmt(const Stmt &stmt)
    {
        switch (stmt.kind) {
        case Stmt::Kind::Let: {
            u32 slot = 0;
            if (!declareLocal(stmt, slot)) {
                return false;
            }
            if (stmt.expr != nullptr) {
                if (!compileExpr(*stmt.expr)) {
                    return false;
                }
            } else {
                emit(Op::LoadNil, 0, 0, stmt.line, stmt.column);
            }
            emit(Op::StoreLocal, slot, 0, stmt.line, stmt.column);
            return true;
        }
        case Stmt::Kind::Expr:
            if (!compileExpr(*stmt.expr)) {
                return false;
            }
            emit(Op::Pop, 0, 0, stmt.line, stmt.column);
            return true;
        case Stmt::Kind::Assign:
            return compileAssign(stmt);
        case Stmt::Kind::If: {
            if (!compileExpr(*stmt.expr)) {
                return false;
            }
            const usize jumpFalse = emitJump(Op::JumpIfFalse, stmt.line, stmt.column);
            if (!compileStmt(*stmt.thenBranch)) {
                return false;
            }
            if (stmt.elseBranch != nullptr) {
                const usize jumpEnd = emitJump(Op::Jump, stmt.line, stmt.column);
                patch(jumpFalse, current_->code.size());
                if (!compileStmt(*stmt.elseBranch)) {
                    return false;
                }
                patch(jumpEnd, current_->code.size());
            } else {
                patch(jumpFalse, current_->code.size());
            }
            return true;
        }
        case Stmt::Kind::While: {
            const usize loopStart = current_->code.size();
            if (!compileExpr(*stmt.expr)) {
                return false;
            }
            const usize jumpFalse = emitJump(Op::JumpIfFalse, stmt.line, stmt.column);
            LoopContext context;
            context.isFor = false;
            context.continueTarget = loopStart;
            loops_.push_back(context);
            if (!compileStmt(*stmt.bodyBlock)) {
                return false;
            }
            emit(Op::Jump, static_cast<u32>(loopStart), 0, stmt.line, stmt.column);
            const usize loopEnd = current_->code.size();
            patch(jumpFalse, loopEnd);
            for (usize jump : loops_.back().breaks) {
                patch(jump, loopEnd);
            }
            loops_.pop_back();
            return true;
        }
        case Stmt::Kind::For: {
            beginScope();
            LoopContext context;
            context.isFor = true;
            loops_.push_back(context);
            if (stmt.init != nullptr && !compileStmt(*stmt.init)) {
                return false;
            }
            const usize condStart = current_->code.size();
            usize jumpFalse = static_cast<usize>(-1);
            if (stmt.expr != nullptr) {
                if (!compileExpr(*stmt.expr)) {
                    return false;
                }
                jumpFalse = emitJump(Op::JumpIfFalse, stmt.line, stmt.column);
            }
            if (!compileStmt(*stmt.bodyBlock)) {
                return false;
            }
            const usize stepStart = current_->code.size();
            for (usize jump : loops_.back().continues) {
                patch(jump, stepStart);
            }
            if (stmt.step != nullptr && !compileStmt(*stmt.step)) {
                return false;
            }
            emit(Op::Jump, static_cast<u32>(condStart), 0, stmt.line, stmt.column);
            const usize loopEnd = current_->code.size();
            if (jumpFalse != static_cast<usize>(-1)) {
                patch(jumpFalse, loopEnd);
            }
            for (usize jump : loops_.back().breaks) {
                patch(jump, loopEnd);
            }
            loops_.pop_back();
            endScope();
            return true;
        }
        case Stmt::Kind::Return:
            if (current_ == &program_.init) {
                return fail(stmt.line, stmt.column, "'return' outside a function");
            }
            if (stmt.expr != nullptr) {
                if (!compileExpr(*stmt.expr)) {
                    return false;
                }
                emit(Op::Return, 0, 0, stmt.line, stmt.column);
            } else {
                emit(Op::ReturnNil, 0, 0, stmt.line, stmt.column);
            }
            return true;
        case Stmt::Kind::Break: {
            if (loops_.empty()) {
                return fail(stmt.line, stmt.column, "'break' outside a loop");
            }
            const usize jump = emitJump(Op::Jump, stmt.line, stmt.column);
            loops_.back().breaks.push_back(jump);
            return true;
        }
        case Stmt::Kind::Continue: {
            if (loops_.empty()) {
                return fail(stmt.line, stmt.column, "'continue' outside a loop");
            }
            if (loops_.back().isFor) {
                const usize jump = emitJump(Op::Jump, stmt.line, stmt.column);
                loops_.back().continues.push_back(jump);
            } else {
                emit(Op::Jump, static_cast<u32>(loops_.back().continueTarget), 0, stmt.line,
                     stmt.column);
            }
            return true;
        }
        case Stmt::Kind::Block:
            beginScope();
            for (Stmt *child : stmt.body) {
                if (!compileStmt(*child)) {
                    return false;
                }
            }
            endScope();
            return true;
        case Stmt::Kind::Fn:
            return fail(stmt.line, stmt.column, "functions must be declared at the top level");
        }
        return fail(stmt.line, stmt.column, "unknown statement");
    }

    bool emitCompoundOp(const std::string &op, i32 line, i32 column)
    {
        if (op == "+=") return emit(Op::Add, 0, 0, line, column), true;
        if (op == "-=") return emit(Op::Sub, 0, 0, line, column), true;
        if (op == "*=") return emit(Op::Mul, 0, 0, line, column), true;
        if (op == "/=") return emit(Op::Div, 0, 0, line, column), true;
        if (op == "%=") return emit(Op::Mod, 0, 0, line, column), true;
        return fail(line, column, "invalid assignment operator '" + op + "'");
    }

    bool compileAssign(const Stmt &stmt)
    {
        const bool compound = stmt.op != "=";
        if (stmt.target == Stmt::Target::Variable) {
            const i32 local = findLocal(stmt.name);
            if (local >= 0) {
                const Local &localInfo = locals_[static_cast<usize>(local)];
                if (compound && localInfo.isConst) {
                    return fail(stmt.line, stmt.column,
                                "cannot assign to constant '" + stmt.name + "'");
                }
                if (localInfo.isConst && stmt.op != "=") {
                    return fail(stmt.line, stmt.column,
                                "cannot assign to constant '" + stmt.name + "'");
                }
                if (compound) {
                    emit(Op::LoadLocal, localInfo.slot, 0, stmt.line, stmt.column);
                    if (!compileExpr(*stmt.expr) || !emitCompoundOp(stmt.op, stmt.line, stmt.column)) {
                        return false;
                    }
                    emit(Op::StoreLocal, localInfo.slot, 0, stmt.line, stmt.column);
                } else {
                    if (localInfo.isConst) {
                        // const local may only be initialized by its declaration.
                        return fail(stmt.line, stmt.column,
                                    "cannot assign to constant '" + stmt.name + "'");
                    }
                    if (!compileExpr(*stmt.expr)) {
                        return false;
                    }
                    emit(Op::StoreLocal, localInfo.slot, 0, stmt.line, stmt.column);
                }
                return true;
            }
            const i32 global = findGlobal(stmt.name);
            if (global < 0) {
                return fail(stmt.line, stmt.column, "undefined variable '" + stmt.name + "'");
            }
            if (global < static_cast<i32>(program_.globalConst.size()) &&
                program_.globalConst[static_cast<usize>(global)] != 0u) {
                return fail(stmt.line, stmt.column,
                            "cannot assign to constant '" + stmt.name + "'");
            }
            if (compound) {
                emit(Op::LoadGlobal, static_cast<u32>(global), 0, stmt.line, stmt.column);
                if (!compileExpr(*stmt.expr) || !emitCompoundOp(stmt.op, stmt.line, stmt.column)) {
                    return false;
                }
            } else if (!compileExpr(*stmt.expr)) {
                return false;
            }
            emit(Op::StoreGlobal, static_cast<u32>(global), 0, stmt.line, stmt.column);
            return true;
        }
        if (stmt.target == Stmt::Target::Member) {
            if (!compileExpr(*stmt.object)) {
                return false;
            }
            const u32 key = addStringConstant(stmt.field);
            if (compound) {
                emit(Op::Dup, 0, 0, stmt.line, stmt.column);
                emit(Op::GetField, key, 0, stmt.line, stmt.column);
                if (!compileExpr(*stmt.expr) || !emitCompoundOp(stmt.op, stmt.line, stmt.column)) {
                    return false;
                }
            } else if (!compileExpr(*stmt.expr)) {
                return false;
            }
            emit(Op::SetField, key, 0, stmt.line, stmt.column);
            return true;
        }
        // Index target.
        if (!compileExpr(*stmt.object)) {
            return false;
        }
        if (!compileExpr(*stmt.index)) {
            return false;
        }
        if (compound) {
            emit(Op::Dup2, 0, 0, stmt.line, stmt.column);
            emit(Op::GetIndex, 0, 0, stmt.line, stmt.column);
            if (!compileExpr(*stmt.expr) || !emitCompoundOp(stmt.op, stmt.line, stmt.column)) {
                return false;
            }
        } else if (!compileExpr(*stmt.expr)) {
            return false;
        }
        emit(Op::SetIndex, 0, 0, stmt.line, stmt.column);
        return true;
    }

    u32 addConstant(const Constant &constant)
    {
        program_.constants.push_back(constant);
        return static_cast<u32>(program_.constants.size() - 1u);
    }

    u32 addStringConstant(const std::string &text)
    {
        Constant constant;
        constant.type = ValueType::String;
        constant.string = text;
        return addConstant(constant);
    }

    bool compileExpr(const Expr &expr)
    {
        switch (expr.kind) {
        case Expr::Kind::Nil:
            emit(Op::LoadNil, 0, 0, expr.line, expr.column);
            return true;
        case Expr::Kind::Bool:
            emit(expr.boolean ? Op::LoadTrue : Op::LoadFalse, 0, 0, expr.line, expr.column);
            return true;
        case Expr::Kind::Number: {
            Constant constant;
            constant.type = ValueType::Number;
            constant.number = expr.number;
            emit(Op::LoadConst, addConstant(constant), 0, expr.line, expr.column);
            return true;
        }
        case Expr::Kind::String: {
            const u32 index = addStringConstant(expr.text);
            emit(Op::LoadConst, index, 0, expr.line, expr.column);
            return true;
        }
        case Expr::Kind::Variable: {
            const i32 local = findLocal(expr.text);
            if (local >= 0) {
                emit(Op::LoadLocal, locals_[static_cast<usize>(local)].slot, 0, expr.line,
                     expr.column);
                return true;
            }
            const i32 global = findGlobal(expr.text);
            if (global >= 0) {
                emit(Op::LoadGlobal, static_cast<u32>(global), 0, expr.line, expr.column);
                return true;
            }
            return fail(expr.line, expr.column, "undefined variable '" + expr.text + "'");
        }
        case Expr::Kind::Unary:
            if (!compileExpr(*expr.left)) {
                return false;
            }
            if (expr.text == "-") {
                emit(Op::Neg, 0, 0, expr.line, expr.column);
            } else if (expr.text == "!") {
                emit(Op::Not, 0, 0, expr.line, expr.column);
            }
            return true;
        case Expr::Kind::Logical: {
            if (!compileExpr(*expr.left)) {
                return false;
            }
            const usize jump = emitJump(expr.text == "&&" ? Op::JumpIfFalseKeep
                                                          : Op::JumpIfTrueKeep,
                                        expr.line, expr.column);
            if (!compileExpr(*expr.right)) {
                return false;
            }
            patch(jump, current_->code.size());
            return true;
        }
        case Expr::Kind::Binary: {
            if (!compileExpr(*expr.left) || !compileExpr(*expr.right)) {
                return false;
            }
            Op op = Op::Equal;
            if (expr.text == "+") op = Op::Add;
            else if (expr.text == "-") op = Op::Sub;
            else if (expr.text == "*") op = Op::Mul;
            else if (expr.text == "/") op = Op::Div;
            else if (expr.text == "%") op = Op::Mod;
            else if (expr.text == "==") op = Op::Equal;
            else if (expr.text == "!=") op = Op::NotEqual;
            else if (expr.text == "<") op = Op::Less;
            else if (expr.text == "<=") op = Op::LessEqual;
            else if (expr.text == ">") op = Op::Greater;
            else if (expr.text == ">=") op = Op::GreaterEqual;
            else return fail(expr.line, expr.column, "unknown operator '" + expr.text + "'");
            emit(op, 0, 0, expr.line, expr.column);
            return true;
        }
        case Expr::Kind::Call: {
            const u32 argc = static_cast<u32>(expr.args.size());
            const bool dotted = expr.text.find('.') != std::string::npos;
            if (dotted) {
                const BuiltinInfo *info =
                    findBuiltin(expr.text.c_str(), static_cast<u32>(expr.text.size()));
                if (info == nullptr) {
                    return fail(expr.line, expr.column, "unknown builtin '" + expr.text + "'");
                }
                const u32 id = static_cast<u32>(info - builtinAt(0));
                if (argc < info->minArgs || (info->maxArgs != 255u && argc > info->maxArgs)) {
                    return fail(expr.line, expr.column,
                                "builtin '" + expr.text + "' expects " +
                                    std::to_string(info->minArgs) + ".." +
                                    std::to_string(info->maxArgs) + " arguments, got " +
                                    std::to_string(argc));
                }
                for (const Expr *arg : expr.args) {
                    if (!compileExpr(*arg)) {
                        return false;
                    }
                }
                emit(Op::CallBuiltin, id, argc, expr.line, expr.column);
                return true;
            }
            const i32 function = findFunction(expr.text);
            if (function >= 0) {
                const Function &fn = program_.functions[static_cast<usize>(function)];
                if (argc != fn.arity) {
                    return fail(expr.line, expr.column,
                                "function '" + expr.text + "' expects " +
                                    std::to_string(fn.arity) + " arguments, got " +
                                    std::to_string(argc));
                }
                for (const Expr *arg : expr.args) {
                    if (!compileExpr(*arg)) {
                        return false;
                    }
                }
                emit(Op::Call, static_cast<u32>(function), argc, expr.line, expr.column);
                return true;
            }
            const BuiltinInfo *info =
                findBuiltin(expr.text.c_str(), static_cast<u32>(expr.text.size()));
            if (info != nullptr) {
                if (argc < info->minArgs || (info->maxArgs != 255u && argc > info->maxArgs)) {
                    return fail(expr.line, expr.column,
                                "builtin '" + expr.text + "' expects " +
                                    std::to_string(info->minArgs) + ".." +
                                    std::to_string(info->maxArgs) + " arguments, got " +
                                    std::to_string(argc));
                }
                const u32 id = static_cast<u32>(info - builtinAt(0));
                for (const Expr *arg : expr.args) {
                    if (!compileExpr(*arg)) {
                        return false;
                    }
                }
                emit(Op::CallBuiltin, id, argc, expr.line, expr.column);
                return true;
            }
            if (findLocal(expr.text) >= 0 || findGlobal(expr.text) >= 0) {
                return fail(expr.line, expr.column,
                            "variable '" + expr.text + "' is not callable");
            }
            return fail(expr.line, expr.column, "unknown function '" + expr.text + "'");
        }
        case Expr::Kind::Member: {
            if (!compileExpr(*expr.left)) {
                return false;
            }
            const u32 key = addStringConstant(expr.text);
            emit(Op::GetField, key, 0, expr.line, expr.column);
            return true;
        }
        case Expr::Kind::Index:
            if (!compileExpr(*expr.left) || !compileExpr(*expr.right)) {
                return false;
            }
            emit(Op::GetIndex, 0, 0, expr.line, expr.column);
            return true;
        case Expr::Kind::Table:
        case Expr::Kind::Array: {
            emit(Op::NewTable, 0, 0, expr.line, expr.column);
            for (const Expr::Entry &entry : expr.entries) {
                if (entry.arrayElement) {
                    if (!compileExpr(*entry.value)) {
                        return false;
                    }
                    emit(Op::ArrayAppend, 0, 0, entry.value->line, entry.value->column);
                } else if (entry.keyExpr != nullptr) {
                    if (!compileExpr(*entry.keyExpr) || !compileExpr(*entry.value)) {
                        return false;
                    }
                    emit(Op::TableIndexSet, 0, 0, expr.line, expr.column);
                } else {
                    const u32 key = addStringConstant(entry.key);
                    if (!compileExpr(*entry.value)) {
                        return false;
                    }
                    emit(Op::TableFieldSet, key, 0, expr.line, expr.column);
                }
            }
            return true;
        }
        }
        return fail(expr.line, expr.column, "unknown expression");
    }

    const std::vector<Stmt *> &topLevel_;
    const char *file_ = "";
    Program &program_;
    ScriptError &error_;
    Function *current_ = nullptr;
    std::vector<Local> locals_;
    u32 nextSlot_ = 0;
    u32 scopeDepth_ = 0;
    std::vector<LoopContext> loops_;
    bool failed_ = false;
};

} // namespace

bool compileScript(const char *source, const char *file, Program &program, ScriptError &error)
{
    program = Program{};
    program.file = file != nullptr ? file : "";
    error.clear();
    std::vector<Token> tokens;
    if (!tokenize(source, file, tokens, error)) {
        return false;
    }
    Parser parser(tokens, file, error);
    std::vector<Stmt *> topLevel;
    if (!parser.parseProgram(topLevel)) {
        return false;
    }
    Compiler compiler(topLevel, file, program, error);
    return compiler.compile();
}

} // namespace apex::script
