#pragma once
#include "tokenizer.h"
#include "ast.h"
#include <stdexcept>

namespace minidb {

// Hand-written recursive-descent parser (stage 6). Parses exactly the
// statement forms this engine supports; anything else throws a clear
// error rather than silently doing the wrong thing.
class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)), pos_(0) {}

    Statement parseStatement() {
        const Token& t = peek();
        if (t.type == TokenType::KEYWORD && t.text == "CREATE") return parseCreateTable();
        if (t.type == TokenType::KEYWORD && t.text == "INSERT") return parseInsert();
        if (t.type == TokenType::KEYWORD && t.text == "SELECT") return parseSelect();
        if (t.type == TokenType::KEYWORD && t.text == "DELETE") return parseDelete();
        if (t.type == TokenType::KEYWORD && t.text == "UPDATE") return parseUpdate();
        throw std::runtime_error("Unrecognized statement (expected CREATE/INSERT/SELECT/DELETE/UPDATE)");
    }

private:
    std::vector<Token> tokens_;
    size_t pos_;

    const Token& peek() const { return tokens_[pos_]; }
    const Token& advance() { return tokens_[pos_++]; }

    void expectKeyword(const std::string& kw) {
        if (peek().type != TokenType::KEYWORD || peek().text != kw)
            throw std::runtime_error("Expected keyword '" + kw + "' but got '" + peek().text + "'");
        advance();
    }
    bool checkKeyword(const std::string& kw) {
        return peek().type == TokenType::KEYWORD && peek().text == kw;
    }
    std::string expectIdentifier() {
        if (peek().type != TokenType::IDENTIFIER)
            throw std::runtime_error("Expected identifier but got '" + peek().text + "'");
        return advance().text;
    }
    void expect(TokenType tt, const std::string& what) {
        if (peek().type != tt)
            throw std::runtime_error("Expected " + what + " but got '" + peek().text + "'");
        advance();
    }
    void skipSemicolon() {
        if (peek().type == TokenType::SEMICOLON) advance();
    }

    Value parseLiteral() {
        if (peek().type == TokenType::INT_LITERAL) {
            int64_t v = advance().intVal;
            return Value::makeInt(v);
        }
        if (peek().type == TokenType::STRING_LITERAL) {
            return Value::makeText(advance().text);
        }
        throw std::runtime_error("Expected a literal value but got '" + peek().text + "'");
    }

    CompareOp parseCompareOp() {
        switch (peek().type) {
            case TokenType::EQ: advance(); return CompareOp::EQ;
            case TokenType::NEQ: advance(); return CompareOp::NEQ;
            case TokenType::LT: advance(); return CompareOp::LT;
            case TokenType::LTE: advance(); return CompareOp::LTE;
            case TokenType::GT: advance(); return CompareOp::GT;
            case TokenType::GTE: advance(); return CompareOp::GTE;
            default:
                throw std::runtime_error("Expected comparison operator but got '" + peek().text + "'");
        }
    }

    std::vector<Condition> parseWhereClause() {
        std::vector<Condition> conds;
        if (!checkKeyword("WHERE")) return conds;
        advance(); // WHERE
        while (true) {
            Condition c;
            c.column = expectIdentifier();
            c.op = parseCompareOp();
            c.literal = parseLiteral();
            conds.push_back(c);
            if (checkKeyword("AND")) { advance(); continue; }
            break;
        }
        return conds;
    }

    Statement parseCreateTable() {
        expectKeyword("CREATE");
        expectKeyword("TABLE");
        Statement stmt;
        stmt.type = StmtType::CREATE_TABLE;
        stmt.createTable.tableName = expectIdentifier();
        expect(TokenType::LPAREN, "'('");
        while (true) {
            ColumnDef col;
            col.name = expectIdentifier();
            std::string typeName = expectTypeKeyword();
            col.type = columnTypeFromName(typeName);
            // Optional PRIMARY KEY marker (parsed but engine always indexes 'id' if present)
            if (checkKeyword("PRIMARY")) {
                advance();
                expectKeyword("KEY");
                stmt.createTable.primaryKeyColumn = col.name;
            }
            if (checkKeyword("NOT")) {
                advance();
                expectKeyword("NULL");
            }
            stmt.createTable.columns.push_back(col);
            if (peek().type == TokenType::COMMA) { advance(); continue; }
            break;
        }
        expect(TokenType::RPAREN, "')'");
        skipSemicolon();
        return stmt;
    }

    std::string expectTypeKeyword() {
        if (peek().type != TokenType::KEYWORD)
            throw std::runtime_error("Expected a column type but got '" + peek().text + "'");
        std::string kw = advance().text;
        if (kw != "INT" && kw != "INTEGER" && kw != "TEXT" && kw != "VARCHAR")
            throw std::runtime_error("Unsupported column type: " + kw);
        // VARCHAR may be followed by (n) -- we ignore the length and use MAX_TEXT_LEN
        if (kw == "VARCHAR" && peek().type == TokenType::LPAREN) {
            advance();
            expect(TokenType::INT_LITERAL, "length");
            expect(TokenType::RPAREN, "')'");
        }
        return kw;
    }

    Statement parseInsert() {
        expectKeyword("INSERT");
        expectKeyword("INTO");
        Statement stmt;
        stmt.type = StmtType::INSERT;
        stmt.insert.tableName = expectIdentifier();

        if (peek().type == TokenType::LPAREN) {
            advance();
            while (true) {
                stmt.insert.columns.push_back(expectIdentifier());
                if (peek().type == TokenType::COMMA) { advance(); continue; }
                break;
            }
            expect(TokenType::RPAREN, "')'");
        }

        expectKeyword("VALUES");
        expect(TokenType::LPAREN, "'('");
        while (true) {
            stmt.insert.values.push_back(parseLiteral());
            if (peek().type == TokenType::COMMA) { advance(); continue; }
            break;
        }
        expect(TokenType::RPAREN, "')'");
        skipSemicolon();
        return stmt;
    }

    Statement parseSelect() {
        expectKeyword("SELECT");
        Statement stmt;
        stmt.type = StmtType::SELECT;

        if (peek().type == TokenType::STAR) {
            advance();
        } else {
            while (true) {
                stmt.select.columns.push_back(expectIdentifier());
                if (peek().type == TokenType::COMMA) { advance(); continue; }
                break;
            }
        }
        expectKeyword("FROM");
        stmt.select.tableName = expectIdentifier();
        stmt.select.whereConds = parseWhereClause();
        skipSemicolon();
        return stmt;
    }

    Statement parseDelete() {
        expectKeyword("DELETE");
        expectKeyword("FROM");
        Statement stmt;
        stmt.type = StmtType::DELETE;
        stmt.del.tableName = expectIdentifier();
        stmt.del.whereConds = parseWhereClause();
        skipSemicolon();
        return stmt;
    }

    Statement parseUpdate() {
        expectKeyword("UPDATE");
        Statement stmt;
        stmt.type = StmtType::UPDATE;
        stmt.update.tableName = expectIdentifier();
        expectKeyword("SET");
        while (true) {
            std::string col = expectIdentifier();
            expect(TokenType::EQ, "'='");
            Value val = parseLiteral();
            stmt.update.assignments.push_back({col, val});
            if (peek().type == TokenType::COMMA) { advance(); continue; }
            break;
        }
        stmt.update.whereConds = parseWhereClause();
        skipSemicolon();
        return stmt;
    }
};

} // namespace minidb
