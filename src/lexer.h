#ifndef GLOINC_LEXER_H
#define GLOINC_LEXER_H
#include "diagnostics.h"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

enum GloinTokenType {
    GLOIN_TOKEN_FN,
    GLOIN_TOKEN_SPAWN,
    GLOIN_TOKEN_SUSPEND,
    GLOIN_TOKEN_LEGACY_AWAIT,
    GLOIN_TOKEN_SWITCH,
    GLOIN_TOKEN_MATCH,
    GLOIN_TOKEN_CASE,
    GLOIN_TOKEN_DEFAULT,
    GLOIN_TOKEN_IN,
    GLOIN_TOKEN_RANGE,
    GLOIN_TOKEN_EOF,
    GLOIN_TOKEN_IMPORT,
    GLOIN_TOKEN_EXTERN,
    GLOIN_TOKEN_DEF,
    GLOIN_TOKEN_MUT,
    GLOIN_TOKEN_CONST,
    GLOIN_TOKEN_RETURN,
    GLOIN_TOKEN_BOOL,
    GLOIN_TOKEN_I8,   // 8-bit signed integer
    GLOIN_TOKEN_I16,  // 16-bit signed integer
    GLOIN_TOKEN_I32,  // 32-bit signed integer
    GLOIN_TOKEN_I64,  // 64-bit signed integer
    GLOIN_TOKEN_I128, // 128-bit signed integer
    GLOIN_TOKEN_U8,   // 8-bit unsigned integer
    GLOIN_TOKEN_U16,  // 16-bit unsigned integer
    GLOIN_TOKEN_U32,  // 32-bit unsigned integer
    GLOIN_TOKEN_U64,  // 64-bit unsigned integer
    GLOIN_TOKEN_U128, // 128-bit unsigned integer
    GLOIN_TOKEN_F32,  // 32-bit float
    GLOIN_TOKEN_F64,  // 64-bit float
    GLOIN_TOKEN_F128, // 128-bit float
    GLOIN_TOKEN_INT,
    GLOIN_TOKEN_USIZE,
    GLOIN_TOKEN_CHAR_TYPE,
    GLOIN_TOKEN_VOID,
    GLOIN_TOKEN_RESULT,
    GLOIN_TOKEN_ERROR,
    GLOIN_TOKEN_TRUE,
    GLOIN_TOKEN_FALSE,
    GLOIN_TOKEN_NULL,
    GLOIN_TOKEN_ZEROED,
    GLOIN_TOKEN_STRUCT,
    GLOIN_TOKEN_ENUM,
    GLOIN_TOKEN_PUB,
    GLOIN_TOKEN_PRIV,
    GLOIN_TOKEN_STATIC,
    GLOIN_TOKEN_SELF,
    GLOIN_TOKEN_IF,
    GLOIN_TOKEN_UNLESS,
    GLOIN_TOKEN_ELSE,
    GLOIN_TOKEN_FOR,
    GLOIN_TOKEN_WHILE,
    GLOIN_TOKEN_BREAK,
    GLOIN_TOKEN_CONTINUE,
    GLOIN_TOKEN_DEFER,
    GLOIN_TOKEN_DEFERRED,
    GLOIN_TOKEN_SPAWNABLE,
    GLOIN_TOKEN_RUN,
    GLOIN_TOKEN_PACKED,
    GLOIN_TOKEN_BIT,
    GLOIN_TOKEN_KEYWORD_AT,
    GLOIN_TOKEN_CUSTOM_WIDTH_INT, // u4, u5, etc.
    // Big Endian Types
    GLOIN_TOKEN_BE_I8,
    GLOIN_TOKEN_BE_I16,
    GLOIN_TOKEN_BE_I32,
    GLOIN_TOKEN_BE_I64,
    GLOIN_TOKEN_BE_I128,
    GLOIN_TOKEN_BE_U8,
    GLOIN_TOKEN_BE_U16,
    GLOIN_TOKEN_BE_U32,
    GLOIN_TOKEN_BE_U64,
    GLOIN_TOKEN_BE_U128,
    // Little Endian Types
    GLOIN_TOKEN_LE_I8,
    GLOIN_TOKEN_LE_I16,
    GLOIN_TOKEN_LE_I32,
    GLOIN_TOKEN_LE_I64,
    GLOIN_TOKEN_LE_I128,
    GLOIN_TOKEN_LE_U8,
    GLOIN_TOKEN_LE_U16,
    GLOIN_TOKEN_LE_U32,
    GLOIN_TOKEN_LE_U64,
    GLOIN_TOKEN_LE_U128,
    GLOIN_TOKEN_IDENTIFIER,
    GLOIN_TOKEN_STRING, // Type keyword; quoted text uses STRING_LITERAL.
    GLOIN_TOKEN_STRING_LITERAL,
    GLOIN_TOKEN_CHAR,
    GLOIN_TOKEN_NUMBER,
    GLOIN_TOKEN_FLOAT,
    GLOIN_TOKEN_LPAREN,
    GLOIN_TOKEN_RPAREN,
    GLOIN_TOKEN_LBRACE,
    GLOIN_TOKEN_RBRACE,
    GLOIN_TOKEN_LBRACKET, // [
    GLOIN_TOKEN_RBRACKET, // ]
    GLOIN_TOKEN_SEMICOLON,
    GLOIN_TOKEN_COLON,
    GLOIN_TOKEN_DOUBLE_COLON,
    GLOIN_TOKEN_ASSIGN,
    GLOIN_TOKEN_ARROW,
    GLOIN_TOKEN_DOUBLE_ARROW,
    GLOIN_TOKEN_DOT,
    GLOIN_TOKEN_AT,              // @
    GLOIN_TOKEN_HASH,            // #
    GLOIN_TOKEN_QUOTE,           // "
    GLOIN_TOKEN_COMMA,           // ,
    GLOIN_TOKEN_PLUS,            // +
    GLOIN_TOKEN_MINUS,           // -
    GLOIN_TOKEN_MULTIPLY,        // *
    GLOIN_TOKEN_DIVIDE,          // /
    GLOIN_TOKEN_COMMENT,         // NEW: // comments
    GLOIN_TOKEN_EQ,              // ==
    GLOIN_TOKEN_NE,              // !=
    GLOIN_TOKEN_NOT,             // !
    GLOIN_TOKEN_LT,              // <
    GLOIN_TOKEN_GT,              // >
    GLOIN_TOKEN_LE,              // <=
    GLOIN_TOKEN_GE,              // >=
    GLOIN_TOKEN_AMPERSAND,       // & (address-of)
    GLOIN_TOKEN_PIPE,            // |
    GLOIN_TOKEN_CARET,           // ^
    GLOIN_TOKEN_TILDE,           // ~
    GLOIN_TOKEN_PERCENT,         // %
    GLOIN_TOKEN_QUESTION,        // ?
    GLOIN_TOKEN_AND,             // &&
    GLOIN_TOKEN_OR,              // ||
    GLOIN_TOKEN_SHL,             // <<
    GLOIN_TOKEN_SHR,             // >>
    GLOIN_TOKEN_PLUS_ASSIGN,     // +=
    GLOIN_TOKEN_MINUS_ASSIGN,    // -=
    GLOIN_TOKEN_MULTIPLY_ASSIGN, // *=
    GLOIN_TOKEN_DIVIDE_ASSIGN,   // /=
    GLOIN_TOKEN_MODULO_ASSIGN,   // %=
    GLOIN_TOKEN_AND_ASSIGN,      // &=
    GLOIN_TOKEN_OR_ASSIGN,       // |=
    GLOIN_TOKEN_XOR_ASSIGN,      // ^=
    GLOIN_TOKEN_UNDERSCORE,      // _
    GLOIN_TOKEN_NEWLINE,
    GLOIN_TOKEN_UNKNOWN
};

struct GloinToken {
    std::string_view literal;
    int64_t line_number;
    GloinTokenType type;
    int column;
    SourceSpan span;
};

class Lexer {
  public:
    explicit Lexer(std::string text, std::string filename = "<input>",
                   std::shared_ptr<Diagnostics> diagnostics = std::make_shared<Diagnostics>());

    std::shared_ptr<Diagnostics> diagnostics() const { return diagnostics_; }
    std::shared_ptr<const SourceFile> source_file() const { return source; }

    [[nodiscard]] GloinToken next_token();

    [[nodiscard]] std::vector<GloinToken> tokenize();

  private:
    std::shared_ptr<const SourceFile> source;
    std::shared_ptr<Diagnostics> diagnostics_;
    size_t position = 0;
    const std::string &src;
    std::vector<size_t> invalid_source_offsets;
    bool source_error_in(size_t start, size_t end) const;
    GloinToken token(GloinTokenType type, size_t start, size_t literal_start, size_t literal_end);
    GloinToken invalid(size_t start, const std::string &message);
    GloinToken read_number();
    GloinToken read_quoted(char quote);
};

void print_debug_token(const GloinToken &token);

bool is_type_token(GloinTokenType type);
std::string token_type_to_string(GloinTokenType type);

GloinTokenType get_keyword_type(std::string_view identifier);
#endif // GLOINC_LEXER_H
