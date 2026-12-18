#include <worldloom/core/value.hpp>
#include <array>
#include <cassert>
#include <iostream>

using namespace worldloom::core;

void TestExactNumbers() {
    const std::array<std::pair<std::string_view, std::string_view>, 12> cases{{
        {"1", "1e0"}, {"1.0", "1e0"}, {"10e-1", "1e0"}, {"1e+000", "1e0"},
        {"1.20", "12e-1"}, {"-0.000e999", "0e0"}, {"9007199254740993.00", "9007199254740993e0"},
        {"1000e99999999999999999999", "1e100000000000000000002"},
        {"0.001e-99999999999999999999", "1e-100000000000000000002"},
        {"1000e-3", "1e0"}, {"0.001e3", "1e0"}, {"-12.3400E+1", "-1234e-1"}
    }};
    for (const auto& [input, expected] : cases) {
        std::string result = "old";
        assert(NormalizeNumber(input, result) == ValueError::NONE);
        assert(result == expected);
    }
    for (const auto invalid : {"", "01", "+1", "1.", ".1", "nan", "Infinity", "1e", "-", "1 2", "1e+-2"}) {
        std::string result = "old";
        assert(NormalizeNumber(invalid, result) == ValueError::INVALID_NUMBER && result == "old");
    }
    assert(CompareCanonicalNumbers("9007199254740993e0", "9007199254740992e0") > 0);
    assert(CompareCanonicalNumbers("-12e2", "-13e2") > 0);
    assert(CompareCanonicalNumbers("1e-99999999999999999999", "1e-99999999999999999998") < 0);
    assert(CompareCanonicalNumbers("123e0", "1231e-1") < 0);
    assert(CompareCanonicalNumbers("0e0", "1e-99999999999999999999") < 0);
    assert(CompareCanonicalNumbers("0e0", "-1e0") > 0);
}

void TestCanonicalBytes() {
    Value input(Value::Object{{"b", Value(Value::Array{Value(true), Value{}, Value("世")})},
                              {"a", Value(Decimal{"9007199254740993.00"})}});
    std::vector<std::uint8_t> bytes;
    assert(EncodeValue(input, bytes) == ValueError::NONE);
    const std::string expected = "06020000000000000004010000000000000061031200000000000000393030373139393235343734303939336530040100000000000000620503000000000000000200040300000000000000e4b896";
    constexpr char digits[] = "0123456789abcdef";
    std::string actual;
    for (auto byte : bytes) { actual += digits[byte >> 4]; actual += digits[byte & 15]; }
    assert(actual == expected);
    Value decoded;
    assert(DecodeValue(bytes, decoded) == ValueError::NONE);
    std::vector<std::uint8_t> again;
    assert(EncodeValue(decoded, again) == ValueError::NONE && bytes == again);
    const auto original = bytes;
    for (std::size_t length = 0; length < original.size(); ++length) {
        Value output("preserved");
        assert(DecodeValue(std::span<const std::uint8_t>(original).first(length), output) != ValueError::NONE);
        assert(output == Value("preserved"));
    }
    bytes.push_back(0);
    assert(DecodeValue(bytes, decoded) == ValueError::MALFORMED_ENCODING);
}

void TestInvalidValuesAndBudgets() {
    std::vector<std::uint8_t> output{9, 8, 7};
    const auto old = output;
    const Value duplicate(Value::Object{{"x", Value(true)}, {"x", Value(false)}});
    assert(EncodeValue(duplicate, output) == ValueError::DUPLICATE_KEY && output == old);
    for (const auto& invalid : {std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4)}) {
        assert(!ValidUtf8(invalid));
        assert(EncodeValue(Value(invalid), output) == ValueError::INVALID_UNICODE && output == old);
    }
    assert(ValidUtf8(std::string("a\0b", 3)));
    assert(ValidUtf8("世", 1) && !ValidUtf8("世界", 1));
    Value nested(Value::Object{{"a", Value(Value::Array{Value{}, Value{}, Value{}})}, {"b", Value{}}});
    ValueLimits limits;
    limits.max_nodes = 6;
    assert(EncodeValue(nested, output, limits) == ValueError::LIMIT_EXCEEDED && output == old);
    limits = {};
    limits.max_depth = 0;
    assert(EncodeValue(Value(Value::Array{Value{}}), output, limits) == ValueError::LIMIT_EXCEEDED);
    limits = {};
    limits.max_string_bytes = 2;
    assert(EncodeValue(Value("abc"), output, limits) == ValueError::LIMIT_EXCEEDED);
    limits = {};
    limits.max_bytes = 1;
    assert(EncodeValue(Value(true), output, limits) == ValueError::NONE && output.size() == 1);
    limits.max_bytes = 0;
    assert(EncodeValue(Value(true), output, limits) == ValueError::LIMIT_EXCEEDED);

    std::vector<std::uint8_t> bad_number{3, 3, 0, 0, 0, 0, 0, 0, 0, '1', '.', '0'};
    Value preserved("old");
    assert(DecodeValue(bad_number, preserved) == ValueError::INVALID_NUMBER && preserved == Value("old"));
    std::vector<std::uint8_t> huge_count{5, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    assert(DecodeValue(huge_count, preserved) == ValueError::LIMIT_EXCEEDED && preserved == Value("old"));
}

int main() {
    TestExactNumbers();
    TestCanonicalBytes();
    TestInvalidValuesAndBudgets();
    std::cout << "status=passed suite=canonical_value scenarios=3\n";
}
