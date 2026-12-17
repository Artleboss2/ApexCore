#include "assets/json.h"

#include <cstdlib>
#include <cstring>

namespace apex::assets {

const JsonValue *JsonValue::find(const char *key) const noexcept
{
    if (type != Type::Object || key == nullptr) {
        return nullptr;
    }
    for (const auto &entry : object) {
        if (entry.first == key) {
            return &entry.second;
        }
    }
    return nullptr;
}

const JsonValue *JsonValue::at(usize index) const noexcept
{
    if (type != Type::Array || index >= array.size()) {
        return nullptr;
    }
    return &array[index];
}

f64 JsonValue::numberOr(f64 fallback) const noexcept
{
    return type == Type::Number ? number : fallback;
}

bool JsonValue::boolOr(bool fallback) const noexcept
{
    return type == Type::Bool ? boolean : fallback;
}

namespace {

class Parser {
public:
    Parser(const char *text, usize length, AssetError *error, const char *file) noexcept
        : begin_(text), cursor_(text), end_(text + length), error_(error), file_(file)
    {
    }

    bool parse(JsonValue &out) noexcept
    {
        skipWhitespace();
        if (!parseValue(out, 0)) {
            return false;
        }
        skipWhitespace();
        if (cursor_ != end_) {
            return fail("json: trailing characters");
        }
        return true;
    }

private:
    const char *begin_;
    const char *cursor_;
    const char *end_;
    AssetError *error_;
    const char *file_;
    u32 line_ = 1;
    u32 column_ = 1;

    bool fail(const char *message) noexcept
    {
        setAssetError(error_, AssetErrorCode::InvalidFormat, file_, message, line_, column_);
        return false;
    }

    char peek() const noexcept { return cursor_ < end_ ? *cursor_ : '\0'; }

    char get() noexcept
    {
        if (cursor_ >= end_) {
            return '\0';
        }
        const char c = *cursor_++;
        if (c == '\n') {
            ++line_;
            column_ = 1;
        } else {
            ++column_;
        }
        return c;
    }

    void skipWhitespace() noexcept
    {
        while (cursor_ < end_) {
            const char c = *cursor_;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                get();
            } else {
                break;
            }
        }
    }

    bool expect(char c) noexcept
    {
        skipWhitespace();
        if (peek() != c) {
            return fail("json: unexpected character");
        }
        get();
        return true;
    }

    bool parseValue(JsonValue &out, u32 depth) noexcept
    {
        if (depth > 128u) {
            return fail("json: nesting too deep");
        }
        skipWhitespace();
        if (cursor_ >= end_) {
            return fail("json: unexpected end of file");
        }
        const char c = peek();
        if (c == '{') {
            return parseObject(out, depth + 1u);
        }
        if (c == '[') {
            return parseArray(out, depth + 1u);
        }
        if (c == '"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return parseString(out.string);
        }
        if (c == 't') {
            if (end_ - cursor_ >= 4 && std::memcmp(cursor_, "true", 4) == 0) {
                for (int i = 0; i < 4; ++i) get();
                out = JsonValue{};
                out.type = JsonValue::Type::Bool;
                out.boolean = true;
                return true;
            }
            return fail("json: invalid literal");
        }
        if (c == 'f') {
            if (end_ - cursor_ >= 5 && std::memcmp(cursor_, "false", 5) == 0) {
                for (int i = 0; i < 5; ++i) get();
                out = JsonValue{};
                out.type = JsonValue::Type::Bool;
                out.boolean = false;
                return true;
            }
            return fail("json: invalid literal");
        }
        if (c == 'n') {
            if (end_ - cursor_ >= 4 && std::memcmp(cursor_, "null", 4) == 0) {
                for (int i = 0; i < 4; ++i) get();
                out = JsonValue{};
                out.type = JsonValue::Type::Null;
                return true;
            }
            return fail("json: invalid literal");
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber(out);
        }
        return fail("json: unexpected token");
    }

    bool parseNumber(JsonValue &out) noexcept
    {
        const char *start = cursor_;
        if (peek() == '-') {
            get();
        }
        if (peek() == '0') {
            get();
        } else if (peek() >= '1' && peek() <= '9') {
            while (peek() >= '0' && peek() <= '9') get();
        } else {
            return fail("json: invalid number");
        }
        if (peek() == '.') {
            get();
            if (!(peek() >= '0' && peek() <= '9')) {
                return fail("json: invalid number fraction");
            }
            while (peek() >= '0' && peek() <= '9') get();
        }
        if (peek() == 'e' || peek() == 'E') {
            get();
            if (peek() == '+' || peek() == '-') get();
            if (!(peek() >= '0' && peek() <= '9')) {
                return fail("json: invalid number exponent");
            }
            while (peek() >= '0' && peek() <= '9') get();
        }
        char *parseEnd = nullptr;
        const f64 value = std::strtod(start, &parseEnd);
        if (parseEnd != cursor_) {
            return fail("json: invalid number");
        }
        out = JsonValue{};
        out.type = JsonValue::Type::Number;
        out.number = value;
        return true;
    }

    static void appendUtf8(std::string &out, u32 codePoint) noexcept
    {
        if (codePoint <= 0x7Fu) {
            out.push_back(static_cast<char>(codePoint));
        } else if (codePoint <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else if (codePoint <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
    }

    bool parseHex4(u32 &value) noexcept
    {
        value = 0;
        for (u32 i = 0; i < 4u; ++i) {
            if (cursor_ >= end_) {
                return false;
            }
            const char c = get();
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<u32>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<u32>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<u32>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    bool parseString(std::string &out) noexcept
    {
        out.clear();
        if (peek() != '"') {
            return fail("json: expected string");
        }
        get();
        while (cursor_ < end_) {
            const char c = get();
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return fail("json: control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (cursor_ >= end_) {
                return fail("json: truncated escape");
            }
            const char escape = get();
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                u32 code = 0;
                if (!parseHex4(code)) {
                    return fail("json: invalid unicode escape");
                }
                if (code >= 0xD800u && code <= 0xDBFFu) {
                    if (cursor_ + 2 <= end_ && cursor_[0] == '\\' && cursor_[1] == 'u') {
                        get();
                        get();
                        u32 low = 0;
                        if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                            return fail("json: invalid surrogate pair");
                        }
                        code = 0x10000u + ((code - 0xD800u) << 10) + (low - 0xDC00u);
                    } else {
                        return fail("json: missing low surrogate");
                    }
                }
                appendUtf8(out, code);
                break;
            }
            default:
                return fail("json: invalid escape");
            }
        }
        return fail("json: unterminated string");
    }

    bool parseObject(JsonValue &out, u32 depth) noexcept
    {
        out = JsonValue{};
        out.type = JsonValue::Type::Object;
        get(); // '{'
        skipWhitespace();
        if (peek() == '}') {
            get();
            return true;
        }
        for (;;) {
            skipWhitespace();
            if (peek() != '"') {
                return fail("json: expected object key");
            }
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            if (!expect(':')) {
                return false;
            }
            JsonValue value;
            if (!parseValue(value, depth)) {
                return false;
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skipWhitespace();
            const char c = peek();
            if (c == ',') {
                get();
                continue;
            }
            if (c == '}') {
                get();
                return true;
            }
            return fail("json: expected ',' or '}'");
        }
    }

    bool parseArray(JsonValue &out, u32 depth) noexcept
    {
        out = JsonValue{};
        out.type = JsonValue::Type::Array;
        get(); // '['
        skipWhitespace();
        if (peek() == ']') {
            get();
            return true;
        }
        for (;;) {
            JsonValue value;
            if (!parseValue(value, depth)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skipWhitespace();
            const char c = peek();
            if (c == ',') {
                get();
                continue;
            }
            if (c == ']') {
                get();
                return true;
            }
            return fail("json: expected ',' or ']'");
        }
    }
};

} // namespace

bool parseJson(const char *text, usize length, JsonValue &out, AssetError *error,
               const char *file) noexcept
{
    clearAssetError(error);
    out = JsonValue{};
    if (text == nullptr) {
        setAssetError(error, AssetErrorCode::InvalidArgument, file, "json: no input");
        return false;
    }
    Parser parser(text, length, error, file);
    return parser.parse(out);
}

} // namespace apex::assets
