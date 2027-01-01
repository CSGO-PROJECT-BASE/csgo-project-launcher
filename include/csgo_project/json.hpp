#pragma once

// ---------------------------------------------------------------------------
// A small, complete JSON value type.
//
// Stage 3's bridge could read two fields off a flat object with a hand-rolled
// scanner. Stage 4 carries command parameters and structured results, so that
// scanner is replaced rather than grown -- extending it was how it would have
// become a parser nobody trusted.
//
// Deliberately small. This is not a general-purpose library and does not try to
// be fast: bridge messages are tens to low hundreds of values, and correctness
// and testability matter far more than throughput. It exists because the
// project already hand-rolls JSON in four places (elo_service, inventory
// service, local_coordinator, and the old bridge) and the bridge is the one
// place that has to READ arbitrary shapes rather than only write fixed ones.
//
// Object keys keep insertion order. That is not JSON-required, but it makes
// serialised output deterministic, which makes it testable.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace json {

class Value {
public:
    enum class Type {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    using Array = std::vector<Value>;
    using Member = std::pair<std::string, Value>;
    using Object = std::vector<Member>;

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool value) : type_(Type::Bool), bool_(value) {}
    Value(double value) : type_(Type::Number), number_(value) {}
    Value(int value) : type_(Type::Number), number_(static_cast<double>(value)) {}
    Value(long long value) : type_(Type::Number), number_(static_cast<double>(value)) {}
    Value(unsigned long long value) : type_(Type::Number), number_(static_cast<double>(value)) {}
    Value(const char* value) : type_(Type::String), string_(value ? value : "") {}
    Value(std::string value) : type_(Type::String), string_(std::move(value)) {}

    static Value array(Array items = {});
    static Value object(Object members = {});

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    // Typed readers. Each returns the fallback when this value is not of the
    // requested type, so a malformed message degrades to a default instead of
    // throwing across the bridge boundary. Callers that must distinguish
    // "absent" from "present but default" check the type first.
    bool as_bool(bool fallback = false) const;
    double as_number(double fallback = 0.0) const;
    long long as_integer(long long fallback = 0) const;
    const std::string& as_string() const;  // empty string when not a string
    std::string as_string_or(const std::string& fallback) const;

    const Array& items() const;      // empty when not an array
    const Object& members() const;   // empty when not an object

    // Object lookup. Returns a static null Value when absent or not an object,
    // so `value["a"]["b"].as_string()` is always safe to write.
    const Value& operator[](const std::string& key) const;
    bool has(const std::string& key) const;

    // Array lookup, same null-on-miss rule.
    const Value& operator[](std::size_t index) const;
    std::size_t size() const;

    // Builders (only valid on the matching container type; ignored otherwise).
    void set(std::string key, Value value);
    void push_back(Value value);

    std::string serialize() const;

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

// Parses `text`. On failure returns a Null value and fills errorOut with a
// message naming the byte offset, because a bridge message that fails to parse
// is a bug someone has to find.
Value parse(const std::string& text, std::string& errorOut);

// Escapes a string's contents (no surrounding quotes).
std::string escape(const std::string& value);

}  // namespace json
}  // namespace cs
