#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/wasm_sandbox.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace worldloom::package {

using namespace worldloom::core;
using namespace worldloom::driver;

#pragma pack(push, 1)
struct alignas(64) WasmFFIContextPOD {
    uint32_t mod_id;
    uint32_t active_patches_emitted;
    uint64_t fuel_consumed_in_ffi;
    uint64_t linear_memory_base_ptr;
    uint32_t linear_memory_size_bytes;
    uint32_t last_error_code;
    std::array<uint32_t, 4> host_call_counts;
    uint8_t  reserved_padding[16];
};
#pragma pack(pop)

static_assert(sizeof(WasmFFIContextPOD) == 64, "WasmFFIContextPOD must be exactly 64 bytes");
static_assert(alignof(WasmFFIContextPOD) == 64, "WasmFFIContextPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<WasmFFIContextPOD>, "WasmFFIContextPOD must be POD");

struct alignas(8) ComponentTransformPOD {
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

class IEntityStateSnapshotProvider {
public:
    virtual ~IEntityStateSnapshotProvider() = default;
    [[nodiscard]] virtual bool GetPosition(
        kernel::PersistentIdentity entity,
        ComponentTransformPOD& out_pos
    ) const noexcept = 0;
    [[nodiscard]] virtual size_t QueryEntitiesInRadius(
        double center_x, double center_y, double radius,
        std::span<u64> out_entity_ids
    ) const noexcept = 0;
};

/**
 * @brief Wasm Host-Guest FFI bridge backed by PersistentIdentity & WorldPatchBatch.
 */
class WasmFFIBindingManager {
public:
    WasmFFIBindingManager(
        WasmSandboxInstance& sandbox,
        WorldPatchBatch& patch_batch,
        const IEntityStateSnapshotProvider* state_provider = nullptr
    ) noexcept
        : sandbox_(sandbox),
          patch_batch_(patch_batch),
          state_provider_(state_provider) {
        ffi_ctx_.mod_id = sandbox.GetPOD().mod_id;
        ffi_ctx_.active_patches_emitted = 0;
        ffi_ctx_.fuel_consumed_in_ffi = 0;
        ffi_ctx_.linear_memory_base_ptr = sandbox.GetMemory().BaseAddress();
        ffi_ctx_.linear_memory_size_bytes = sandbox.GetMemory().SizeBytes();
        ffi_ctx_.last_error_code = 0;
        ffi_ctx_.host_call_counts.fill(0);
        std::memset(ffi_ctx_.reserved_padding, 0, sizeof(ffi_ctx_.reserved_padding));
    }

    void SyncContextWithSandbox() noexcept {
        ffi_ctx_.linear_memory_base_ptr = sandbox_.GetMemory().BaseAddress();
        ffi_ctx_.linear_memory_size_bytes = sandbox_.GetMemory().SizeBytes();
    }

    void SetStateProvider(const IEntityStateSnapshotProvider* provider) noexcept {
        state_provider_ = provider;
    }

    [[nodiscard]] bool ValidateWasmRange(uint32_t offset, uint32_t len) const noexcept {
        return sandbox_.GetMemory().IsRangeValid(offset, len);
    }

    [[nodiscard]] int32_t HostGetTransform(
        uint64_t entity_id,
        uint32_t out_wasm_offset
    ) noexcept {
        if (!ConsumeHostFuel(FuelCost::kHostCall)) return -1;
        if (!ValidateWasmRange(out_wasm_offset, sizeof(ComponentTransformPOD))) [[unlikely]] {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
            return -1;
        }
        const kernel::PersistentIdentity id{entity_id};
        if (state_provider_ == nullptr || !id.IsValid()) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_HANDLE_INVALID_INDEX);
            return -2;
        }
        ComponentTransformPOD pos{};
        if (!state_provider_->GetPosition(id, pos)) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_HANDLE_INVALID_INDEX);
            return -2;
        }
        SyncContextWithSandbox();
        std::memcpy(sandbox_.GetMemory().Data() + out_wasm_offset, &pos, sizeof(ComponentTransformPOD));
        ffi_ctx_.host_call_counts[0]++;
        return 0;
    }

    [[nodiscard]] int32_t HostQuerySpatialEntities(
        double center_x,
        double center_y,
        double radius,
        uint32_t out_ids_wasm_offset,
        uint32_t max_count
    ) noexcept {
        if (!ConsumeHostFuel(FuelCost::kHostCall * 2)) return -1;
        const uint64_t required_bytes = static_cast<uint64_t>(max_count) * sizeof(uint64_t);
        if (!std::isfinite(center_x) || !std::isfinite(center_y) || !std::isfinite(radius) || radius < 0 ||
            required_bytes > std::numeric_limits<uint32_t>::max() ||
            !ValidateWasmRange(out_ids_wasm_offset, static_cast<uint32_t>(required_bytes))) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
            return -1;
        }
        if (state_provider_ == nullptr || max_count == 0) return 0;
        try {
            std::vector<u64> buffer(max_count);
            const size_t found = state_provider_->QueryEntitiesInRadius(center_x, center_y, radius, buffer);
            if (found > max_count) {
                ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
                return -1;
            }
            SyncContextWithSandbox();
            if (found) {
                std::memcpy(sandbox_.GetMemory().Data() + out_ids_wasm_offset,
                    buffer.data(), found * sizeof(u64));
            }
            ffi_ctx_.host_call_counts[2]++;
            ffi_ctx_.last_error_code = 0;
            return static_cast<int32_t>(found);
        } catch (...) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
            return -1;
        }
    }

    [[nodiscard]] int32_t HostEmitFieldPatch(
        uint64_t entity_id,
        uint32_t field_id,
        uint8_t op_code,
        uint64_t payload_val_u64
    ) noexcept {
        if (!ConsumeHostFuel(FuelCost::kHostCall)) return -1;
        const kernel::PersistentIdentity id{entity_id};
        WorldFieldPatch patch{};
        patch.entity = id;
        patch.field_id = field_id;
        patch.op = static_cast<WorldPatchOp>(op_code);
        patch.value = kernel::PropertyValue(static_cast<u64>(payload_val_u64));
        if (patch.Validate() != ErrorCode::SUCCESS) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_PATCH_INVALID_OPCODE);
            return -2;
        }
        try {
            if (!patch_batch_.Push(std::move(patch))) {
                ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_PATCH_INVALID_DATA_TYPE);
                return -2;
            }
        } catch (...) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_PATCH_BUFFER_OVERFLOW);
            return -3;
        }
        ffi_ctx_.active_patches_emitted++;
        ffi_ctx_.host_call_counts[3]++;
        return 0;
    }

    [[nodiscard]] int32_t HostEmitRealPatch(
        uint64_t entity_id,
        uint32_t field_id,
        uint8_t op_code,
        double payload_val_f64
    ) noexcept {
        if (!ConsumeHostFuel(FuelCost::kHostCall)) return -1;
        WorldFieldPatch patch{};
        patch.entity = kernel::PersistentIdentity{entity_id};
        patch.field_id = field_id;
        patch.op = static_cast<WorldPatchOp>(op_code);
        patch.value = kernel::PropertyValue(payload_val_f64);
        if (patch.Validate() != ErrorCode::SUCCESS) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_PATCH_NONFINITE_VALUE);
            return -2;
        }
        try {
            if (!patch_batch_.Push(std::move(patch))) return -2;
        } catch (...) {
            ffi_ctx_.last_error_code = static_cast<uint32_t>(ErrorCode::ERR_PATCH_BUFFER_OVERFLOW);
            return -3;
        }
        ffi_ctx_.active_patches_emitted++;
        ffi_ctx_.host_call_counts[3]++;
        return 0;
    }

    [[nodiscard]] int64_t HostGetWorldTick(uint64_t current_tick) noexcept {
        if (!ConsumeHostFuel(FuelCost::kHostCall)) return -1;
        ffi_ctx_.host_call_counts[1]++;
        return std::bit_cast<int64_t>(current_tick);
    }

    [[nodiscard]] WasmFFIContextPOD& GetContext() noexcept { return ffi_ctx_; }
    [[nodiscard]] const WasmFFIContextPOD& GetContext() const noexcept { return ffi_ctx_; }
    [[nodiscard]] WorldPatchBatch& GetPatchBatch() noexcept { return patch_batch_; }

private:
    [[nodiscard]] bool ConsumeHostFuel(uint64_t amount) noexcept {
        const auto before = sandbox_.RemainingFuel();
        const bool consumed = sandbox_.ConsumeFuel(amount);
        ffi_ctx_.fuel_consumed_in_ffi += before - sandbox_.RemainingFuel();
        ffi_ctx_.last_error_code = consumed ? 0 : static_cast<uint32_t>(sandbox_.LastTrapCode());
        return consumed;
    }

    WasmSandboxInstance& sandbox_;
    WorldPatchBatch& patch_batch_;
    const IEntityStateSnapshotProvider* state_provider_;
    WasmFFIContextPOD ffi_ctx_;
};

} // namespace worldloom::package
