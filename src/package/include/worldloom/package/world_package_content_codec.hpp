#pragma once

#include <worldloom/package/world_package_release.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <string>
#include <vector>

namespace worldloom::package {

// 作者侧 WLP1 编码入口。与现行 20B 头/20B 条目兼容，逐字段写小端字节，
// 不序列化 C++ 对象表示。最多 64 字段、每项 128B；失败保留旧输出。
class WorldPackageContentCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        std::span<const WorldPackageFieldValueSnapshot> fields,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    ) {
        const auto fail = [&](ErrorCode code, const char* reason) {
            if (error_message != nullptr) *error_message = reason;
            return code;
        };
        if (output == nullptr || fields.empty()) {
            return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                        "作者内容要求非空字段和输出");
        }
        if (fields.size() > kWorldPackageMaxFieldSourceBindings) {
            return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED,
                        "作者内容字段数量超过容量");
        }
        std::size_t size = kWorldPackageContentHeaderBytes;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto& field = fields[i];
            if (field.field_id == 0 || !ValidValue(field)) {
                return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                            "作者内容字段标识、类型或值无效");
            }
            for (std::size_t j = 0; j < i; ++j) {
                if (fields[j].field_id == field.field_id) {
                    return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD,
                                "作者内容包含重复字段");
                }
            }
            if (field.bytes.size() > kWorldPackageMaxFieldValueBytes) {
                return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED,
                            "作者内容字段字节超过容量");
            }
            size += kWorldPackageContentFieldEntryBytes + PayloadSize(field);
        }
        try {
            std::vector<u8> candidate(size);
            std::size_t offset = 0;
            const auto append = [&](u64 value, unsigned bytes) {
                for (unsigned i = 0; i < bytes; ++i) {
                    candidate[offset++] = static_cast<u8>((value >> (8 * i)) & 0xFFu);
                }
            };
            append(kWorldPackageContentMagic, 4);
            append(kWorldPackageContentSchemaVersion, 4);
            append(fields.size(), 4);
            u64 header_fingerprint = 0xCBF29CE484222325ull;
            for (const auto byte : std::span<const u8>(candidate).first(offset))
                header_fingerprint = (header_fingerprint ^ byte) * 0x100000001B3ull;
            append(header_fingerprint, 8);
            for (const auto& field : fields) {
                append(field.field_id, 8);
                append(static_cast<u8>(field.kind), 1);
                append(field.value_fingerprint != 0 ? 1 : 0, 1);
                append(field.value_fingerprint, 8);
                append(PayloadSize(field), 2);
                switch (field.kind) {
                    case WorldPackageFieldValueKind::INTEGER:
                    case WorldPackageFieldValueKind::ENUM:
                    case WorldPackageFieldValueKind::BOOLEAN:
                        append(std::bit_cast<u64>(field.value_i64), 8);
                        break;
                    case WorldPackageFieldValueKind::REAL:
                        append(field.value_f64_bits, 8);
                        break;
                    case WorldPackageFieldValueKind::STRING:
                    case WorldPackageFieldValueKind::BYTES:
                        std::copy(field.bytes.begin(), field.bytes.end(), candidate.begin() + offset);
                        offset += field.bytes.size();
                        break;
                    case WorldPackageFieldValueKind::NONE:
                        break;
                }
            }
            if (offset != candidate.size())
                return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                            "作者内容编码长度不一致");
            output->swap(candidate);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                        "作者内容编码分配失败");
        }
    }

private:
    [[nodiscard]] static std::size_t PayloadSize(const WorldPackageFieldValueSnapshot& field) {
        switch (field.kind) {
            case WorldPackageFieldValueKind::NONE: return 0;
            case WorldPackageFieldValueKind::STRING:
            case WorldPackageFieldValueKind::BYTES: return field.bytes.size();
            default: return 8;
        }
    }

    [[nodiscard]] static bool ValidValue(const WorldPackageFieldValueSnapshot& field) {
        // 不允许无关载荷被静默丢弃，避免作者确认值与发布字节不一致。
        switch (field.kind) {
            case WorldPackageFieldValueKind::NONE:
                return field.value_i64 == 0 && field.value_f64_bits == 0 && field.bytes.empty();
            case WorldPackageFieldValueKind::INTEGER:
            case WorldPackageFieldValueKind::ENUM:
                return field.value_f64_bits == 0 && field.bytes.empty();
            case WorldPackageFieldValueKind::BOOLEAN:
                return (field.value_i64 == 0 || field.value_i64 == 1) &&
                       field.value_f64_bits == 0 && field.bytes.empty();
            case WorldPackageFieldValueKind::REAL:
                return field.value_i64 == 0 && field.bytes.empty() &&
                       std::isfinite(std::bit_cast<double>(field.value_f64_bits));
            case WorldPackageFieldValueKind::STRING:
            case WorldPackageFieldValueKind::BYTES:
                return field.value_i64 == 0 && field.value_f64_bits == 0;
        }
        return false;
    }
};

} // namespace worldloom::package
