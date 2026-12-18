// 逐个真实分配点检查封闭来源交付、借用旧来源、异常传播及立即同字节重试。
#include <worldloom/kernel/world_migration_source.hpp>
#include "../support/checkpoint_schema2_compatibility.hpp"
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <span>
#include <streambuf>
#include <string>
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
void Observe() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
}
#if defined(_MSC_VER)
#define WORLDLOOM_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size) {
    Observe();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    Observe();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    if (auto* value = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
#undef WORLDLOOM_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d reason=%s\n",
            stage, mode, offset, injected, reason);
        std::exit(1);
    }
}
void Arm(std::size_t point) noexcept {
    remaining = point; calls = 0; injected = false; armed = true;
}
bool Equal(std::span<const u8> lhs, std::span<const u8> rhs) {
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end());
}
class ForwardInput final : public std::streambuf {
public:
    explicit ForwardInput(std::span<const u8> bytes) : bytes_(bytes) {}
    [[nodiscard]] std::size_t Consumed() const noexcept { return consumed_; }
protected:
    int_type underflow() override {
        return consumed_ == bytes_.size() ? traits_type::eof() :
            traits_type::to_int_type(static_cast<char>(bytes_[consumed_]));
    }
    int_type uflow() override {
        const auto result = underflow();
        if (!traits_type::eq_int_type(result, traits_type::eof())) ++consumed_;
        return result;
    }
    std::streamsize xsgetn(char* output, std::streamsize count) override {
        const auto actual = std::min<std::size_t>(bytes_.size() - consumed_, static_cast<std::size_t>(count));
        std::copy_n(bytes_.begin() + consumed_, actual, output);
        consumed_ += actual;
        return static_cast<std::streamsize>(actual);
    }
private:
    std::span<const u8> bytes_;
    std::size_t consumed_ = 0;
};
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> document, first, last;
    explicit SavedSource(const WorldMigrationSource& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          document(source.CheckpointBytes().begin(), source.CheckpointBytes().end()) {
        if (const auto value = source.FirstFrame()) first.assign(value->bytes.begin(), value->bytes.end());
        if (const auto value = source.LastFrame()) last.assign(value->bytes.begin(), value->bytes.end());
    }
    void Check(const WorldMigrationSource& source) const {
        Require(source.HasValue() && *source.Describe() == descriptor && *source.Checkpoint() == checkpoint &&
            Equal(source.CheckpointBytes(), document), "完整描述、源边界及原文档相等");
        const auto first_view = source.FirstFrame(), last_view = source.LastFrame();
        Require(first_view.has_value() == !first.empty() && last_view.has_value() == !last.empty(),
            "首末原帧可见状态相等");
        if (first_view) Require(Equal(first_view->bytes, first) && Equal(last_view->bytes, last),
            "全部首末原帧字节保持");
    }
};
enum class Operation { Checkpoint, CheckpointStream, Journal, JournalStream };
struct Case {
    const char* name;
    Operation operation;
    bool alias = false, tail = false, reject = false, diagnostic = false, triple = false;
};
constexpr std::array<Case, 20> cases{{
    {"checkpoint", Operation::Checkpoint}, {"checkpoint-diagnostic", Operation::Checkpoint, false, false, false, true},
    {"checkpoint-alias", Operation::Checkpoint, true},
    {"checkpoint-stream", Operation::CheckpointStream},
    {"checkpoint-stream-diagnostic", Operation::CheckpointStream, false, false, false, true},
    {"checkpoint-stream-alias", Operation::CheckpointStream, true},
    {"journal", Operation::Journal}, {"journal-diagnostic", Operation::Journal, false, false, false, true},
    {"journal-alias", Operation::Journal, true}, {"journal-tail", Operation::Journal, false, true},
    {"journal-stream", Operation::JournalStream},
    {"journal-stream-diagnostic", Operation::JournalStream, false, false, false, true},
    {"journal-stream-alias", Operation::JournalStream, true},
    {"journal-stream-tail", Operation::JournalStream, false, true},
    {"journal-third-frame", Operation::Journal, false, false, false, false, true},
    {"journal-stream-third-frame", Operation::JournalStream, false, false, false, false, true},
    {"checkpoint-reject", Operation::Checkpoint, false, false, true, true},
    {"checkpoint-stream-reject", Operation::CheckpointStream, false, false, true, true},
    {"journal-reject", Operation::Journal, false, false, true, true},
    {"journal-stream-reject", Operation::JournalStream, false, false, true, true}
}};
bool IsJournal(const Case& test) { return test.operation == Operation::Journal || test.operation == Operation::JournalStream; }
bool IsStream(const Case& test) { return test.operation == Operation::CheckpointStream || test.operation == Operation::JournalStream; }
void Put(std::vector<u8>* bytes, u64 value, unsigned width) {
    for (unsigned index = 0; index < width; ++index) bytes->push_back(static_cast<u8>(value >> (index * 8)));
}
std::vector<u8> Frame(std::span<const u8> document) {
    WorldCheckpoint checkpoint;
    Require(WorldCheckpointCodec::Decode(document, &checkpoint) == ErrorCode::SUCCESS, "原样本可解码");
    std::vector<u8> bytes;
    Put(&bytes, kWorldCheckpointJournalMagic, 4); Put(&bytes, checkpoint.schema_version, 4);
    Put(&bytes, checkpoint.revision, 8); Put(&bytes, document.size(), 8);
    u64 checksum = 14695981039346656037ull;
    for (const auto byte : document) { checksum ^= byte; checksum *= 1099511628211ull; }
    Put(&bytes, checksum, 8); bytes.insert(bytes.end(), document.begin(), document.end());
    return bytes;
}
ErrorCode Capture(const Case& test, std::span<const u8> bytes, std::istream& stream,
    WorldMigrationSource* output, std::string* diagnostic) {
    switch (test.operation) {
    case Operation::Checkpoint: return WorldMigrationSourceCapture::CaptureCheckpoint(bytes, output, diagnostic);
    case Operation::CheckpointStream: return WorldMigrationSourceCapture::CaptureCheckpointFromStream(stream, output, diagnostic);
    case Operation::Journal: return WorldMigrationSourceCapture::CaptureJournal(bytes, output, diagnostic);
    case Operation::JournalStream: return WorldMigrationSourceCapture::CaptureJournalFromStream(stream, output, diagnostic);
    }
    std::abort();
}
struct RunResult { std::size_t points; bool threw; };
RunResult Run(const Case& test, std::span<const u8> document, std::size_t point) {
    const auto frame = Frame(document);
    WorldMigrationSource output;
    Require(WorldMigrationSourceCapture::CaptureJournal(frame, &output) == ErrorCode::SUCCESS,
        "每个故障点先持有非空原帧与来源");
    SavedSource before(output);
    const auto* old_descriptor = output.Describe();
    const auto* old_checkpoint = output.Checkpoint();
    const auto* old_bytes = output.CheckpointBytes().data();
    std::vector<u8> input;
    if (IsJournal(test)) {
        input = frame; input.insert(input.end(), frame.begin(), frame.end());
        if (test.triple) input.insert(input.end(), frame.begin(), frame.end());
        if (test.tail) input.insert(input.end(), frame.begin(), frame.begin() + 41);
        if (test.reject) input[frame.size()] = 0;
    } else {
        input.assign(document.begin(), document.end());
        if (test.reject) input[0] = 0;
    }
    const auto alias = IsJournal(test) ? output.LastFrame()->bytes : output.CheckpointBytes();
    const auto borrowed = test.alias ? alias : std::span<const u8>(input);
    const std::vector<u8> saved_input(borrowed.begin(), borrowed.end());
    WorldMigrationSource expected;
    ForwardInput control_buffer(saved_input); std::istream control_stream(&control_buffer);
    const auto expected_code = Capture(test, saved_input, control_stream, &expected, nullptr);
    Require((expected_code == ErrorCode::SUCCESS) == !test.reject, "每阶段有实际无故障成功或拒绝控制");
    ForwardInput buffer(borrowed); std::istream stream(&buffer);
    std::string diagnostic(0, '\0');
    ErrorCode code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    bool threw = false;
    Arm(point);
    try { code = Capture(test, borrowed, stream, &output, test.diagnostic ? &diagnostic : nullptr); }
    catch (...) { threw = true; }
    armed = false;
    const auto points = calls;
    Require(buffer.Consumed() <= saved_input.size(), "流实际消费没有越过输入尾部");
    if (!test.alias) Require(Equal(input, saved_input), "捕获或拒绝不改写独立原输入");
    if (injected || test.reject) {
        Require(threw || code != ErrorCode::SUCCESS, "真实分配失败或非法输入不交付成功");
        before.Check(output);
        Require(output.Describe() == old_descriptor && output.Checkpoint() == old_checkpoint &&
            output.CheckpointBytes().data() == old_bytes, "拒绝不替换旧所有权与借用视图");
        if (test.alias) Require(Equal(borrowed, saved_input), "拒绝完整保护借用输入");
    } else {
        Require(!threw && code == ErrorCode::SUCCESS, "无故障控制及末尾哨兵成功");
        SavedSource expected_saved(expected); expected_saved.Check(output);
        if (IsStream(test)) Require(buffer.Consumed() == saved_input.size(), "成功消费全部实际输入");
    }
    ForwardInput retry_buffer(saved_input); std::istream retry_stream(&retry_buffer);
    const auto retry = Capture(test, saved_input, retry_stream, &output, nullptr);
    Require(retry == expected_code, "关闭故障后立即使用同一实际字节重试");
    if (!test.reject) { SavedSource expected_saved(expected); expected_saved.Check(output); }
    else before.Check(output);
    return {points, threw};
}
void ViewsAndSwap(std::span<const u8> document) {
    WorldMigrationSource source, empty;
    const auto frame = Frame(document);
    Require(WorldMigrationSourceCapture::CaptureJournal(frame, &source) == ErrorCode::SUCCESS, "视图控制来源成功");
    const auto* pointer = source.CheckpointBytes().data();
    Arm(kMeasure);
    const bool present = source.HasValue() && source.Describe() && source.Checkpoint() && source.FirstFrame() &&
        source.LastFrame() && source.FirstFrame()->bytes.data() == source.LastFrame()->bytes.data();
    source.Swap(empty);
    const bool transferred = !source.HasValue() && empty.CheckpointBytes().data() == pointer;
    armed = false;
    Require(present && transferred && calls == 0 && !injected, "只读视图与Swap无分配，单帧共享首末存储");
}
}

int main(int argc, char**) {
    if (argc != 1) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d\n", stage, mode, offset, injected);
        std::_Exit(86);
    });
    const std::array<std::span<const u8>, 2> documents{{
        worldloom::tests::checkpoint_schema2_compatibility::station_pending,
        worldloom::tests::relations_checkpoint_schema3_golden::ownership_created
    }};
    std::size_t groups = 0, fault_points = 0, propagated = 0;
    for (const auto document : documents) {
        ViewsAndSwap(document);
        for (const auto& test : cases) {
            stage = test.name;
            for (const char* selected : {"single", "persistent"}) {
                mode = selected; persistent = mode[0] == 'p';
                const auto first = Run(test, document, kMeasure), second = Run(test, document, kMeasure);
                Require(first.points == second.points, "两次无故障控制实际分配数相等");
                std::size_t group_throws = 0;
                for (offset = 0; offset <= first.points; ++offset) {
                    const auto result = Run(test, document, offset);
                    Require(injected == (offset < first.points), "所有测得分配点实际注入，末尾哨兵无注入");
                    fault_points += injected; group_throws += result.threw;
                }
                if (persistent && test.diagnostic) Require(group_throws != 0, "持续不足覆盖诊断分配异常传播");
                propagated += group_throws; ++groups;
                std::printf("allocation_group=%s schema=%u mode=%s points=%zu propagated=%zu status=passed\n",
                    stage, document[4], mode, first.points, group_throws);
            }
        }
    }
    std::printf("world_migration_source_allocation groups=%zu fault_points=%zu propagated=%zu checks=%zu status=passed\n",
        groups, fault_points, propagated, checks);
    return 0;
}
