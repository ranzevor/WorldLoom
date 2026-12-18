#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/package/host_ffi_binding.hpp>
#include <worldloom/package/wasm_sandbox.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::package {

// WebAssembly 1.0 MVP value types.
enum class WasmValType : uint8_t {
    I32 = 0x7Fu,
    I64 = 0x7Eu,
    F32 = 0x7Du,
    F64 = 0x7Cu,
};

struct WasmValue {
    WasmValType type{WasmValType::I32};
    uint64_t raw{0};

    [[nodiscard]] static constexpr WasmValue MakeI32(int32_t v) noexcept {
        return WasmValue{WasmValType::I32, static_cast<uint64_t>(static_cast<uint32_t>(v))};
    }
    [[nodiscard]] static constexpr WasmValue MakeU32(uint32_t v) noexcept {
        return WasmValue{WasmValType::I32, static_cast<uint64_t>(v)};
    }
    [[nodiscard]] static constexpr WasmValue MakeI64(int64_t v) noexcept {
        return WasmValue{WasmValType::I64, static_cast<uint64_t>(v)};
    }
    [[nodiscard]] static constexpr WasmValue MakeU64(uint64_t v) noexcept {
        return WasmValue{WasmValType::I64, v};
    }
    [[nodiscard]] static inline WasmValue MakeF32(float v) noexcept {
        if (std::isnan(v)) return WasmValue{WasmValType::F32, 0x7FC00000ULL};
        return WasmValue{WasmValType::F32, static_cast<uint64_t>(std::bit_cast<uint32_t>(v))};
    }
    [[nodiscard]] static inline WasmValue MakeF64(double v) noexcept {
        if (std::isnan(v)) return WasmValue{WasmValType::F64, 0x7FF8000000000000ULL};
        return WasmValue{WasmValType::F64, std::bit_cast<uint64_t>(v)};
    }

    [[nodiscard]] constexpr int32_t AsI32() const noexcept {
        return static_cast<int32_t>(static_cast<uint32_t>(raw & 0xFFFFFFFFULL));
    }
    [[nodiscard]] constexpr uint32_t AsU32() const noexcept {
        return static_cast<uint32_t>(raw & 0xFFFFFFFFULL);
    }
    [[nodiscard]] constexpr int64_t AsI64() const noexcept {
        return static_cast<int64_t>(raw);
    }
    [[nodiscard]] constexpr uint64_t AsU64() const noexcept {
        return raw;
    }
    [[nodiscard]] inline float AsF32() const noexcept {
        return std::bit_cast<float>(static_cast<uint32_t>(raw & 0xFFFFFFFFULL));
    }
    [[nodiscard]] inline double AsF64() const noexcept {
        return std::bit_cast<double>(raw);
    }
};

struct WasmFuncType {
    std::vector<WasmValType> params{};
    std::vector<WasmValType> results{};

    [[nodiscard]] bool operator==(const WasmFuncType&) const = default;
};

enum class WasmImportKind : uint8_t {
    FUNC = 0x00u,
    TABLE = 0x01u,
    MEMORY = 0x02u,
    GLOBAL = 0x03u,
};

struct WasmImportEntry {
    std::string module{};
    std::string name{};
    WasmImportKind kind{WasmImportKind::FUNC};
    uint32_t type_index{0};
    uint32_t min_limits{0};
    uint32_t max_limits{0};
    bool has_max_limit{false};
    WasmValType global_type{WasmValType::I32};
    bool global_mutable{false};
};

struct WasmGlobalDef {
    WasmValType type{WasmValType::I32};
    bool is_mutable{false};
    WasmValue init_value{};
    bool init_from_global{false};
    uint32_t init_global_index{0};
};

enum class WasmExportKind : uint8_t {
    FUNC = 0x00u,
    TABLE = 0x01u,
    MEMORY = 0x02u,
    GLOBAL = 0x03u,
};

struct WasmExportEntry {
    std::string name{};
    WasmExportKind kind{WasmExportKind::FUNC};
    uint32_t index{0};
};

struct WasmElemSegment {
    uint32_t table_index{0};
    uint32_t offset{0};
    bool offset_from_global{false};
    uint32_t offset_global_index{0};
    std::vector<uint32_t> func_indices{};
};

struct WasmDataSegment {
    uint32_t mem_index{0};
    uint32_t offset{0};
    bool offset_from_global{false};
    uint32_t offset_global_index{0};
    std::vector<uint8_t> bytes{};
};

struct WasmDecodedInstr {
    uint8_t opcode{0};
    uint32_t imm0{0};
    uint32_t imm1{0};
    uint64_t raw_const{0};
    // For structured control flow:
    // block/loop/if -> end_pc points at matching OP_END; else_pc points at OP_ELSE (0 if none)
    // br_table targets stored in function.br_tables[imm0]
    uint32_t else_pc{0};
    uint32_t end_pc{0};
    uint32_t param_arity{0};
    uint32_t result_arity{0};
};

struct WasmDefinedFunc {
    uint32_t type_index{0};
    std::vector<WasmValType> locals{};
    std::vector<WasmDecodedInstr> code{};
    std::vector<std::vector<uint32_t>> br_tables{};
};

namespace wasm_vm_detail {

inline constexpr uint32_t kMaxWasmTypes = 4096u;
inline constexpr uint32_t kMaxWasmFunctions = 4096u;
inline constexpr uint32_t kMaxWasmLocalsPerFunc = 4096u;
inline constexpr uint32_t kMaxWasmTableElems = 4096u;
inline constexpr uint32_t kMaxWasmInstrsPerFunc = 262144u;

class ByteReader {
public:
    explicit ByteReader(std::span<const uint8_t> data) noexcept : data_(data), pos_(0) {}

    [[nodiscard]] size_t Pos() const noexcept { return pos_; }
    [[nodiscard]] size_t Remaining() const noexcept { return data_.size() - pos_; }
    [[nodiscard]] bool AtEnd() const noexcept { return pos_ >= data_.size(); }

    [[nodiscard]] bool ReadByte(uint8_t& out) noexcept {
        if (pos_ >= data_.size()) return false;
        out = data_[pos_++];
        return true;
    }

    [[nodiscard]] bool ReadBytes(size_t count, std::span<const uint8_t>& out) noexcept {
        if (count > Remaining()) return false;
        out = data_.subspan(pos_, count);
        pos_ += count;
        return true;
    }

    [[nodiscard]] bool Skip(size_t count) noexcept {
        if (count > Remaining()) return false;
        pos_ += count;
        return true;
    }

    [[nodiscard]] bool ReadU32(uint32_t& out) noexcept {
        uint32_t result = 0;
        uint32_t shift = 0;
        for (int i = 0; i < 5; ++i) {
            uint8_t b = 0;
            if (!ReadByte(b)) return false;
            if (i == 4 && (b & 0xF0u) != 0u) return false;
            result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0u) {
                out = result;
                return true;
            }
            shift += 7u;
        }
        return false;
    }

    [[nodiscard]] bool ReadS32(int32_t& out) noexcept {
        uint32_t result = 0;
        uint32_t shift = 0;
        uint8_t b = 0;
        for (int i = 0; i < 5; ++i) {
            if (!ReadByte(b)) return false;
            result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
            shift += 7u;
            if ((b & 0x80u) == 0u) {
                if (i == 4) {
                    const uint8_t sign_bits = b & 0x78u;
                    const bool neg = (b & 0x08u) != 0u;
                    if ((!neg && sign_bits != 0x00u) || (neg && sign_bits != 0x78u)) return false;
                }
                if (shift < 32u && (b & 0x40u) != 0u) {
                    result |= (~0U) << shift;
                }
                out = static_cast<int32_t>(result);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool ReadS64(int64_t& out) noexcept {
        uint64_t result = 0;
        uint32_t shift = 0;
        uint8_t b = 0;
        for (int i = 0; i < 10; ++i) {
            if (!ReadByte(b)) return false;
            result |= static_cast<uint64_t>(b & 0x7Fu) << shift;
            shift += 7u;
            if ((b & 0x80u) == 0u) {
                if (i == 9) {
                    const bool neg = (b & 0x01u) != 0u;
                    const uint8_t sign_bits = b & 0x7Eu;
                    if ((!neg && sign_bits != 0x00u) || (neg && sign_bits != 0x7Eu)) return false;
                }
                if (shift < 64u && (b & 0x40u) != 0u) {
                    result |= (~0ULL) << shift;
                }
                out = static_cast<int64_t>(result);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool ReadF32Raw(uint32_t& out) noexcept {
        std::span<const uint8_t> s;
        if (!ReadBytes(4, s)) return false;
        out = static_cast<uint32_t>(s[0]) |
              (static_cast<uint32_t>(s[1]) << 8u) |
              (static_cast<uint32_t>(s[2]) << 16u) |
              (static_cast<uint32_t>(s[3]) << 24u);
        return true;
    }

    [[nodiscard]] bool ReadF64Raw(uint64_t& out) noexcept {
        std::span<const uint8_t> s;
        if (!ReadBytes(8, s)) return false;
        out = 0;
        for (size_t i = 0; i < 8; ++i) {
            out |= static_cast<uint64_t>(s[i]) << (i * 8u);
        }
        return true;
    }

    [[nodiscard]] bool ReadString(std::string& out) {
        uint32_t len = 0;
        if (!ReadU32(len) || len > Remaining()) return false;
        std::span<const uint8_t> raw;
        if (!ReadBytes(len, raw)) return false;
        std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
        if (!core::ValidUtf8(text)) return false;
        out = std::move(text);
        return true;
    }

    [[nodiscard]] bool ReadValType(WasmValType& out) noexcept {
        uint8_t b = 0;
        if (!ReadByte(b)) return false;
        switch (b) {
            case 0x7Fu: out = WasmValType::I32; return true;
            case 0x7Eu: out = WasmValType::I64; return true;
            case 0x7Du: out = WasmValType::F32; return true;
            case 0x7Cu: out = WasmValType::F64; return true;
            default: return false;
        }
    }

    [[nodiscard]] bool ReadLimits(uint32_t& out_min, uint32_t& out_max, bool& out_has_max) noexcept {
        uint8_t flags = 0;
        if (!ReadByte(flags) || (flags != 0x00u && flags != 0x01u)) return false;
        if (!ReadU32(out_min)) return false;
        out_has_max = (flags == 0x01u);
        if (out_has_max) {
            if (!ReadU32(out_max) || out_max < out_min) return false;
        } else {
            out_max = 0;
        }
        return true;
    }

    [[nodiscard]] bool ReadConstExpr(
        WasmValue& out_val,
        bool& out_from_global,
        uint32_t& out_global_idx
    ) noexcept {
        uint8_t op = 0;
        if (!ReadByte(op)) return false;
        out_from_global = false;
        out_global_idx = 0;
        switch (op) {
            case 0x41u: {
                int32_t v = 0;
                if (!ReadS32(v)) return false;
                out_val = WasmValue::MakeI32(v);
                break;
            }
            case 0x42u: {
                int64_t v = 0;
                if (!ReadS64(v)) return false;
                out_val = WasmValue::MakeI64(v);
                break;
            }
            case 0x43u: {
                uint32_t raw = 0;
                if (!ReadF32Raw(raw)) return false;
                out_val = WasmValue{WasmValType::F32, static_cast<uint64_t>(raw)};
                break;
            }
            case 0x44u: {
                uint64_t raw = 0;
                if (!ReadF64Raw(raw)) return false;
                out_val = WasmValue{WasmValType::F64, raw};
                break;
            }
            case 0x23u: {
                if (!ReadU32(out_global_idx)) return false;
                out_from_global = true;
                break;
            }
            default:
                return false;
        }
        uint8_t end_op = 0;
        return ReadByte(end_op) && end_op == 0x0Bu;
    }

private:
    std::span<const uint8_t> data_;
    size_t pos_;
};

[[nodiscard]] inline bool FailDiag(std::string* diag, std::string_view msg) {
    if (diag) *diag = std::string(msg);
    return false;
}

template <typename T>
[[nodiscard]] inline T TruncF64ToInt(double v, bool& ok) noexcept;

template <>
[[nodiscard]] inline int32_t TruncF64ToInt<int32_t>(double v, bool& ok) noexcept {
    if (std::isnan(v) || v <= -2147483649.0 || v >= 2147483648.0) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<int32_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline uint32_t TruncF64ToInt<uint32_t>(double v, bool& ok) noexcept {
    if (std::isnan(v) || v <= -1.0 || v >= 4294967296.0) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint32_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline int64_t TruncF64ToInt<int64_t>(double v, bool& ok) noexcept {
    // 2^63 as double is exact (9223372036854775808.0).
    if (std::isnan(v) || v < -9223372036854775808.0 || v >= 9223372036854775808.0) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<int64_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline uint64_t TruncF64ToInt<uint64_t>(double v, bool& ok) noexcept {
    // 2^64 as double is exact (18446744073709551616.0).
    if (std::isnan(v) || v <= -1.0 || v >= 18446744073709551616.0) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint64_t>(std::trunc(v));
}

template <typename T>
[[nodiscard]] inline T TruncF32ToInt(float v, bool& ok) noexcept;

template <>
[[nodiscard]] inline int32_t TruncF32ToInt<int32_t>(float v, bool& ok) noexcept {
    if (std::isnan(v) || v < -2147483648.0f || v >= 2147483648.0f) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<int32_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline uint32_t TruncF32ToInt<uint32_t>(float v, bool& ok) noexcept {
    if (std::isnan(v) || v <= -1.0f || v >= 4294967296.0f) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint32_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline int64_t TruncF32ToInt<int64_t>(float v, bool& ok) noexcept {
    if (std::isnan(v) || v < -9223372036854775808.0f || v >= 9223372036854775808.0f) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<int64_t>(std::trunc(v));
}

template <>
[[nodiscard]] inline uint64_t TruncF32ToInt<uint64_t>(float v, bool& ok) noexcept {
    if (std::isnan(v) || v <= -1.0f || v >= 18446744073709551616.0f) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint64_t>(std::trunc(v));
}

template <typename F>
[[nodiscard]] inline F WasmNearest(F v) noexcept {
    if (std::isnan(v) || std::isinf(v) || v == static_cast<F>(0)) return v;
    const F c = std::ceil(v);
    const F f = std::floor(v);
    const F df = v - f;
    const F dc = c - v;
    if (df < dc) return f;
    if (dc < df) return c;
    // Halfway: round to even.
    const F half_c = c * static_cast<F>(0.5);
    return (std::floor(half_c) == half_c) ? c : f;
}

template <typename F>
[[nodiscard]] inline F WasmMin(F a, F b) noexcept {
    if (std::isnan(a) || std::isnan(b)) return std::numeric_limits<F>::quiet_NaN();
    if (a == b) return std::signbit(a) ? a : b; // preserve -0.0
    return a < b ? a : b;
}

template <typename F>
[[nodiscard]] inline F WasmMax(F a, F b) noexcept {
    if (std::isnan(a) || std::isnan(b)) return std::numeric_limits<F>::quiet_NaN();
    if (a == b) return std::signbit(a) ? b : a; // preserve +0.0
    return a > b ? a : b;
}

inline void AppendU32Leb(std::vector<uint8_t>& out, uint32_t value) {
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7Fu);
        value >>= 7u;
        if (value != 0u) byte |= 0x80u;
        out.push_back(byte);
    } while (value != 0u);
}

inline void AppendS32Leb(std::vector<uint8_t>& out, int32_t value) {
    bool more = true;
    while (more) {
        uint8_t byte = static_cast<uint8_t>(value & 0x7F);
        value >>= 7;
        const bool sign_bit = (byte & 0x40u) != 0u;
        if ((value == 0 && !sign_bit) || (value == -1 && sign_bit)) {
            more = false;
        } else {
            byte |= 0x80u;
        }
        out.push_back(byte);
    }
}

inline void AppendS64Leb(std::vector<uint8_t>& out, int64_t value) {
    bool more = true;
    while (more) {
        uint8_t byte = static_cast<uint8_t>(value & 0x7F);
        value >>= 7;
        const bool sign_bit = (byte & 0x40u) != 0u;
        if ((value == 0 && !sign_bit) || (value == -1 && sign_bit)) {
            more = false;
        } else {
            byte |= 0x80u;
        }
        out.push_back(byte);
    }
}

inline void AppendName(std::vector<uint8_t>& out, std::string_view text) {
    AppendU32Leb(out, static_cast<uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

inline void AppendSection(std::vector<uint8_t>& module_out, uint8_t section_id, const std::vector<uint8_t>& payload) {
    module_out.push_back(section_id);
    AppendU32Leb(module_out, static_cast<uint32_t>(payload.size()));
    module_out.insert(module_out.end(), payload.begin(), payload.end());
}

} // namespace wasm_vm_detail

// Decoded and structurally validated WebAssembly 1.0 MVP module.
class WasmBytecodeModule {
public:
    WasmBytecodeModule() = default;

    [[nodiscard]] static bool Decode(
        std::span<const uint8_t> bytes,
        WasmBytecodeModule& out,
        std::string* diag = nullptr
    );

    [[nodiscard]] const std::vector<uint8_t>& RawBytes() const noexcept { return raw_bytes_; }
    [[nodiscard]] const std::vector<WasmFuncType>& Types() const noexcept { return types_; }
    [[nodiscard]] const std::vector<WasmImportEntry>& Imports() const noexcept { return imports_; }
    [[nodiscard]] const std::vector<uint32_t>& ImportedFuncTypes() const noexcept { return imported_func_types_; }
    [[nodiscard]] const std::vector<uint32_t>& FuncTypeIndices() const noexcept { return func_type_indices_; }
    [[nodiscard]] const std::vector<WasmDefinedFunc>& DefinedFuncs() const noexcept { return defined_funcs_; }
    [[nodiscard]] const std::vector<WasmGlobalDef>& Globals() const noexcept { return globals_; }
    [[nodiscard]] const std::vector<WasmExportEntry>& Exports() const noexcept { return exports_; }
    [[nodiscard]] const std::vector<WasmElemSegment>& Elements() const noexcept { return elements_; }
    [[nodiscard]] const std::vector<WasmDataSegment>& DataSegments() const noexcept { return data_segments_; }
    [[nodiscard]] std::optional<uint32_t> StartFunc() const noexcept { return start_func_; }

    [[nodiscard]] bool HasMemory() const noexcept { return has_memory_; }
    [[nodiscard]] uint16_t InitialMemoryPages() const noexcept { return mem_initial_pages_; }
    [[nodiscard]] uint16_t MaxMemoryPages() const noexcept { return mem_max_pages_; }
    [[nodiscard]] uint32_t ImportedGlobalCount() const noexcept { return imported_global_count_; }
    [[nodiscard]] uint32_t TableInitialSize() const noexcept { return table_initial_size_; }

    [[nodiscard]] uint32_t TotalFuncCount() const noexcept {
        return static_cast<uint32_t>(imported_func_types_.size() + func_type_indices_.size());
    }

    [[nodiscard]] const WasmFuncType& GetFuncTypeByIndex(uint32_t func_idx) const;

    [[nodiscard]] std::optional<uint32_t> FindExportedFunc(std::string_view name) const noexcept;

private:
    struct CtrlParseFrame {
        uint8_t kind{0x02u}; // 0x02=block, 0x03=loop, 0x04=if, 0xFF=func root
        uint32_t start_pc{0};
        uint32_t else_pc{0};
    };

    [[nodiscard]] static bool DecodeBlockType(
        const WasmBytecodeModule& mod,
        wasm_vm_detail::ByteReader& br,
        uint32_t& out_params,
        uint32_t& out_results
    ) noexcept;

    [[nodiscard]] static bool DecodeFunctionBody(
        const WasmBytecodeModule& mod,
        uint32_t defined_idx,
        std::span<const uint8_t> body,
        WasmDefinedFunc& out_fn,
        std::string* diag
    );

    std::vector<uint8_t> raw_bytes_{};
    std::vector<WasmFuncType> types_{};
    std::vector<WasmImportEntry> imports_{};
    std::vector<uint32_t> imported_func_types_{};
    std::vector<uint32_t> func_type_indices_{};
    std::vector<WasmDefinedFunc> defined_funcs_{};
    std::vector<WasmGlobalDef> globals_{};
    std::vector<WasmExportEntry> exports_{};
    std::vector<WasmElemSegment> elements_{};
    std::vector<WasmDataSegment> data_segments_{};
    std::optional<uint32_t> start_func_{};
    bool has_memory_{false};
    uint16_t mem_initial_pages_{0};
    uint16_t mem_max_pages_{kMaxWasmPagesAllowed};
    bool has_table_{false};
    uint32_t table_initial_size_{0};
    uint32_t table_max_size_{0};
    uint32_t imported_table_count_{0};
    uint32_t imported_global_count_{0};
};

// Programmatic WebAssembly 1.0 MVP binary assembler for host-compiled modules & tests.
class WasmBinaryBuilder {
public:
    [[nodiscard]] uint32_t AddType(std::vector<WasmValType> params, std::vector<WasmValType> results);

    [[nodiscard]] uint32_t AddImportFunc(
        std::string module,
        std::string name,
        std::vector<WasmValType> params,
        std::vector<WasmValType> results
    );

    void SetMemory(uint16_t min_pages, uint16_t max_pages, bool export_memory = true, std::string export_name = "memory");

    [[nodiscard]] uint32_t AddGlobal(WasmValType type, bool is_mutable, WasmValue init_val);

    void AddDataSegment(uint32_t offset, std::vector<uint8_t> bytes);

    [[nodiscard]] uint32_t AddFunction(
        std::vector<WasmValType> params,
        std::vector<WasmValType> results,
        std::vector<WasmValType> locals,
        std::vector<uint8_t> body_without_end_or_with_end,
        std::string export_name = ""
    );

    [[nodiscard]] std::vector<uint8_t> Build() const;

    [[nodiscard]] uint32_t ImportedFuncCount() const noexcept { return static_cast<uint32_t>(imports_.size()); }

private:
    struct ImportFunc {
        std::string module;
        std::string name;
        uint32_t type_index;
    };
    struct GlobalSpec {
        WasmValType type;
        bool is_mutable;
        WasmValue init_val;
    };
    struct FuncSpec {
        uint32_t type_index;
        std::vector<WasmValType> locals;
        std::vector<uint8_t> code;
        std::string export_name;
    };
    struct DataSpec {
        uint32_t offset;
        std::vector<uint8_t> bytes;
    };

    std::vector<WasmFuncType> types_;
    std::vector<ImportFunc> imports_;
    std::vector<GlobalSpec> globals_;
    std::vector<FuncSpec> funcs_;
    std::vector<DataSpec> data_;
    bool has_memory_{false};
    uint16_t mem_min_{1};
    uint16_t mem_max_{kMaxWasmPagesAllowed};
    bool export_memory_{true};
    std::string memory_export_name_{"memory"};
};

// Fuel-metered WebAssembly 1.0 MVP stack-machine host integrated with WasmSandboxInstance & WasmFFIBindingManager.
class WasmSandboxHost {
public:
    using HostImportCallback = std::function<ErrorCode(
        WasmSandboxInstance&,
        std::span<const WasmValue>,
        std::vector<WasmValue>&,
        std::string* diag
    )>;

    struct HostImportBinding {
        std::string module;
        std::string name;
        HostImportCallback callback;
    };

    using HostCallPolicyFn = std::function<bool(
        std::string_view kind,
        std::string_view target,
        core::CommonServiceError* out_error
    )>;

    void ClearHostImports();

    void RegisterHostImport(std::string module, std::string name, HostImportCallback cb);

    // Standard WorldLoom FFI host imports mapped onto WasmFFIBindingManager & ExecutionBinding policy checks.
    void BindWorldLoomHostImports(
        WasmFFIBindingManager* ffi,
        HostCallPolicyFn policy_fn = {},
        std::optional<core::Value>* staged_candidate = nullptr,
        uint64_t world_tick = 0
    );

    [[nodiscard]] ErrorCode Instantiate(
        const WasmBytecodeModule& module,
        WasmSandboxInstance& sandbox,
        uint16_t max_pages_cap = kMaxWasmPagesAllowed,
        std::string* diag = nullptr
    );

    [[nodiscard]] ErrorCode CallExport(
        std::string_view export_name,
        std::span<const WasmValue> args,
        std::vector<WasmValue>& out_results,
        std::string* diag = nullptr,
        uint32_t max_call_depth = 256u
    );

    [[nodiscard]] uint64_t InstructionsExecuted() const noexcept { return instructions_executed_; }
    [[nodiscard]] WasmSandboxInstance* Sandbox() const noexcept { return sandbox_; }

private:
    struct CtrlLabel {
        uint8_t kind{0x02u}; // 0x02=block, 0x03=loop, 0x04=if, 0xFF=func_root
        uint32_t start_pc{0};
        uint32_t end_pc{0};
        uint32_t br_arity{0};
        size_t stack_height{0};
    };

    [[nodiscard]] ErrorCode CallFunctionIndex(
        uint32_t func_idx,
        std::span<const WasmValue> args,
        std::vector<WasmValue>& out_results,
        std::string* diag,
        uint32_t max_call_depth
    );

    [[nodiscard]] static ErrorCode ExecuteNumericOp(uint8_t op, std::vector<WasmValue>& st) noexcept;

    const WasmBytecodeModule* module_{nullptr};
    WasmSandboxInstance* sandbox_{nullptr};
    bool instantiated_{false};
    uint64_t instructions_executed_{0};
    std::vector<HostImportBinding> host_imports_{};
    std::vector<HostImportCallback> resolved_imports_{};
    std::vector<WasmValue> globals_{};
    std::vector<std::optional<uint32_t>> table_funcs_{};
};

// IWorldDriver adapter executing a validated .wasm module with transactional WorldPatchBatch commit.
class WasmDriverAdapter final : public driver::IWorldDriver {
public:
    WasmDriverAdapter(
        std::shared_ptr<const WasmBytecodeModule> module,
        uint32_t mod_id = 1u,
        uint64_t fuel_budget = kDefaultFuelBudgetPerTick,
        const IEntityStateSnapshotProvider* state_provider = nullptr,
        std::string entry_export = "worldloom_step"
    );

    [[nodiscard]] ErrorCode Initialize(const driver::WorldDriverInitParams& params) noexcept override;

    [[nodiscard]] ErrorCode Step(
        const driver::WorldDriverContext& ctx,
        driver::WorldPatchBatch& out_patches
    ) noexcept override;

    [[nodiscard]] ErrorCode Shutdown() noexcept override;

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "wasm_bytecode_driver"; }
    [[nodiscard]] WasmSandboxInstance* Sandbox() noexcept { return sandbox_.get(); }

private:
    std::shared_ptr<const WasmBytecodeModule> module_;
    uint32_t mod_id_;
    uint64_t fuel_budget_;
    const IEntityStateSnapshotProvider* state_provider_;
    std::string entry_export_;
    std::string capability_key_{"wasm.extension"};
    u32 priority_{100};
    bool initialized_{false};
    std::unique_ptr<WasmSandboxInstance> sandbox_{};
    std::unique_ptr<WasmSandboxHost> host_{};
};

} // namespace worldloom::package
