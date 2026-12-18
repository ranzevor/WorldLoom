#include <worldloom/package/world_package_content_codec.hpp>

#include <bit>
#include <cassert>
#include <iostream>
#include <limits>

using namespace worldloom::package;

int main() {
    WorldPackageFieldValueSnapshot integer;
    integer.field_id = 1; integer.kind = WorldPackageFieldValueKind::INTEGER; integer.value_i64 = -2;
    std::vector<u8> bytes;
    assert(WorldPackageContentCodec::Encode({&integer, 1}, &bytes) == ErrorCode::SUCCESS);
    assert(bytes.size() == 48 && bytes[0] == 'W' && bytes[1] == 'L' && bytes[2] == 'P' && bytes[3] == '1');
    assert(bytes[40] == 0xFE);
    for (std::size_t i = 41; i < 48; ++i) assert(bytes[i] == 0xFF);

    std::vector<WorldPackageFieldValueSnapshot> fields(7);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        fields[i].field_id = i + 1;
        fields[i].kind = static_cast<WorldPackageFieldValueKind>(i);
        fields[i].value_fingerprint = i + 123;
    }
    fields[1].value_i64 = std::numeric_limits<i64>::min();
    fields[2].value_f64_bits = std::bit_cast<u64>(-0.0);
    fields[3].value_i64 = 4;
    fields[4].value_i64 = 1;
    fields[5].bytes = {'a', 0, 'b'};
    fields[6].bytes = {0xFF, 0, 0x01};
    assert(WorldPackageContentCodec::Encode(fields, &bytes) == ErrorCode::SUCCESS);
    WorldPackageLoadedContent content;
    content.bytes = bytes;
    WorldPackageFieldValueSet restored;
    assert(WorldPackageContentParser::Parse(content, &restored) == ErrorCode::SUCCESS);
    assert(restored.snapshots.size() == fields.size());
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto& a = fields[i]; const auto& b = restored.snapshots[i];
        assert(a.field_id == b.field_id && a.kind == b.kind && a.value_i64 == b.value_i64 &&
               a.value_f64_bits == b.value_f64_bits && a.bytes == b.bytes && a.value_fingerprint == b.value_fingerprint);
    }
    const auto previous = bytes;
    const auto rejected = [&](auto invalid, ErrorCode expected) {
        assert(WorldPackageContentCodec::Encode(invalid, &bytes) == expected);
        assert(bytes == previous);
    };
    auto invalid = fields;
    invalid[1].field_id = 0;
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[1].field_id = invalid[0].field_id;
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD);
    invalid = fields; invalid[2].value_f64_bits = std::bit_cast<u64>(std::numeric_limits<double>::infinity());
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[2].value_f64_bits = std::bit_cast<u64>(std::numeric_limits<double>::quiet_NaN());
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[4].value_i64 = 2;
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[0].kind = static_cast<WorldPackageFieldValueKind>(255);
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[1].bytes = {1};
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    invalid = fields; invalid[5].bytes.resize(129);
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED);
    invalid.resize(65);
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED);
    invalid.clear();
    rejected(invalid, ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    assert(WorldPackageContentCodec::Encode(fields, nullptr) == ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    fields[5].bytes.resize(128);
    assert(WorldPackageContentCodec::Encode(fields, &bytes) == ErrorCode::SUCCESS);
    std::cout << "PASS WLP1 typed authoring, canonical bytes, actual parser and rejection preservation\n";
}
