// A small JSON reader for the release files. What other files may use from
// here is listed in json.hpp.

#include "csgo_project/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace cs {
namespace json {
namespace {

const Value& null_value()
{
    static const Value instance;
    return instance;
}

const std::string& empty_string()
{
    static const std::string instance;
    return instance;
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

class Parser {
public:
    Parser(const std::string& text, std::string& errorOut)
        : text_(text)
        , error_(errorOut)
    {
    }

    bool run(Value& out)
    {
        skip_whitespace();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_whitespace();
        if (cursor_ != text_.size()) {
            return fail("trailing characters after the top-level value");
        }
        return true;
    }

private:
    // Guards against a hand-crafted message of 100,000 open brackets taking the
    // stack out. Bridge payloads are shallow; anything near this is an attack
    // or a bug, and either way the answer is to refuse it.
    static constexpr int kMaxDepth = 64;

    const std::string& text_;
    std::string& error_;
    std::size_t cursor_ = 0;

    bool fail(const std::string& message)
    {
        error_ = "JSON error at offset " + std::to_string(cursor_) + ": " + message;
        return false;
    }

    bool at_end() const { return cursor_ >= text_.size(); }
    char peek() const { return text_[cursor_]; }

    void skip_whitespace()
    {
        while (!at_end()) {
            const char c = text_[cursor_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++cursor_;
                continue;
            }
            break;
        }
    }

    bool expect(char expected)
    {
        if (at_end() || text_[cursor_] != expected) {
            return fail(std::string("expected '") + expected + "'");
        }
        ++cursor_;
        return true;
    }

    bool parse_value(Value& out, int depth)
    {
        if (depth > kMaxDepth) {
            return fail("nesting too deep");
        }
        if (at_end()) {
            return fail("unexpected end of input");
        }
        switch (peek()) {
        case '{': return parse_object(out, depth);
        case '[': return parse_array(out, depth);
        case '"': {
            std::string text;
            if (!parse_string(text)) {
                return false;
            }
            out = Value(std::move(text));
            return true;
        }
        case 't':
            if (text_.compare(cursor_, 4, "true") == 0) {
                cursor_ += 4;
                out = Value(true);
                return true;
            }
            return fail("invalid literal");
        case 'f':
            if (text_.compare(cursor_, 5, "false") == 0) {
                cursor_ += 5;
                out = Value(false);
                return true;
            }
            return fail("invalid literal");
        case 'n':
            if (text_.compare(cursor_, 4, "null") == 0) {
                cursor_ += 4;
                out = Value();
                return true;
            }
            return fail("invalid literal");
        default:
            return parse_number(out);
        }
    }

    // Both containers are filled in place: each member is parsed straight into
    // its slot rather than into a temporary that is then moved in.
    bool parse_object(Value& out, int depth)
    {
        if (!expect('{')) {
            return false;
        }
        Value::Object members;
        skip_whitespace();
        if (!at_end() && peek() == '}') {
            ++cursor_;
            out = Value::object(std::move(members));
            return true;
        }
        for (;;) {
            skip_whitespace();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (!expect(':')) {
                return false;
            }
            skip_whitespace();
            // A repeated key replaces the earlier value and keeps its place.
            Value::Member* existing = nullptr;
            for (Value::Member& member : members) {
                if (member.first == key) {
                    existing = &member;
                    break;
                }
            }
            if (existing != nullptr) {
                Value member;
                if (!parse_value(member, depth + 1)) {
                    return false;
                }
                existing->second = std::move(member);
            } else {
                members.emplace_back(std::move(key), Value());
                if (!parse_value(members.back().second, depth + 1)) {
                    return false;
                }
            }
            skip_whitespace();
            if (at_end()) {
                return fail("unterminated object");
            }
            if (peek() == ',') {
                ++cursor_;
                continue;
            }
            if (peek() == '}') {
                ++cursor_;
                out = Value::object(std::move(members));
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    bool parse_array(Value& out, int depth)
    {
        if (!expect('[')) {
            return false;
        }
        Value::Array items;
        skip_whitespace();
        if (!at_end() && peek() == ']') {
            ++cursor_;
            out = Value::array(std::move(items));
            return true;
        }
        for (;;) {
            skip_whitespace();
            items.emplace_back();
            if (!parse_value(items.back(), depth + 1)) {
                return false;
            }
            skip_whitespace();
            if (at_end()) {
                return fail("unterminated array");
            }
            if (peek() == ',') {
                ++cursor_;
                continue;
            }
            if (peek() == ']') {
                ++cursor_;
                out = Value::array(std::move(items));
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }

    bool parse_hex4(unsigned& out)
    {
        if (cursor_ + 4 > text_.size()) {
            return fail("truncated \\u escape");
        }
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[cursor_ + static_cast<std::size_t>(i)];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<unsigned>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<unsigned>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<unsigned>(c - 'A' + 10);
            } else {
                return fail("invalid \\u escape");
            }
        }
        cursor_ += 4;
        out = value;
        return true;
    }

    static void append_utf8(std::string& out, unsigned codePoint)
    {
        if (codePoint < 0x80) {
            out += static_cast<char>(codePoint);
        } else if (codePoint < 0x800) {
            out += static_cast<char>(0xC0 | (codePoint >> 6));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        } else if (codePoint < 0x10000) {
            out += static_cast<char>(0xE0 | (codePoint >> 12));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (codePoint >> 18));
            out += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        }
    }

    bool parse_string(std::string& out)
    {
        if (!expect('"')) {
            return false;
        }
        std::string result;
        for (;;) {
            // Copy the whole run of ordinary characters in one go instead of
            // one append per character; most strings are a single run.
            const std::size_t runStart = cursor_;
            const std::size_t size = text_.size();
            const char* const data = text_.data();
            while (cursor_ < size) {
                const char c = data[cursor_];
                if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) {
                    break;
                }
                ++cursor_;
            }
            if (cursor_ != runStart) {
                result.append(text_, runStart, cursor_ - runStart);
            }
            if (at_end()) {
                return fail("unterminated string");
            }
            const char c = text_[cursor_];
            if (c == '"') {
                ++cursor_;
                out = std::move(result);
                return true;
            }
            if (c != '\\') {
                // Raw control characters are invalid in JSON strings; rejecting
                // them keeps a truncated frame from parsing as valid.
                return fail("raw control character in string");
            }
            ++cursor_;
            if (at_end()) {
                return fail("unterminated escape");
            }
            const char escape = text_[cursor_++];
            switch (escape) {
            case '"': result += '"'; break;
            case '\\': result += '\\'; break;
            case '/': result += '/'; break;
            case 'b': result += '\b'; break;
            case 'f': result += '\f'; break;
            case 'n': result += '\n'; break;
            case 'r': result += '\r'; break;
            case 't': result += '\t'; break;
            case 'u': {
                unsigned codePoint = 0;
                if (!parse_hex4(codePoint)) {
                    return false;
                }
                // Surrogate pair: JS strings are UTF-16, so anything above the
                // BMP arrives as a pair and must be recombined or the result is
                // mojibake rather than the emoji someone typed.
                if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
                    if (cursor_ + 1 < text_.size() && text_[cursor_] == '\\' && text_[cursor_ + 1] == 'u') {
                        const std::size_t save = cursor_;
                        cursor_ += 2;
                        unsigned low = 0;
                        if (!parse_hex4(low)) {
                            return false;
                        }
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                        } else {
                            cursor_ = save;
                            codePoint = 0xFFFD;
                        }
                    } else {
                        codePoint = 0xFFFD;  // lone high surrogate
                    }
                } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
                    codePoint = 0xFFFD;  // lone low surrogate
                }
                append_utf8(result, codePoint);
                break;
            }
            default:
                return fail("invalid escape character");
            }
        }
    }

    bool parse_number(Value& out)
    {
        const std::size_t start = cursor_;
        if (!at_end() && peek() == '-') {
            ++cursor_;
        }
        if (at_end() || peek() < '0' || peek() > '9') {
            return fail("invalid number");
        }
        // JSON forbids leading zeros. Accepting them would mean "007" and "7"
        // both arriving as 7, so a malformed message would parse as a valid but
        // different one instead of being rejected.
        if (peek() == '0') {
            ++cursor_;
            if (!at_end() && peek() >= '0' && peek() <= '9') {
                return fail("leading zeros are not allowed");
            }
        } else {
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++cursor_;
            }
        }
        bool hasFractionOrExponent = false;
        if (!at_end() && peek() == '.') {
            hasFractionOrExponent = true;
            ++cursor_;
            if (at_end() || peek() < '0' || peek() > '9') {
                return fail("invalid fraction");
            }
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++cursor_;
            }
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            hasFractionOrExponent = true;
            ++cursor_;
            if (!at_end() && (peek() == '+' || peek() == '-')) {
                ++cursor_;
            }
            if (at_end() || peek() < '0' || peek() > '9') {
                return fail("invalid exponent");
            }
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++cursor_;
            }
        }
        // Plain whole numbers of up to 15 digits are exact in a double, so
        // they can be built directly; the result is the same bits strtod gives.
        const std::size_t length = cursor_ - start;
        if (!hasFractionOrExponent) {
            const bool negative = text_[start] == '-';
            const std::size_t digits = negative ? length - 1 : length;
            if (digits <= 15) {
                long long magnitude = 0;
                for (std::size_t i = negative ? start + 1 : start; i < cursor_; ++i) {
                    magnitude = magnitude * 10 + (text_[i] - '0');
                }
                const double number = static_cast<double>(magnitude);
                out = Value(negative ? -number : number);
                return true;
            }
        }
        // Everything else goes through strtod on a copy of just the number.
        char buffer[64];
        if (length < sizeof(buffer)) {
            text_.copy(buffer, length, start);
            buffer[length] = '\0';
            out = Value(std::strtod(buffer, nullptr));
            return true;
        }
        const std::string text = text_.substr(start, length);
        out = Value(std::strtod(text.c_str(), nullptr));
        return true;
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// Value
// ---------------------------------------------------------------------------

Value Value::array(Array items)
{
    Value value;
    value.type_ = Type::Array;
    value.array_ = std::move(items);
    return value;
}

Value Value::object(Object members)
{
    Value value;
    value.type_ = Type::Object;
    value.object_ = std::move(members);
    return value;
}

bool Value::as_bool(bool fallback) const
{
    return type_ == Type::Bool ? bool_ : fallback;
}

double Value::as_number(double fallback) const
{
    return type_ == Type::Number ? number_ : fallback;
}

long long Value::as_integer(long long fallback) const
{
    if (type_ != Type::Number) {
        return fallback;
    }
    if (!std::isfinite(number_)) {
        return fallback;
    }
    return static_cast<long long>(number_);
}

const std::string& Value::as_string() const
{
    return type_ == Type::String ? string_ : empty_string();
}

std::string Value::as_string_or(const std::string& fallback) const
{
    return type_ == Type::String ? string_ : fallback;
}

const Value::Array& Value::items() const
{
    static const Array empty;
    return type_ == Type::Array ? array_ : empty;
}

const Value::Object& Value::members() const
{
    static const Object empty;
    return type_ == Type::Object ? object_ : empty;
}

const Value& Value::operator[](const std::string& key) const
{
    if (type_ != Type::Object) {
        return null_value();
    }
    for (const Member& member : object_) {
        if (member.first == key) {
            return member.second;
        }
    }
    return null_value();
}

bool Value::has(const std::string& key) const
{
    if (type_ != Type::Object) {
        return false;
    }
    for (const Member& member : object_) {
        if (member.first == key) {
            return true;
        }
    }
    return false;
}

const Value& Value::operator[](std::size_t index) const
{
    if (type_ != Type::Array || index >= array_.size()) {
        return null_value();
    }
    return array_[index];
}

std::size_t Value::size() const
{
    if (type_ == Type::Array) {
        return array_.size();
    }
    if (type_ == Type::Object) {
        return object_.size();
    }
    return 0;
}

void Value::set(std::string key, Value value)
{
    if (type_ != Type::Object) {
        return;
    }
    for (Member& member : object_) {
        if (member.first == key) {
            member.second = std::move(value);
            return;
        }
    }
    object_.emplace_back(std::move(key), std::move(value));
}

void Value::push_back(Value value)
{
    if (type_ != Type::Array) {
        return;
    }
    array_.push_back(std::move(value));
}

namespace {

// Appends the escaped form of `value` to `out`. Runs of characters that need
// no escaping are appended in one piece.
void append_escaped(std::string& out, const std::string& value)
{
    const char* const data = value.data();
    const std::size_t size = value.size();
    std::size_t runStart = 0;
    for (std::size_t index = 0; index < size; ++index) {
        const char character = data[index];
        const char* replacement = nullptr;
        char buffer[7];
        switch (character) {
        case '"': replacement = "\\\""; break;
        case '\\': replacement = "\\\\"; break;
        case '\b': replacement = "\\b"; break;
        case '\f': replacement = "\\f"; break;
        case '\n': replacement = "\\n"; break;
        case '\r': replacement = "\\r"; break;
        case '\t': replacement = "\\t"; break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                    static_cast<unsigned>(static_cast<unsigned char>(character)));
                replacement = buffer;
            }
            break;
        }
        if (replacement == nullptr) {
            continue;
        }
        if (index != runStart) {
            out.append(data + runStart, index - runStart);
        }
        out += replacement;
        runStart = index + 1;
    }
    if (size != runStart) {
        out.append(data + runStart, size - runStart);
    }
}

}  // namespace

std::string escape(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size() + 8);
    append_escaped(escaped, value);
    return escaped;
}

namespace {

// Integers must not come out as "1234.0": the TypeScript side compares them and
// the launcher's other JSON writers emit them plainly.
void append_number(std::string& out, double value)
{
    if (!std::isfinite(value)) {
        out += "null";  // JSON has no NaN/Infinity
        return;
    }
    if (value == static_cast<double>(static_cast<long long>(value))
        && std::fabs(value) < 9007199254740992.0) {
        // Written by hand, lowest digit first: same text std::to_string gives.
        long long whole = static_cast<long long>(value);
        char digits[24];
        std::size_t position = sizeof(digits);
        const bool negative = whole < 0;
        unsigned long long magnitude = negative
            ? 0ULL - static_cast<unsigned long long>(whole)
            : static_cast<unsigned long long>(whole);
        do {
            digits[--position] = static_cast<char>('0' + (magnitude % 10ULL));
            magnitude /= 10ULL;
        } while (magnitude != 0ULL);
        if (negative) {
            digits[--position] = '-';
        }
        out.append(digits + position, sizeof(digits) - position);
        return;
    }
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    out += buffer;
}

// Writes into one growing buffer. The old version returned a new string from
// every nested value, so a deep document was copied once per level.
void append_value(std::string& out, const Value& value)
{
    switch (value.type()) {
    case Value::Type::Null:
        out += "null";
        return;
    case Value::Type::Bool:
        out += value.as_bool() ? "true" : "false";
        return;
    case Value::Type::Number:
        append_number(out, value.as_number());
        return;
    case Value::Type::String:
        out += '"';
        append_escaped(out, value.as_string());
        out += '"';
        return;
    case Value::Type::Array: {
        out += '[';
        bool first = true;
        for (const Value& item : value.items()) {
            if (!first) {
                out += ',';
            }
            first = false;
            append_value(out, item);
        }
        out += ']';
        return;
    }
    case Value::Type::Object: {
        out += '{';
        bool first = true;
        for (const Value::Member& member : value.members()) {
            if (!first) {
                out += ',';
            }
            first = false;
            out += '"';
            append_escaped(out, member.first);
            out += "\":";
            append_value(out, member.second);
        }
        out += '}';
        return;
    }
    }
    out += "null";
}

}  // namespace

std::string Value::serialize() const
{
    std::string out;
    append_value(out, *this);
    return out;
}

Value parse(const std::string& text, std::string& errorOut)
{
    errorOut.clear();
    Value result;
    Parser parser(text, errorOut);
    if (!parser.run(result)) {
        return Value();
    }
    return result;
}

}  // namespace json
}  // namespace cs
