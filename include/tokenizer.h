#pragma once
#include <string>
#include <vector>
#include <cctype>
#include <stdexcept>
#include <algorithm>

namespace minidb {

enum class TokenType {
    KEYWORD, IDENTIFIER, INT_LITERAL, STRING_LITERAL,
    STAR, COMMA, LPAREN, RPAREN, SEMICOLON,
    EQ, NEQ, LT, LTE, GT, GTE,
    END
};

struct Token {
    TokenType type;
    std::string text; // normalized (uppercased) for keywords; raw for others
    int64_t intVal = 0;
};

// Tiny hand-rolled tokenizer (stage 6). Supports the subset of SQL this
// engine implements: CREATE TABLE, INSERT INTO ... VALUES, SELECT ... FROM
// ... WHERE, DELETE FROM ... WHERE, UPDATE ... SET ... WHERE.
class Tokenizer {
public:
    explicit Tokenizer(const std::string& src) : src_(src), pos_(0) {}

    std::vector<Token> tokenize() {
        std::vector<Token> tokens;
        while (true) {
            Token t = next();
            tokens.push_back(t);
            if (t.type == TokenType::END) break;
        }
        return tokens;
    }

private:
    std::string src_;
    size_t pos_;

    static bool isKeyword(const std::string& upper) {
        static const std::vector<std::string> kws = {
            "CREATE", "TABLE", "INSERT", "INTO", "VALUES", "SELECT", "FROM",
            "WHERE", "DELETE", "UPDATE", "SET", "AND", "OR", "INT", "INTEGER",
            "TEXT", "VARCHAR", "PRIMARY", "KEY", "NOT", "NULL"
        };
        return std::find(kws.begin(), kws.end(), upper) != kws.end();
    }

    void skipWhitespaceAndComments() {
        while (pos_ < src_.size()) {
            if (std::isspace((unsigned char)src_[pos_])) { pos_++; continue; }
            if (pos_ + 1 < src_.size() && src_[pos_] == '-' && src_[pos_ + 1] == '-') {
                while (pos_ < src_.size() && src_[pos_] != '\n') pos_++;
                continue;
            }
            break;
        }
    }

    Token next() {
        skipWhitespaceAndComments();
        if (pos_ >= src_.size()) return {TokenType::END, ""};

        char c = src_[pos_];

        if (c == '*') { pos_++; return {TokenType::STAR, "*"}; }
        if (c == ',') { pos_++; return {TokenType::COMMA, ","}; }
        if (c == '(') { pos_++; return {TokenType::LPAREN, "("}; }
        if (c == ')') { pos_++; return {TokenType::RPAREN, ")"}; }
        if (c == ';') { pos_++; return {TokenType::SEMICOLON, ";"}; }
        if (c == '=') { pos_++; return {TokenType::EQ, "="}; }
        if (c == '!' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '=') {
            pos_ += 2; return {TokenType::NEQ, "!="};
        }
        if (c == '<') {
            pos_++;
            if (pos_ < src_.size() && src_[pos_] == '>') { pos_++; return {TokenType::NEQ, "<>"}; }
            if (pos_ < src_.size() && src_[pos_] == '=') { pos_++; return {TokenType::LTE, "<="}; }
            return {TokenType::LT, "<"};
        }
        if (c == '>') {
            pos_++;
            if (pos_ < src_.size() && src_[pos_] == '=') { pos_++; return {TokenType::GTE, ">="}; }
            return {TokenType::GT, ">"};
        }
        if (c == '\'' || c == '"') {
            char quote = c;
            pos_++;
            std::string s;
            while (pos_ < src_.size() && src_[pos_] != quote) {
                s += src_[pos_];
                pos_++;
            }
            if (pos_ >= src_.size()) throw std::runtime_error("Unterminated string literal");
            pos_++; // closing quote
            return {TokenType::STRING_LITERAL, s};
        }
        if (std::isdigit((unsigned char)c) || (c == '-' && pos_ + 1 < src_.size() && std::isdigit((unsigned char)src_[pos_+1]))) {
            size_t start = pos_;
            pos_++;
            while (pos_ < src_.size() && std::isdigit((unsigned char)src_[pos_])) pos_++;
            std::string numStr = src_.substr(start, pos_ - start);
            Token t{TokenType::INT_LITERAL, numStr};
            t.intVal = std::stoll(numStr);
            return t;
        }
        if (std::isalpha((unsigned char)c) || c == '_') {
            size_t start = pos_;
            while (pos_ < src_.size() && (std::isalnum((unsigned char)src_[pos_]) || src_[pos_] == '_')) pos_++;
            std::string word = src_.substr(start, pos_ - start);
            std::string upper = word;
            std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
            if (isKeyword(upper)) return {TokenType::KEYWORD, upper};
            return {TokenType::IDENTIFIER, word};
        }

        throw std::runtime_error(std::string("Unexpected character in SQL: '") + c + "'");
    }
};

} // namespace minidb
