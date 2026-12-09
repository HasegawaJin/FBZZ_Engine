/// @file    Json.cpp
/// @brief   最小 JSON パーサ / シリアライザ / base64 の実装。再帰下降で RFC 8259 のサブセットを扱う。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include <Editor/Ai/Serialization/Json.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

namespace fbzz::editor::ai {

namespace {

/// @brief std::string_view を走査し、失敗を bool で伝える再帰下降パーサ。
class Parser {
public:
    Parser(std::string_view text, std::string* error) : m_text(text), m_error(error) {}

    bool Parse(JsonValue& out)
    {
        SkipWhitespace();
        if (!ParseValue(out)) {
            return false;
        }
        SkipWhitespace();
        // 末尾に余分なトークンがあれば不正な JSON とみなす。
        if (m_pos != m_text.size()) {
            return Fail("Extra characters at the end.");
        }
        return true;
    }

private:
    std::string_view m_text; ///< 解析中の JSON 文字列。
    std::size_t      m_pos = 0; ///< 現在の読み取り位置。
    std::string*     m_error = nullptr; ///< エラーメッセージの書き込み先。所有しない。

    bool Fail(const char* message)
    {
        if (m_error && m_error->empty()) {
            *m_error = std::string(message) + " (offset " + std::to_string(m_pos) + ")";
        }
        return false;
    }

    bool AtEnd() const { return m_pos >= m_text.size(); }
    char Peek() const { return m_text[m_pos]; }

    void SkipWhitespace()
    {
        while (!AtEnd()) {
            const char c = Peek();
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool ParseValue(JsonValue& out)
    {
        if (AtEnd()) {
            return Fail("No value.");
        }
        switch (Peek()) {
        case '{':
            return ParseObject(out);
        case '[':
            return ParseArray(out);
        case '"': {
            std::string s;
            if (!ParseString(s)) {
                return false;
            }
            out = JsonValue(std::move(s));
            return true;
        }
        case 't':
        case 'f':
            return ParseBool(out);
        case 'n':
            return ParseNull(out);
        default:
            return ParseNumber(out);
        }
    }

    bool ParseObject(JsonValue& out)
    {
        out = JsonValue::MakeObject();
        // '{'
        ++m_pos;
        SkipWhitespace();
        if (!AtEnd() && Peek() == '}') {
            ++m_pos;
            return true;
        }
        for (;;) {
            SkipWhitespace();
            if (AtEnd() || Peek() != '"') {
                return Fail("An object key is required.");
            }
            std::string key;
            if (!ParseString(key)) {
                return false;
            }
            SkipWhitespace();
            if (AtEnd() || Peek() != ':') {
                return Fail("':' is required.");
            }
            ++m_pos;
            SkipWhitespace();
            JsonValue value;
            if (!ParseValue(value)) {
                return false;
            }
            out.Set(std::move(key), std::move(value));
            SkipWhitespace();
            if (AtEnd()) {
                return Fail("The object is not closed.");
            }
            if (Peek() == ',') {
                ++m_pos;
                continue;
            }
            if (Peek() == '}') {
                ++m_pos;
                return true;
            }
            return Fail("',' or '}' is required.");
        }
    }

    bool ParseArray(JsonValue& out)
    {
        out = JsonValue::MakeArray();
        // '['
        ++m_pos;
        SkipWhitespace();
        if (!AtEnd() && Peek() == ']') {
            ++m_pos;
            return true;
        }
        for (;;) {
            SkipWhitespace();
            JsonValue value;
            if (!ParseValue(value)) {
                return false;
            }
            out.Push(std::move(value));
            SkipWhitespace();
            if (AtEnd()) {
                return Fail("The array is not closed.");
            }
            if (Peek() == ',') {
                ++m_pos;
                continue;
            }
            if (Peek() == ']') {
                ++m_pos;
                return true;
            }
            return Fail("',' or ']' is required.");
        }
    }

    bool ParseString(std::string& out)
    {
        // 開き '"'
        ++m_pos;
        out.clear();
        while (!AtEnd()) {
            const char c = m_text[m_pos++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (AtEnd()) {
                    return Fail("The escape sequence ends prematurely.");
                }
                const char esc = m_text[m_pos++];
                switch (esc) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u':
                    if (!ParseUnicodeEscape(out)) {
                        return false;
                    }
                    break;
                default:
                    return Fail("Invalid escape sequence.");
                }
            } else {
                out.push_back(c);
            }
        }
        return Fail("The string is not closed.");
    }

    /// @brief \uXXXX と surrogate pair を UTF-8 に変換して追記する。
    bool ParseUnicodeEscape(std::string& out)
    {
        std::uint32_t code = 0;
        if (!ReadHex4(code)) {
            return false;
        }
        // 上位サロゲートなら続く \uXXXX と結合する。
        if (code >= 0xD800 && code <= 0xDBFF) {
            if (m_pos + 1 >= m_text.size() || m_text[m_pos] != '\\' || m_text[m_pos + 1] != 'u') {
                return Fail("Incomplete surrogate pair.");
            }
            m_pos += 2;
            std::uint32_t low = 0;
            if (!ReadHex4(low)) {
                return false;
            }
            if (low < 0xDC00 || low > 0xDFFF) {
                return Fail("Invalid low surrogate.");
            }
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }
        AppendUtf8(out, code);
        return true;
    }

    bool ReadHex4(std::uint32_t& out)
    {
        if (m_pos + 4 > m_text.size()) {
            return Fail("Not enough digits in \\u.");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = m_text[m_pos++];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return Fail("Not a hexadecimal number.");
            }
        }
        out = value;
        return true;
    }

    static void AppendUtf8(std::string& out, std::uint32_t code)
    {
        if (code <= 0x7F) {
            out.push_back(static_cast<char>(code));
        } else if (code <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    bool ParseBool(JsonValue& out)
    {
        if (m_text.compare(m_pos, 4, "true") == 0) {
            m_pos += 4;
            out = JsonValue(true);
            return true;
        }
        if (m_text.compare(m_pos, 5, "false") == 0) {
            m_pos += 5;
            out = JsonValue(false);
            return true;
        }
        return Fail("Not true / false.");
    }

    bool ParseNull(JsonValue& out)
    {
        if (m_text.compare(m_pos, 4, "null") == 0) {
            m_pos += 4;
            out = JsonValue(nullptr);
            return true;
        }
        return Fail("Not null.");
    }

    bool ParseNumber(JsonValue& out)
    {
        const std::size_t start = m_pos;
        if (!AtEnd() && Peek() == '-') {
            ++m_pos;
        }
        if (AtEnd()) {
            return Fail("Not a number.");
        }
        if (Peek() == '0') {
            ++m_pos;
        } else if (Peek() >= '1' && Peek() <= '9') {
            while (!AtEnd() && Peek() >= '0' && Peek() <= '9') {
                ++m_pos;
            }
        } else {
            return Fail("Not a number.");
        }
        bool hasFractionOrExponent = false;
        if (!AtEnd() && Peek() == '.') {
            hasFractionOrExponent = true;
            ++m_pos;
            const std::size_t digits = m_pos;
            while (!AtEnd() && Peek() >= '0' && Peek() <= '9') {
                ++m_pos;
            }
            if (m_pos == digits) {
                return Fail("A digit is required after the decimal point.");
            }
        }
        if (!AtEnd() && (Peek() == 'e' || Peek() == 'E')) {
            hasFractionOrExponent = true;
            ++m_pos;
            if (!AtEnd() && (Peek() == '+' || Peek() == '-')) {
                ++m_pos;
            }
            const std::size_t digits = m_pos;
            while (!AtEnd() && Peek() >= '0' && Peek() <= '9') {
                ++m_pos;
            }
            if (m_pos == digits) {
                return Fail("A digit is required after the exponent.");
            }
        }
        if (m_pos == start) {
            return Fail("Not a number.");
        }
        const char* first = m_text.data() + start;
        const char* last  = m_text.data() + m_pos;
        if (!hasFractionOrExponent) {
            std::int64_t integer = 0;
            const auto result = std::from_chars(first, last, integer);
            if (result.ec != std::errc{} || result.ptr != last) {
                return Fail("The integer is outside the int64 range.");
            }
            out = JsonValue(integer);
            return true;
        }
        double value = 0.0;
        const auto result = std::from_chars(first, last, value);
        if (result.ec != std::errc{} || result.ptr != last) {
            return Fail("Failed to parse the number.");
        }
        out = JsonValue(value);
        return true;
    }
};

void SerializeString(const std::string& s, std::string& out)
{
    out.push_back('"');
    for (const char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                // 制御文字は \u00XX でエスケープ (UTF-8 マルチバイトはそのまま通す)。
                std::array<char, 8> buffer{};
                std::snprintf(buffer.data(), buffer.size(), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buffer.data();
            } else {
                out.push_back(c);
            }
        }
    }
    out.push_back('"');
}

void SerializeNumber(double value, std::string& out)
{
    // std::to_chars は最短往復表現を出す (1.0 → "1", 1.5 → "1.5")。JSON は非有限を許さないため 0 に丸める。
    if (!(value == value) || value == std::numeric_limits<double>::infinity() || value == -std::numeric_limits<double>::infinity()) {
        out += "0";
        return;
    }
    std::array<char, 32> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    out.append(buffer.data(), result.ptr);
}

void SerializeValue(const JsonValue& value, std::string& out)
{
    switch (value.GetType()) {
    case JsonValue::Type::Null:
        out += "null";
        break;
    case JsonValue::Type::Bool:
        out += value.AsBool() ? "true" : "false";
        break;
    case JsonValue::Type::Number:
        if (value.IsInteger()) {
            out += std::to_string(value.AsInt64());
        } else {
            SerializeNumber(value.AsNumber(), out);
        }
        break;
    case JsonValue::Type::String:
        SerializeString(value.AsString(), out);
        break;
    case JsonValue::Type::Array: {
        out.push_back('[');
        bool first = true;
        for (const auto& element : value.AsArray()) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            SerializeValue(element, out);
        }
        out.push_back(']');
        break;
    }
    case JsonValue::Type::Object: {
        out.push_back('{');
        bool first = true;
        for (const auto& member : value.AsObject()) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            SerializeString(member.first, out);
            out.push_back(':');
            SerializeValue(member.second, out);
        }
        out.push_back('}');
        break;
    }
    }
}

constexpr char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

} /// @note anonymous namespace

bool JsonValue::TryGetInt64(std::int64_t& output) const
{
    if (m_type != Type::Number) {
        return false;
    }
    if (m_isInteger) {
        output = m_integer;
        return true;
    }
    constexpr double INT64_MIN_VALUE = -9223372036854775808.0;
    constexpr double INT64_MAX_EXCLUSIVE = 9223372036854775808.0;
    if (!std::isfinite(m_number) || std::trunc(m_number) != m_number
        || m_number < INT64_MIN_VALUE || m_number >= INT64_MAX_EXCLUSIVE) {
        return false;
    }
    output = static_cast<std::int64_t>(m_number);
    return true;
}

bool JsonValue::TryGetInt32(int& output) const
{
    std::int64_t value = 0;
    if (!TryGetInt64(value) || value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
        return false;
    }
    output = static_cast<int>(value);
    return true;
}

std::optional<JsonValue> ParseJson(std::string_view text, std::string* error)
{
    JsonValue out;
    Parser parser(text, error);
    if (!parser.Parse(out)) {
        return std::nullopt;
    }
    return out;
}

std::string SerializeJson(const JsonValue& value)
{
    std::string out;
    SerializeValue(value, out);
    return out;
}

std::string Base64Encode(const std::uint8_t* data, std::size_t size)
{
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    std::size_t i = 0;
    for (; i + 3 <= size; i += 3) {
        const std::uint32_t triple = (static_cast<std::uint32_t>(data[i]) << 16)
                                   | (static_cast<std::uint32_t>(data[i + 1]) << 8)
                                   | static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 6) & 0x3F]);
        out.push_back(kBase64Alphabet[triple & 0x3F]);
    }
    const std::size_t remaining = size - i;
    if (remaining == 1) {
        const std::uint32_t triple = static_cast<std::uint32_t>(data[i]) << 16;
        out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
        out += "==";
    } else if (remaining == 2) {
        const std::uint32_t triple = (static_cast<std::uint32_t>(data[i]) << 16)
                                   | (static_cast<std::uint32_t>(data[i + 1]) << 8);
        out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string Base64Encode(const std::vector<std::uint8_t>& data)
{
    return Base64Encode(data.data(), data.size());
}

} // namespace fbzz::editor::ai
