// 完整关系编解码逐分配失败：来源、非空旧输出和借用文本保持，关闭注入后用同一输入重试。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";
std::size_t offset = 0, checks = 0;
bool core_completed = false, measure_only = false, single_offset = false;
std::size_t requested_offset = 0;
std::string_view requested_mode = "all";

void Disarm() noexcept { armed = false; }
void Arm(std::size_t point) noexcept {
    remaining = point;
    calls = 0;
    injected = false;
    core_completed = false;
    armed = true;
}
void ObserveAllocation() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) Disarm();
        throw std::bad_alloc();
    }
    --remaining;
}
}

#if defined(_MSC_VER)
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size) {
    ObserveAllocation();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    const auto rounded = (bytes + align - 1) / align * align;
    if (auto* value = std::aligned_alloc(align, rounded)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete[](value, alignment);
}
#undef WORLDLOOM_TEST_ALLOCATOR_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
constexpr u32 kBorrowedField = 42;

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        Disarm();
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d core_completed=%d reason=%s\n",
            stage, mode, offset, injected, core_completed, reason);
        std::exit(1);
    }
}
struct Result {
    std::size_t allocations = 0;
    bool threw = false;
    bool retried = false;
};
struct Case {
    const char* name;
    bool encode = false;
    bool diagnostic = false;
    bool alias = false;
    bool truncated = false;
    bool invalid_version = false;
    bool invalid_semantic = false;
    [[nodiscard]] bool Valid() const noexcept { return !truncated && !invalid_version && !invalid_semantic; }
};
constexpr std::array kCases{
    Case{"encode", true},
    Case{"encode_diagnostic", true, true},
    Case{"decode"},
    Case{"decode_diagnostic", false, true},
    Case{"decode_alias", false, false, true},
    Case{"decode_alias_diagnostic", false, true, true},
    Case{"encode_version_error", true, true, false, false, true},
    Case{"encode_semantic_error", true, true, false, false, false, true},
    Case{"decode_truncated_error", false, true, false, true},
    Case{"decode_alias_truncated_error", false, true, true, true}
};

void StoreU64(std::vector<u8>& bytes, std::size_t position, u64 value) {
    for (unsigned index = 0; index < 8; ++index) bytes.at(position + index) = static_cast<u8>(value >> (8 * index));
}
std::vector<u8> TruncatedInput(const std::vector<u8>& golden) {
    auto bytes = golden;
    bytes.pop_back();
    StoreU64(bytes, 8, bytes.size() - kWorldCheckpointHeaderBytes);
    u64 hash = 14695981039346656037ull;
    for (std::size_t index = kWorldCheckpointHeaderBytes; index < bytes.size(); ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
    StoreU64(bytes, 16, hash);
    return bytes;
}
WorldCheckpoint OldOutput(std::span<const u8> input, bool alias) {
    auto checkpoint = reference::ExpectedCheckpoint();
    const auto text = alias ? std::string(reinterpret_cast<const char*>(input.data()), input.size()) : std::string(193, 'o');
    checkpoint.entities.at({1}).fields.emplace(kBorrowedField, PropertyValue(text));
    return checkpoint;
}
const std::string& BorrowedText(const WorldCheckpoint& checkpoint) {
    return std::get<std::string>(checkpoint.entities.at({1}).fields.at(kBorrowedField).StorageValue());
}
bool SameBytes(std::span<const u8> left, std::span<const u8> right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin());
}

Result Run(const Case& test, std::size_t point, const WorldRuntime& runtime,
           const WorldCheckpoint& expected, const std::vector<u8>& golden) {
    auto source = expected;
    if (test.invalid_version) source.schema_version = 4;
    if (test.invalid_semantic) source.actions.at(1).request.requested_state = static_cast<ActionState>(255);
    const auto before_source = source;
    const auto bytes = test.truncated ? TruncatedInput(golden) : golden;
    const auto before_bytes = bytes;
    auto output = OldOutput(bytes, test.alias);
    const auto before_output = output;
    std::vector<u8> encoded(173, 0x5a);
    const auto before_encoded = encoded;
    std::span<const u8> input = bytes;
    if (test.alias) {
        const auto& text = BorrowedText(output);
        input = {reinterpret_cast<const u8*>(text.data()), text.size()};
    }
    const auto* borrowed_data = input.data();
    std::string error;
    auto* diagnostic = test.diagnostic ? &error : nullptr;
    auto code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    bool threw = false;
    Arm(point);
    try {
        code = test.encode ? WorldCheckpointCodec::Encode(source, &encoded, diagnostic) :
            WorldCheckpointCodec::Decode(input, &output, diagnostic);
        core_completed = true;
    } catch (const std::bad_alloc&) {
        threw = true;
    } catch (...) {
        Disarm();
        Require(false, "编解码仅允许本次分配异常传播");
    }
    Disarm();
    const auto allocation_count = calls;
    const bool succeeded = !threw && code == ErrorCode::SUCCESS;
    Require(!threw || injected, "传播异常必须来自实际故障注入");
    Require(succeeded == (!injected && test.Valid()), "真实失败点拒绝，合法末尾哨兵完整成功");
    Require(source == before_source && bytes == before_bytes && runtime.ExportCheckpoint() == expected,
        "完整来源检查点、输入字节和实际世界保持");
    Require(encoded == (test.encode && succeeded ? golden : before_encoded), "编码完整字节交付或非空旧输出保持");
    Require(output == (!test.encode && succeeded ? expected : before_output), "解码完整值交付或非空旧检查点保持");
    if (!injected && !test.Valid()) {
        const auto rejection = test.invalid_version ? ErrorCode::ERR_WORLD_CHECKPOINT_VERSION :
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        Require(!threw && code == rejection && !error.empty(), "真实非法输入拒绝且交付独立诊断");
    }
    bool retried = false;
    if (!succeeded) {
        if (test.alias) {
            const auto& text = BorrowedText(output);
            Require(reinterpret_cast<const u8*>(text.data()) == borrowed_data && SameBytes(input, bytes),
                "失败保持旧输出内部借用文本的地址和全部字节");
        } else Require(SameBytes(input, bytes), "失败保留同一完整输入");
        const auto retry = test.encode ? WorldCheckpointCodec::Encode(source, &encoded, diagnostic) :
            WorldCheckpointCodec::Decode(input, &output, diagnostic);
        retried = true;
        if (test.Valid()) {
            Require(retry == ErrorCode::SUCCESS, "关闭注入后同一来源、输入和非空输出立即重试成功");
            Require(test.encode ? encoded == golden : output == expected, "立即重试交付完整独立预期");
        } else {
            const auto rejection = test.invalid_version ? ErrorCode::ERR_WORLD_CHECKPOINT_VERSION :
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
            Require(retry == rejection && !error.empty(), "同一非法输入重试仍拒绝并交付诊断");
            Require(encoded == before_encoded && output == before_output && SameBytes(input, bytes),
                "重复拒绝保持非空旧输出及完整借用输入");
            if (test.alias) Require(reinterpret_cast<const u8*>(BorrowedText(output).data()) == borrowed_data,
                "重复拒绝不更换借用文本存储");
        }
        Require(source == before_source && bytes == before_bytes && runtime.ExportCheckpoint() == expected,
            "重试不消费来源或改写实际世界");
    }
    // 成功交换已销毁旧检查点，借用旧文本的 span 在成功后不再读取。
    return {allocation_count, threw, retried};
}

void Scan(const Case& test, const WorldRuntime& runtime, const WorldCheckpoint& expected,
          const std::vector<u8>& golden) {
    stage = test.name;
    offset = kMeasure;
    const auto measured = Run(test, kMeasure, runtime, expected, golden);
    Require(measured.allocations != 0 && !injected && !measured.threw, "无故障控制测得全部真实分配点");
    const auto points = measured.allocations;
    if (measure_only) {
        std::printf("allocation_group=%s mode=%s points=%zu measure_only=1\n", stage, mode, points);
        return;
    }
    Require(!single_offset || requested_offset <= points, "指定故障点位于实际分配或末尾哨兵");
    std::size_t rejected = 0, propagated = 0, retried = 0, sentinels = 0;
    const auto first = single_offset ? requested_offset : std::size_t{0};
    const auto last = single_offset ? requested_offset : points;
    for (offset = first; offset <= last; ++offset) {
        const auto result = Run(test, offset, runtime, expected, golden);
        Require(injected == (offset < points), "全部测得分配点实际注入，末尾哨兵无注入");
        rejected += injected;
        propagated += result.threw;
        retried += result.retried;
        sentinels += !injected;
    }
    if (!single_offset && persistent && test.diagnostic)
        Require(propagated != 0, "持续不足实际覆盖诊断赋值异常传播");
    std::printf("allocation_group=%s mode=%s points=%zu injected_rejections=%zu propagated=%zu retries=%zu sentinels=%zu status=passed\n",
        stage, mode, points, rejected, propagated, retried, sentinels);
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        Disarm();
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d core_completed=%d\n",
            stage, mode, offset, injected, core_completed);
        std::_Exit(86);
    });
    std::string_view requested_stage = "all";
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--measure") measure_only = true;
        else if (argument == "--stage" && index + 1 < argc) requested_stage = argv[++index];
        else if (argument == "--mode" && index + 1 < argc) requested_mode = argv[++index];
        else if (argument == "--offset" && index + 1 < argc) {
            requested_offset = std::strtoull(argv[++index], nullptr, 10);
            single_offset = true;
        } else { std::fprintf(stderr, "unknown argument\n"); return 2; }
    }
    if (requested_mode != "all" && requested_mode != "single" && requested_mode != "persistent") return 2;
    const auto runtime = reference::RebuildRuntime();
    const auto expected = reference::ExpectedCheckpoint();
    Require(runtime->ExportCheckpoint() == expected && WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS,
        "实际完整保管关系边界与独立预期相等");
    const std::vector<u8> golden(reference::ownership_created.begin(), reference::ownership_created.end());
    Require(golden.size() == 2700 && expected.relations.Get()->facts.size() == 1 &&
        expected.entities.size() == 2 && expected.actions.size() == 1 && expected.receipts.size() == 1,
        "完整非空独立样本包含实体、关系、行动与请求回执");
    bool found = false;
    for (const auto& test : kCases) {
        if (requested_stage != "all" && requested_stage != test.name) continue;
        found = true;
        for (const auto* fault_mode : {"single", "persistent"}) {
            if (requested_mode != "all" && requested_mode != fault_mode) continue;
            mode = fault_mode;
            persistent = std::string_view(mode) == "persistent";
            Scan(test, *runtime, expected, golden);
        }
    }
    if (!found) { std::fprintf(stderr, "unknown stage\n"); return 2; }
    std::printf("world_relations_codec_allocation checks=%zu measure_only=%d status=passed\n", checks, measure_only);
    return 0;
}
