// Unit tests for cs::json. Built by CMake with -DBUILD_JSON_TESTS=ON, and by
// tools/run_bridge_tests.sh on any machine with a C++17 compiler -- neither
// needs Windows, which is the point: the bridge's foundations are testable
// away from the launcher.

#include "csgo_project/json.hpp"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& label)
{
    ++g_checks;
    if (!condition) {
        std::cout << "FAIL: " << label << "\n";
        ++g_failures;
    }
}

void check_equal(const std::string& actual, const std::string& expected, const std::string& label)
{
    ++g_checks;
    if (actual != expected) {
        std::cout << "FAIL: " << label << "\n  expected: " << expected << "\n  actual:   " << actual << "\n";
        ++g_failures;
    }
}

cs::json::Value parse_ok(const std::string& text, const std::string& label)
{
    std::string error;
    cs::json::Value value = cs::json::parse(text, error);
    check(error.empty(), label + " (parsed without error; got: " + error + ")");
    return value;
}

void check_rejects(const std::string& text, const std::string& label)
{
    std::string error;
    cs::json::parse(text, error);
    check(!error.empty(), "rejects " + label);
}

void test_scalars()
{
    check(parse_ok("null", "null").is_null(), "null type");
    check(parse_ok("true", "true").as_bool() == true, "true value");
    check(parse_ok("false", "false").as_bool(true) == false, "false value");
    check(parse_ok("0", "zero").as_integer() == 0, "zero");
    check(parse_ok("-17", "negative").as_integer() == -17, "negative integer");
    check(parse_ok("3.5", "fraction").as_number() == 3.5, "fraction");
    check(parse_ok("1e3", "exponent").as_number() == 1000.0, "exponent");
    check(parse_ok("-2.5e-2", "signed exponent").as_number() == -0.025, "signed exponent");
    check_equal(parse_ok("\"hi\"", "string").as_string(), "hi", "string value");

    // Type mismatches fall back rather than throwing across the bridge.
    check(parse_ok("\"nope\"", "s").as_integer(-1) == -1, "string as_integer falls back");
    check(parse_ok("5", "n").as_string().empty(), "number as_string is empty");
    check(parse_ok("5", "n").as_bool(true) == true, "number as_bool falls back");
}

void test_whitespace_and_structure()
{
    cs::json::Value value = parse_ok("  {  \"a\" : [ 1 , 2 ] , \"b\" : { } }  ", "whitespace");
    check(value.is_object(), "whitespace object");
    check(value["a"].size() == 2, "whitespace array size");
    check(value["a"][1].as_integer() == 2, "whitespace array element");
    check(value["b"].is_object() && value["b"].size() == 0, "empty object");
    check(parse_ok("[]", "empty array").size() == 0, "empty array");
}

void test_missing_is_safe()
{
    cs::json::Value value = parse_ok("{\"a\":{\"b\":1}}", "nested");
    // The whole point of null-on-miss: this chain must not crash or throw.
    check(value["nope"]["alsoNope"][3].as_integer(-1) == -1, "missing chain is safe");
    check(!value.has("nope"), "has() false for missing");
    check(value.has("a"), "has() true for present");
    check(value["a"]["b"].as_integer() == 1, "nested lookup");
    check(value[0].is_null(), "index into object is null");
}

void test_escapes()
{
    check_equal(parse_ok("\"a\\\"b\"", "quote").as_string(), "a\"b", "escaped quote");
    check_equal(parse_ok("\"a\\\\b\"", "backslash").as_string(), "a\\b", "escaped backslash");
    check_equal(parse_ok("\"a\\/b\"", "solidus").as_string(), "a/b", "escaped solidus");
    check_equal(parse_ok("\"a\\nb\"", "newline").as_string(), "a\nb", "escaped newline");
    check_equal(parse_ok("\"a\\tb\"", "tab").as_string(), "a\tb", "escaped tab");
    check_equal(parse_ok("\"\\u0041\"", "ascii escape").as_string(), "A", "\\u ascii");
    check_equal(parse_ok("\"\\u00e9\"", "latin escape").as_string(), "\xc3\xa9", "\\u latin-1 -> utf8");
    check_equal(parse_ok("\"\\u4e2d\"", "cjk escape").as_string(), "\xe4\xb8\xad", "\\u CJK -> utf8");
    // Surrogate pair: an emoji in a persona name must survive the round trip.
    check_equal(parse_ok("\"\\ud83d\\ude00\"", "surrogate pair").as_string(),
        "\xf0\x9f\x98\x80", "surrogate pair -> 4-byte utf8");
    // A lone surrogate is replaced, not silently truncated.
    check_equal(parse_ok("\"\\ud83d\"", "lone high surrogate").as_string(),
        "\xef\xbf\xbd", "lone high surrogate -> U+FFFD");
}

void test_rejections()
{
    check_rejects("", "empty input");
    check_rejects("{", "unterminated object");
    check_rejects("[1,2", "unterminated array");
    check_rejects("\"abc", "unterminated string");
    check_rejects("{\"a\":}", "missing value");
    check_rejects("{\"a\" 1}", "missing colon");
    check_rejects("{a:1}", "unquoted key");
    check_rejects("[1,]", "trailing comma in array");
    check_rejects("{\"a\":1,}", "trailing comma in object");
    check_rejects("01", "leading zero run");
    check_rejects("+1", "leading plus");
    check_rejects(".5", "bare fraction");
    check_rejects("1.", "trailing decimal point");
    check_rejects("1e", "empty exponent");
    check_rejects("tru", "truncated literal");
    check_rejects("nulll", "over-long literal");
    check_rejects("{} {}", "two top-level values");
    check_rejects("\"a\\qb\"", "invalid escape");
    check_rejects("\"a\\u12\"", "truncated unicode escape");
    check_rejects("\"a\\uZZZZ\"", "non-hex unicode escape");
    check_rejects(std::string("\"a") + '\n' + "b\"", "raw newline in string");

    // Depth guard: a message designed to blow the stack is refused.
    std::string deep(200, '[');
    check_rejects(deep, "over-deep nesting");
    // ...but ordinary nesting still parses.
    std::string fine(20, '[');
    fine += std::string(20, ']');
    std::string error;
    cs::json::parse(fine, error);
    check(error.empty(), "20 levels of nesting is fine");
}

void test_serialize()
{
    check_equal(cs::json::Value().serialize(), "null", "serialize null");
    check_equal(cs::json::Value(true).serialize(), "true", "serialize true");
    check_equal(cs::json::Value(42).serialize(), "42", "serialize int");
    // The integer-not-42.0 rule.
    check_equal(cs::json::Value(42.0).serialize(), "42", "serialize whole double as integer");
    check_equal(cs::json::Value(-0.25).serialize(), "-0.25", "serialize fraction");
    check_equal(cs::json::Value("a\"b\nc").serialize(), "\"a\\\"b\\nc\"", "serialize escapes");
    // A backslash in the value must come back out escaped, or a Windows path
    // in an error message would produce output that no longer parses.
    check_equal(cs::json::Value("C:\\Users\\player").serialize(),
        "\"C:\\\\Users\\\\player\"", "serialize backslash");
    {
        std::string error;
        cs::json::Value round = cs::json::parse(
            cs::json::Value("a\\b\tc\"d").serialize(), error);
        check(error.empty(), "escaped string re-parses");
        check_equal(round.as_string(), "a\\b\tc\"d", "escaped string survives round trip");
    }
    check_equal(cs::json::Value(std::string("\x01")).serialize(), "\"\\u0001\"", "serialize control char");

    cs::json::Value object = cs::json::Value::object();
    object.set("z", 1);
    object.set("a", "two");
    object.set("nested", cs::json::Value::array({cs::json::Value(1), cs::json::Value(false)}));
    // Insertion order preserved, which is what makes this assertion possible.
    check_equal(object.serialize(), "{\"z\":1,\"a\":\"two\",\"nested\":[1,false]}", "serialize object in insertion order");

    // set() on an existing key replaces in place rather than appending.
    object.set("z", 9);
    check_equal(object.serialize(), "{\"z\":9,\"a\":\"two\",\"nested\":[1,false]}", "set replaces in place");
    check(object.size() == 3, "set does not grow on replace");
}

void test_round_trip()
{
    const std::string original =
        "{\"id\":7,\"command\":\"inventory/list\",\"params\":{\"filters\":[\"knife\",\"covert\"],"
        "\"page\":2,\"includeStorage\":false,\"note\":\"a \\\"quoted\\\" value\"}}";
    cs::json::Value value = parse_ok(original, "round trip");
    check_equal(value.serialize(), original, "round trip is byte-identical");

    // And parsing our own output must give the same thing again.
    cs::json::Value again = parse_ok(value.serialize(), "second parse");
    check_equal(again.serialize(), original, "second round trip stable");
}

void test_bridge_shapes()
{
    // The shapes the dispatcher actually sees.
    cs::json::Value request = parse_ok(
        "{\"id\":3,\"command\":\"window/close\"}", "request without params");
    check(request["id"].as_integer() == 3, "request id");
    check_equal(request["command"].as_string(), "window/close", "request command");
    check(request["params"].is_null(), "absent params is null");

    // A nested "command" key must not be reachable as the top-level one.
    cs::json::Value tricky = parse_ok(
        "{\"params\":{\"command\":\"nope\"},\"id\":1,\"command\":\"real\"}", "nested command");
    check_equal(tricky["command"].as_string(), "real", "top-level command wins over nested");
}

}  // namespace

int main()
{
    test_scalars();
    test_whitespace_and_structure();
    test_missing_is_safe();
    test_escapes();
    test_rejections();
    test_serialize();
    test_round_trip();
    test_bridge_shapes();

    std::cout << (g_failures == 0 ? "ALL JSON TESTS PASSED" : "JSON TESTS FAILED")
              << " (" << (g_checks - g_failures) << "/" << g_checks << " checks)\n";
    return g_failures == 0 ? 0 : 1;
}
