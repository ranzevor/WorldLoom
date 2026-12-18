#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>

#include <compare>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace worldloom::core {

// 两个既有补丁 ABI 使用相同标量编号；基础层只处理公开字段，不依赖上层类型。
enum class ScalarPatchType : u8 { U8 = 1, U16 = 2, U32 = 3, U64 = 4, F32 = 5, F64 = 6 };
enum class ScalarPatchOp : u8 { SET = 1, ADD = 2, BIT_OR = 3, BIT_AND = 4 };

struct PatchFieldIdentity {
    u32 entity_index;
    u32 entity_generation;
    u16 component;
    u16 offset;
    constexpr auto operator<=>(const PatchFieldIdentity&) const noexcept = default;
};

template<class Patch>
[[nodiscard]] constexpr PatchFieldIdentity GetPatchFieldIdentity(const Patch& patch) noexcept {
    return {patch.target_entity_idx, patch.target_entity_gen, patch.component_type_id, patch.field_offset};
}

[[nodiscard]] constexpr usize ScalarPatchWidth(ScalarPatchType type) noexcept {
    switch (type) {
        case ScalarPatchType::U8: return 1;
        case ScalarPatchType::U16: return 2;
        case ScalarPatchType::U32: case ScalarPatchType::F32: return 4;
        case ScalarPatchType::U64: case ScalarPatchType::F64: return 8;
    }
    return 0;
}

template<class Patch>
[[nodiscard]] constexpr bool SamePatchComponent(const Patch& left, const Patch& right) noexcept {
    return left.target_entity_idx == right.target_entity_idx && left.target_entity_gen == right.target_entity_gen &&
        left.component_type_id == right.component_type_id;
}

template<class Value, class Patch>
[[nodiscard]] inline Value ReadScalarPatchValue(const Patch& patch) noexcept {
    static_assert(sizeof(Value) <= 8 && std::is_trivially_copyable_v<Value>);
    Value value{};
    std::memcpy(&value, &patch.payload_value, sizeof(value));
    return value;
}

template<class Value, class Patch>
inline void WriteScalarPatchValue(Patch& patch, Value value) noexcept {
    static_assert(sizeof(Value) <= 8 && std::is_trivially_copyable_v<Value>);
    std::memset(&patch.payload_value, 0, sizeof(patch.payload_value));
    std::memcpy(&patch.payload_value, &value, sizeof(value));
}

template<class Patch>
[[nodiscard]] inline ErrorCode ValidateScalarPatch(const Patch& patch) noexcept {
    if (patch.target_entity_idx == std::numeric_limits<u32>::max() || patch.target_entity_gen == 0) {
        return ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED;
    }
    const auto type = static_cast<ScalarPatchType>(patch.data_type);
    const usize width = ScalarPatchWidth(type);
    if (!width) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
    if (static_cast<usize>(patch.field_offset) + width > static_cast<usize>(std::numeric_limits<u16>::max()) + 1) {
        return ErrorCode::ERR_PATCH_FIELD_RANGE_INVALID;
    }
    const auto operation = static_cast<ScalarPatchOp>(patch.op_code);
    if (operation != ScalarPatchOp::SET && operation != ScalarPatchOp::ADD &&
        operation != ScalarPatchOp::BIT_OR && operation != ScalarPatchOp::BIT_AND) {
        return ErrorCode::ERR_PATCH_INVALID_OPCODE;
    }
    if (type == ScalarPatchType::F32 || type == ScalarPatchType::F64) {
        if (operation == ScalarPatchOp::BIT_OR || operation == ScalarPatchOp::BIT_AND) return ErrorCode::ERR_PATCH_INVALID_OPCODE;
        const bool finite = type == ScalarPatchType::F32 ? std::isfinite(ReadScalarPatchValue<f32>(patch))
                                                       : std::isfinite(ReadScalarPatchValue<f64>(patch));
        if (!finite) return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
    }
    return ErrorCode::SUCCESS;
}

template<class Patch>
[[nodiscard]] constexpr bool PatchByteRangesOverlap(const Patch& left, const Patch& right) noexcept {
    return SamePatchComponent(left,right) &&
        left.field_offset < static_cast<usize>(right.field_offset) + ScalarPatchWidth(static_cast<ScalarPatchType>(right.data_type)) &&
        right.field_offset < static_cast<usize>(left.field_offset) + ScalarPatchWidth(static_cast<ScalarPatchType>(left.data_type));
}

namespace detail {
template<class Value, class Patch>
[[nodiscard]] inline bool FoldScalarValues(Patch& target, const Patch& incoming) noexcept {
    const auto target_operation = static_cast<ScalarPatchOp>(target.op_code);
    const auto incoming_operation = static_cast<ScalarPatchOp>(incoming.op_code);
    // 未知基值上的浮点 ADD 不能重分组，也不能用随后的 SET 隐藏中间溢出。
    if constexpr (std::is_floating_point_v<Value>) {
        if (target_operation != ScalarPatchOp::SET) return false;
    }
    if (incoming_operation == ScalarPatchOp::SET) { target = incoming; return true; }
    if (target_operation != ScalarPatchOp::SET && target_operation != incoming_operation) return false;
    Value left = ReadScalarPatchValue<Value>(target), right = ReadScalarPatchValue<Value>(incoming), result{};
    switch (incoming_operation) {
        case ScalarPatchOp::ADD: result = static_cast<Value>(left + right); break;
        case ScalarPatchOp::BIT_OR:
            if constexpr (std::is_integral_v<Value>) result = static_cast<Value>(left | right);
            else return false;
            break;
        case ScalarPatchOp::BIT_AND:
            if constexpr (std::is_integral_v<Value>) result = static_cast<Value>(left & right);
            else return false;
            break;
        case ScalarPatchOp::SET: break;
    }
    if constexpr (std::is_floating_point_v<Value>) { if (!std::isfinite(result)) return false; }
    WriteScalarPatchValue(target,result);
    return true;
}
} // namespace detail

// true 才能删除 incoming；false 保持 target 不变，调用者必须保留两项。
template<class Patch>
[[nodiscard]] inline bool TryFoldConsecutivePatch(Patch& target, const Patch& incoming) noexcept {
    if (GetPatchFieldIdentity(target) != GetPatchFieldIdentity(incoming) || target.data_type != incoming.data_type ||
        target.reserved_flags != incoming.reserved_flags || ValidateScalarPatch(target) != ErrorCode::SUCCESS ||
        ValidateScalarPatch(incoming) != ErrorCode::SUCCESS) return false;
    switch (static_cast<ScalarPatchType>(target.data_type)) {
        case ScalarPatchType::U8: return detail::FoldScalarValues<u8>(target,incoming);
        case ScalarPatchType::U16: return detail::FoldScalarValues<u16>(target,incoming);
        case ScalarPatchType::U32: return detail::FoldScalarValues<u32>(target,incoming);
        case ScalarPatchType::U64: return detail::FoldScalarValues<u64>(target,incoming);
        case ScalarPatchType::F32: return detail::FoldScalarValues<f32>(target,incoming);
        case ScalarPatchType::F64: return detail::FoldScalarValues<f64>(target,incoming);
    }
    return false;
}

} // namespace worldloom::core
