// 实际来源流按真实消费计量；拒绝保护旧来源，存储不随日志历史帧数累计。
#include <worldloom/kernel/world_migration_source.hpp>
#include "../support/independent_sha256.hpp"
#include "../support/checkpoint_schema2_compatibility.hpp"
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ios>
#include <istream>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
struct AllocationRecord { void* base; std::size_t bytes, generation; };
thread_local bool tracking = false;
thread_local std::size_t generation = 0, live_bytes = 0, peak_bytes = 0, largest_bytes = 0, allocation_calls = 0;

void* Allocate(std::size_t bytes, std::size_t alignment) {
    alignment = std::max(alignment, alignof(AllocationRecord));
    const auto actual = bytes == 0 ? std::size_t{1} : bytes;
    if (actual > std::numeric_limits<std::size_t>::max() - sizeof(AllocationRecord) - (alignment - 1))
        throw std::bad_alloc();
    auto* base = std::malloc(actual + sizeof(AllocationRecord) + alignment - 1);
    if (base == nullptr) throw std::bad_alloc();
    const auto begin = reinterpret_cast<std::uintptr_t>(base) + sizeof(AllocationRecord);
    const auto aligned = (begin + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
    auto* record = reinterpret_cast<AllocationRecord*>(aligned - sizeof(AllocationRecord));
    *record = {base, bytes, tracking ? generation : 0};
    if (tracking) {
        ++allocation_calls;
        live_bytes += bytes;
        peak_bytes = std::max(peak_bytes, live_bytes);
        largest_bytes = std::max(largest_bytes, bytes);
    }
    return reinterpret_cast<void*>(aligned);
}
void Release(void* value) noexcept {
    if (value == nullptr) return;
    const auto* record = reinterpret_cast<const AllocationRecord*>(
        reinterpret_cast<std::uintptr_t>(value) - sizeof(AllocationRecord));
    if (record->generation != 0 && record->generation == generation) live_bytes -= record->bytes;
    std::free(record->base);
}
void StartTracking() noexcept {
    ++generation;
    live_bytes = peak_bytes = largest_bytes = allocation_calls = 0;
    tracking = true;
}
}

void* operator new(std::size_t bytes) { return Allocate(bytes, alignof(std::max_align_t)); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* value) noexcept { Release(value); }
void operator delete[](void* value) noexcept { Release(value); }
void operator delete(void* value, std::size_t) noexcept { Release(value); }
void operator delete[](void* value, std::size_t) noexcept { Release(value); }
void* operator new(std::size_t bytes, std::align_val_t alignment) {
    return Allocate(bytes, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t bytes, std::align_val_t alignment) { return ::operator new(bytes, alignment); }
void operator delete(void* value, std::align_val_t) noexcept { Release(value); }
void operator delete[](void* value, std::align_val_t) noexcept { Release(value); }
void operator delete(void* value, std::size_t, std::align_val_t) noexcept { Release(value); }
void operator delete[](void* value, std::size_t, std::align_val_t) noexcept { Release(value); }
void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept {
    try { return ::operator new(bytes); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept {
    try { return ::operator new[](bytes); } catch (...) { return nullptr; }
}
void operator delete(void* value, const std::nothrow_t&) noexcept { Release(value); }
void operator delete[](void* value, const std::nothrow_t&) noexcept { Release(value); }
void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(bytes, alignment); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](bytes, alignment); } catch (...) { return nullptr; }
}
void operator delete(void* value, std::align_val_t, const std::nothrow_t&) noexcept { Release(value); }
void operator delete[](void* value, std::align_val_t, const std::nothrow_t&) noexcept { Release(value); }

namespace {
using namespace worldloom::kernel;
using Source = WorldMigrationSource;
using Capture = WorldMigrationSourceCapture;
using Options = WorldMigrationSourceReadOptions;
constexpr std::size_t kNever = std::numeric_limits<std::size_t>::max();
std::size_t checks = 0, groups = 0;
const char* stage = "initial";

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        tracking = false;
        std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, reason);
        std::exit(1);
    }
}
bool Equal(std::span<const u8> first, std::span<const u8> second) noexcept {
    return std::equal(first.begin(), first.end(), second.begin(), second.end());
}
void Patch(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width) {
    for (unsigned index = 0; index < width; ++index) bytes.at(offset + index) = static_cast<u8>(value >> (index * 8));
}
u64 ReadLittle(std::span<const u8> bytes, std::size_t offset, unsigned width) {
    u64 value = 0;
    for (unsigned index = 0; index < width; ++index) value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    return value;
}
// WLJ1载荷为完整原WLC1；头字段与FNV按小端契约独立封装，不调用正式追加器。
std::vector<u8> Frame(std::span<const u8> document) {
    std::vector<u8> frame(32, 0);
    Patch(frame, 0, 0x314A4C57, 4);
    Patch(frame, 4, ReadLittle(document, 4, 4), 4);
    const auto revision_offset = document[4] == 3 ? std::size_t{61} : std::size_t{60};
    Patch(frame, 8, ReadLittle(document, revision_offset, 8), 8);
    Patch(frame, 16, document.size(), 8);
    u64 checksum = 14695981039346656037ull;
    for (const auto byte : document) { checksum ^= byte; checksum *= 1099511628211ull; }
    Patch(frame, 24, checksum, 8);
    frame.insert(frame.end(), document.begin(), document.end());
    return frame;
}
std::vector<u8> Join(std::span<const u8> first, std::span<const u8> second) {
    std::vector<u8> bytes(first.begin(), first.end());
    bytes.insert(bytes.end(), second.begin(), second.end());
    return bytes;
}

// 无get区和定位能力；重复帧及生成尾不分配完整输入，实际消费仅由uflow推进。
class CountingInput final : public std::streambuf {
public:
    enum class Failure { NONE, RUNTIME, IO, GCOUNT_HIGH, GCOUNT_NEGATIVE, FAIL_STATE, BAD_STATE };
    CountingInput(std::span<const u8> bytes, std::size_t repetitions = 1,
        std::span<const u8> tail = {}, std::size_t generated_tail = 0,
        std::size_t throw_at = kNever, Failure failure = Failure::NONE, std::size_t corrupt_read = 1)
        : bytes_(bytes), tail_(tail), repeated_(bytes.size() * repetitions),
          total_(repeated_ + tail.size() + generated_tail), throw_at_(throw_at),
          failure_(failure), corrupt_read_(corrupt_read) {}
    void Attach(std::istream* stream) noexcept { stream_ = stream; }
    [[nodiscard]] std::size_t Consumed() const noexcept { return consumed_; }
    [[nodiscard]] std::size_t SeekAttempts() const noexcept { return seeks_; }
    [[nodiscard]] std::size_t LargestRead() const noexcept { return largest_read_; }
    [[nodiscard]] std::size_t Total() const noexcept { return total_; }
protected:
    int_type underflow() override {
        if (consumed_ == throw_at_) {
            if (failure_ == Failure::RUNTIME) throw std::runtime_error("来源读取中断");
            if (failure_ == Failure::IO) throw std::ios_base::failure("来源读取中断");
        }
        if (consumed_ == total_) return traits_type::eof();
        const auto byte = consumed_ < repeated_ ? bytes_[consumed_ % bytes_.size()] :
            consumed_ < repeated_ + tail_.size() ? tail_[consumed_ - repeated_] :
            static_cast<u8>((consumed_ * 17 + 31) & 255u);
        return traits_type::to_int_type(static_cast<char>(byte));
    }
    int_type uflow() override {
        const auto value = underflow();
        if (!traits_type::eq_int_type(value, traits_type::eof())) ++consumed_;
        return value;
    }
    std::streamsize xsgetn(char* output, std::streamsize requested) override {
        ++reads_;
        largest_read_ = std::max(largest_read_, static_cast<std::size_t>(requested));
        if (reads_ == corrupt_read_ && failure_ == Failure::GCOUNT_NEGATIVE) return -1;
        std::streamsize copied = 0;
        while (copied < requested) {
            const auto value = uflow();
            if (traits_type::eq_int_type(value, traits_type::eof())) break;
            output[copied++] = traits_type::to_char_type(value);
        }
        if (reads_ == corrupt_read_) {
            if (failure_ == Failure::GCOUNT_HIGH) return requested + 1;
            if (failure_ == Failure::FAIL_STATE) stream_->setstate(std::ios::failbit);
            if (failure_ == Failure::BAD_STATE) stream_->setstate(std::ios::badbit);
        }
        return copied;
    }
    pos_type seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) override {
        ++seeks_; return pos_type(off_type(-1));
    }
    pos_type seekpos(pos_type, std::ios_base::openmode) override {
        ++seeks_; return pos_type(off_type(-1));
    }
private:
    std::span<const u8> bytes_, tail_;
    std::size_t repeated_, total_, throw_at_;
    Failure failure_;
    std::size_t corrupt_read_, consumed_ = 0, seeks_ = 0, reads_ = 0, largest_read_ = 0;
    std::istream* stream_ = nullptr;
};

struct SavedFrame {
    bool present = false;
    WorldCapturedJournalFrameBoundary boundary;
    std::vector<u8> bytes, document;
    explicit SavedFrame(const std::optional<WorldCapturedJournalFrameView>& frame) {
        if (!frame) return;
        present = true;
        boundary = {frame->begin, frame->end, frame->schema_version, frame->revision};
        bytes.assign(frame->bytes.begin(), frame->bytes.end());
        document.assign(frame->checkpoint_bytes.begin(), frame->checkpoint_bytes.end());
    }
    [[nodiscard]] bool Matches(const std::optional<WorldCapturedJournalFrameView>& frame) const {
        return present == frame.has_value() && (!present ||
            (boundary == WorldCapturedJournalFrameBoundary{frame->begin, frame->end, frame->schema_version, frame->revision} &&
             Equal(bytes, frame->bytes) && Equal(document, frame->checkpoint_bytes)));
    }
};
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> document;
    SavedFrame first, last;
    const WorldMigrationSourceDescriptor* descriptor_pointer;
    const WorldCheckpoint* checkpoint_pointer;
    explicit SavedSource(const Source& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          document(source.CheckpointBytes().begin(), source.CheckpointBytes().end()),
          first(source.FirstFrame()), last(source.LastFrame()),
          descriptor_pointer(source.Describe()), checkpoint_pointer(source.Checkpoint()) {}
    [[nodiscard]] bool Matches(const Source& source) const {
        return source.HasValue() && source.Describe() == descriptor_pointer && source.Checkpoint() == checkpoint_pointer &&
            *source.Describe() == descriptor && *source.Checkpoint() == checkpoint &&
            Equal(document, source.CheckpointBytes()) && first.Matches(source.FirstFrame()) && last.Matches(source.LastFrame());
    }
};
void SetOld(Source* source, bool journal, const std::vector<u8>& old_frame) {
    const auto code = journal ? Capture::CaptureJournal(old_frame, source) :
        Capture::CaptureCheckpoint(worldloom::tests::checkpoint_schema2_compatibility::station_completed, source);
    Require(code == ErrorCode::SUCCESS && source->HasValue(), "建立非空旧来源");
}
ErrorCode Read(bool journal, std::istream& stream, Source* output, const Options& options,
    std::string* error = nullptr) {
    return journal ? Capture::CaptureJournalFromStream(stream, output, error, options) :
        Capture::CaptureCheckpointFromStream(stream, output, error, options);
}
void Reject(const char* name, bool journal, std::span<const u8> bytes,
    const std::vector<u8>& old_frame, Options options, std::size_t expected_consumed,
    CountingInput::Failure failure = CountingInput::Failure::NONE, std::size_t throw_at = kNever,
    std::size_t generated_tail = 0, std::ios::iostate preset = std::ios::goodbit,
    std::size_t corrupt_read = 1, bool exceptions = false) {
    stage = name; ++groups;
    Source output;
    SetOld(&output, journal, old_frame);
    const SavedSource before(output);
    const std::vector<u8> original(bytes.begin(), bytes.end());
    CountingInput buffer(bytes, 1, {}, generated_tail, throw_at, failure, corrupt_read);
    std::istream stream(&buffer);
    buffer.Attach(&stream);
    stream.setstate(preset);
    if (exceptions) {
        try { stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit); }
        catch (const std::ios_base::failure&) { Require(preset != std::ios::goodbit, "预置失败流保留异常掩码"); }
    }
    std::string error;
    bool escaped = false;
    ErrorCode code = ErrorCode::SUCCESS;
    try { code = Read(journal, stream, &output, options, &error); }
    catch (...) { escaped = true; }
    Require(!escaped && code != ErrorCode::SUCCESS, "读取错误明确拒绝且不交付来源");
    Require(before.Matches(output), "拒绝保护旧描述、完整状态、原字节及首末帧");
    Require(Equal(original, bytes), "读取拒绝保持借用原字节");
    Require(buffer.Consumed() == expected_consumed && buffer.SeekAttempts() == 0, "实际拒绝消费量与无定位契约一致");
    Require(buffer.LargestRead() <= 4096, "流读取请求不超过4096B");
    CountingInput retry_buffer(journal ? std::span<const u8>(old_frame) :
        std::span<const u8>(worldloom::tests::checkpoint_schema2_compatibility::station_completed));
    std::istream retry(&retry_buffer);
    retry_buffer.Attach(&retry);
    Require(Read(journal, retry, &output, {}) == ErrorCode::SUCCESS,
        "解除读取失败后重新建立合法流可立即捕获");
}
void Success(const char* name, bool journal, std::span<const u8> bytes,
    std::span<const u8> expected_document, std::size_t prefix_bytes,
    std::size_t frames, std::size_t attempts, bool truncated, Options options,
    bool eof_exceptions = false) {
    stage = name; ++groups;
    Source output;
    CountingInput buffer(bytes);
    std::istream stream(&buffer);
    buffer.Attach(&stream);
    if (eof_exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    bool escaped = false;
    ErrorCode code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try { code = Read(journal, stream, &output, options); } catch (...) { escaped = true; }
    Require(!escaped && code == ErrorCode::SUCCESS && output.HasValue(), "真实合法结束或截断尾成功捕获");
    const auto& descriptor = *output.Describe();
    Require(Equal(output.CheckpointBytes(), expected_document), "所选完整文档保持原字节");
    Require(descriptor.checkpoint_bytes == expected_document.size() && descriptor.complete_prefix_bytes == prefix_bytes &&
        descriptor.actual_bytes == bytes.size(), "三个实际长度不混用");
    Require(descriptor.checkpoint_sha256 == worldloom::tests::IndependentSHA256(expected_document) &&
        descriptor.complete_prefix_sha256 == worldloom::tests::IndependentSHA256(bytes.first(prefix_bytes)) &&
        descriptor.actual_sha256 == worldloom::tests::IndependentSHA256(bytes),
        "三个摘要分别符合独立原字节答案");
    Require(buffer.Consumed() == bytes.size() && buffer.SeekAttempts() == 0 && buffer.LargestRead() <= 4096,
        "成功只消费实际输入且不定位或长读");
    const auto first = output.FirstFrame(), last = output.LastFrame();
    if (journal) {
        Require(descriptor.kind == WorldMigrationSourceKind::WLJ1_SEGMENT && descriptor.journal.has_value() && first && last,
            "日志来源具有实际首末帧");
        const auto& segment = *descriptor.journal;
        Require(segment.complete_frames == frames && segment.frame_attempts == attempts && segment.truncated_tail == truncated,
            "完整帧与非空尝试分别计量");
        Require(first->begin == 0 && last->end == prefix_bytes && last->bytes.size() == expected_document.size() + 32 &&
            last->begin == prefix_bytes - last->bytes.size() && Equal(last->checkpoint_bytes, expected_document),
            "首末帧边界指向完整前缀及所选原文档");
        Require(Equal(first->bytes, bytes.first(first->bytes.size())) &&
            Equal(last->bytes, bytes.subspan(static_cast<std::size_t>(last->begin), last->bytes.size())),
            "首末完整帧持有原外头与载荷");
        if (frames == 1) Require(first->bytes.data() == last->bytes.data(), "单帧首末视图共用持有字节");
    } else {
        Require(descriptor.kind == WorldMigrationSourceKind::WLC1_DOCUMENT && !descriptor.journal && !first && !last,
            "文档来源没有日志帧统计或视图");
    }
    if (expected_document[4] == 3) {
        Require(*output.Checkpoint() == worldloom::tests::relations_checkpoint_schema3_golden::ExpectedCheckpoint(),
            "关系来源完整状态符合固定独立样本");
    } else {
        const auto& point = *output.Checkpoint();
        Require(point.schema_version == 2 && point.profile == WorldRuntimeProfile::SCALAR &&
            point.address == WorldAddress{700, 1} && point.time_domain == 1 && point.definition_version == 2 &&
            point.time_domain_version == 1 && point.revision == ReadLittle(expected_document, 60, 8) &&
            !point.entities.empty() && !point.events.empty() && !point.receipts.empty(),
            "旧来源保留实际地址、版本、修订、实体及历史");
    }
}

void LegalAndCaps(const std::vector<u8>& first, const std::vector<u8>& second) {
    const auto pending = std::span<const u8>(worldloom::tests::checkpoint_schema2_compatibility::station_pending);
    const auto completed = std::span<const u8>(worldloom::tests::checkpoint_schema2_compatibility::station_completed);
    const auto both = Join(first, second);
    for (const bool eof : {false, true}) {
        Success("checkpoint-eof", false, pending, pending, pending.size(), 0, 0, false, {}, eof);
        Success("journal-eof", true, first, pending, first.size(), 1, 1, false, {}, eof);
        Success("two-frames-eof", true, both, completed, both.size(), 2, 2, false, {}, eof);
    }
    constexpr std::array tail_lengths{std::size_t{1}, std::size_t{31}, std::size_t{32}, std::size_t{33}, std::size_t{1834}};
    for (std::size_t index = 0; index < tail_lengths.size(); ++index) {
        const auto bytes = Join(first, std::span<const u8>(second).first(tail_lengths[index]));
        for (const bool eof : {false, true}) {
            Success("truncated-tail", true, bytes, pending, first.size(), 1, 2, true, {}, eof);
            Success("truncated-tail-exact-cap", true, bytes, pending, first.size(), 1, 2, true, Options{bytes.size(), 2}, eof);
        }
        Reject("truncated-tail-byte-cap-minus-one", true, bytes, second, Options{bytes.size() - 1, 2}, bytes.size());
        Reject("truncated-tail-frame-cap", true, bytes, second, Options{bytes.size(), 1}, first.size() + 1);
    }
    Success("checkpoint-exact-cap", false, pending, pending, pending.size(), 0, 0, false, Options{pending.size(), 1});
    Reject("checkpoint-cap-minus-one", false, pending, second, Options{pending.size() - 1, 1}, 24);
    Success("checkpoint-increased-cap", false, pending, pending, pending.size(), 0, 0, false, Options{pending.size() + 1, 1});
    Success("journal-exact-byte-and-frame-cap", true, first, pending, first.size(), 1, 1, false, Options{first.size(), 1});
    Reject("journal-byte-cap-minus-one", true, first, second, Options{first.size() - 1, 1}, first.size());
    Reject("two-frames-small-frame-cap", true, both, second, Options{both.size(), 1}, first.size() + 1);
    Success("two-frames-increased-frame-cap", true, both, completed, both.size(), 2, 2, false, Options{both.size(), 2});
    for (const auto cap : {std::size_t{1}, std::size_t{23}, std::size_t{24}, std::size_t{31}, std::size_t{32}}) {
        Reject("journal-header-small-cap", true, first, second, Options{cap, 4}, cap + 1);
        Reject("checkpoint-header-small-cap", false, pending, second, Options{cap, 4}, std::min(cap, std::size_t{24}));
    }
    for (const auto options : {Options{0, 1}, Options{1, 0},
        Options{std::numeric_limits<u64>::max() / 8 + 1, 1}, Options{std::numeric_limits<u64>::max(), 1}}) {
        Reject("journal-invalid-options", true, first, second, options, 0);
        Reject("checkpoint-invalid-options", false, pending, second, options, 0);
    }
    const Options maximum{std::numeric_limits<u64>::max() / 8, 2};
    Success("journal-sha-maximum-config", true, first, pending, first.size(), 1, 1, false, maximum);
    Success("checkpoint-sha-maximum-config", false, pending, pending, pending.size(), 0, 0, false, maximum);
    for (const bool journal : {false, true}) {
        CountingInput buffer(journal ? std::span<const u8>(first) : pending);
        std::istream stream(&buffer);
        buffer.Attach(&stream);
        stage = "null-output"; ++groups;
        Require(Read(journal, stream, nullptr, {}) != ErrorCode::SUCCESS && buffer.Consumed() == 0,
            "空输出在消费前拒绝");
    }
    auto checkpoint_tail = std::vector<u8>(pending.begin(), pending.end());
    checkpoint_tail.push_back(9);
    Reject("checkpoint-extra-tail", false, checkpoint_tail, second, {}, pending.size() + 1);
    for (const auto length : {std::size_t{0}, std::size_t{1}, std::size_t{23}})
        Reject("checkpoint-short-first-header", false, pending.first(length), second, {}, length);
    for (const auto length : {std::size_t{0}, std::size_t{1}, std::size_t{31}, std::size_t{32}, std::size_t{33}})
        Reject("journal-short-first-frame", true, std::span<const u8>(first).first(length), second, {}, length);
}

void Failures(const std::vector<u8>& first, const std::vector<u8>& second) {
    const auto pending = std::span<const u8>(worldloom::tests::checkpoint_schema2_compatibility::station_pending);
    const auto both = Join(first, second);
    for (const bool journal : {false, true}) {
        const auto bytes = journal ? std::span<const u8>(both) : pending;
        for (const auto preset : {std::ios::failbit, std::ios::badbit, std::ios::eofbit | std::ios::failbit}) {
            for (const bool exceptions : {false, true})
                Reject("preset-failed-stream", journal, bytes, second, {}, 0,
                    CountingInput::Failure::NONE, kNever, 0, preset, 1, exceptions);
        }
        for (const auto failure : {CountingInput::Failure::RUNTIME, CountingInput::Failure::IO}) {
            for (const bool exceptions : {false, true}) {
                for (const auto point : {std::size_t{0}, std::size_t{10}, std::size_t{40}})
                    Reject("real-read-throw", journal, bytes, second, {}, point, failure, point, 0,
                        std::ios::goodbit, 1, exceptions);
                if (!journal) Reject("checkpoint-end-probe-failure", false, bytes, second, {}, bytes.size(),
                    failure, bytes.size(), 0, std::ios::goodbit, 1, exceptions);
            }
        }
        for (const auto failure : {CountingInput::Failure::GCOUNT_HIGH, CountingInput::Failure::GCOUNT_NEGATIVE,
            CountingInput::Failure::FAIL_STATE, CountingInput::Failure::BAD_STATE}) {
            for (const auto read : {std::size_t{1}, std::size_t{2}}) {
                const auto header = journal ? std::size_t{32} : std::size_t{24};
                const auto consumed = failure == CountingInput::Failure::GCOUNT_NEGATIVE ?
                    (read == 1 ? std::size_t{0} : header) : (read == 1 ? header : header + pending.size() - 24);
                const auto actual = journal && read == 2 && failure != CountingInput::Failure::GCOUNT_NEGATIVE ?
                    first.size() : consumed;
                Reject("untrusted-gcount-or-stream-state", journal, bytes, second, {}, actual,
                    failure, kNever, 0, std::ios::goodbit, read);
            }
        }
    }
    for (const auto point : {first.size(), first.size() + 10, first.size() + 40, both.size()}) {
        Reject("journal-failure-after-complete-prefix", true, both, second, {}, point,
            CountingInput::Failure::RUNTIME, point);
        Reject("journal-io-failure-after-complete-prefix", true, both, second, {}, point,
            CountingInput::Failure::IO, point);
    }
    for (const auto& patch : {std::pair<std::size_t, u64>{0, 0}, {4, 99}, {16, 0},
        {16, 268435481ull}, {16, std::numeric_limits<u64>::max()}}) {
        auto header = std::vector<u8>(first.begin(), first.begin() + 32);
        Patch(header, patch.first, patch.second, patch.first < 8 ? 4 : 8);
        Reject("invalid-complete-header-no-long-read", true, header, second, {}, 32,
            CountingInput::Failure::NONE, kNever, 1024 * 1024);
        const auto bytes = Join(first, header);
        Reject("invalid-complete-tail-header", true, bytes, second, {}, first.size() + 32,
            CountingInput::Failure::NONE, kNever, 1024 * 1024);
    }
    for (const auto& patch : {std::pair<std::size_t, u64>{0, 0}, {4, 99}, {8, 268435457ull}}) {
        auto header = std::vector<u8>(pending.begin(), pending.begin() + 24);
        Patch(header, patch.first, patch.second, patch.first < 8 ? 4 : 8);
        Reject("invalid-checkpoint-header-no-long-read", false, header, second, {}, 24,
            CountingInput::Failure::NONE, kNever, 1024 * 1024);
    }
}

struct MemoryStats { std::size_t peak, retained, largest, calls; };
MemoryStats Measure(const std::vector<u8>& frame, std::size_t repetitions) {
    stage = "history-memory-bound"; ++groups;
    std::vector<u8> repeated;
    repeated.reserve(frame.size() * repetitions);
    for (std::size_t index = 0; index < repetitions; ++index)
        repeated.insert(repeated.end(), frame.begin(), frame.end());
    const auto expected_digest = worldloom::tests::IndependentSHA256(repeated);
    CountingInput buffer(frame, repetitions);
    std::istream stream(&buffer);
    buffer.Attach(&stream);
    Source output;
    StartTracking();
    const auto code = Capture::CaptureJournalFromStream(stream, &output);
    tracking = false;
    const MemoryStats stats{peak_bytes, live_bytes, largest_bytes, allocation_calls};
    Require(code == ErrorCode::SUCCESS && output.HasValue(), "生成重复原帧日志真实捕获成功");
    const auto& descriptor = *output.Describe();
    Require(descriptor.actual_bytes == frame.size() * repetitions && descriptor.complete_prefix_bytes == descriptor.actual_bytes &&
        descriptor.journal->complete_frames == repetitions && descriptor.journal->frame_attempts == repetitions,
        "较长历史按实际帧与长度完整扫描");
    Require(descriptor.actual_sha256 == expected_digest && descriptor.complete_prefix_sha256 == expected_digest &&
        descriptor.checkpoint_sha256 == worldloom::tests::IndependentSHA256(std::span<const u8>(frame).subspan(32)),
        "生成历史摘要符合独立运行时答案");
    Require(buffer.Consumed() == buffer.Total() && buffer.SeekAttempts() == 0 && buffer.LargestRead() <= 4096,
        "生成流无整段缓存且真实消费完整历史");
    Require(output.FirstFrame()->begin == 0 && output.LastFrame()->begin == frame.size() * (repetitions - 1) &&
        output.LastFrame()->end == frame.size() * repetitions && Equal(output.FirstFrame()->bytes, frame) &&
        Equal(output.LastFrame()->bytes, frame), "长历史首末原帧边界保持");
    std::printf("memory_frames=%zu peak_requested_bytes=%zu retained_requested_bytes=%zu largest_request=%zu allocations=%zu\n",
        repetitions, stats.peak, stats.retained, stats.largest, stats.calls);
    return stats;
}
void MemoryAndHugeTail(const std::vector<u8>& first, const std::vector<u8>& second) {
    const auto small = Measure(first, 4);
    const auto medium = Measure(first, 256);
    const auto large = Measure(first, 1024);
    Require(medium.retained == small.retained && large.retained == small.retained,
        "保留来源内存不随完整历史帧数增长");
    Require(medium.peak <= small.peak + first.size() * 4 + 4096 && large.peak <= small.peak + first.size() * 4 + 4096,
        "峰值内存仅保留常数份首末与当前边界");
    auto tail = std::vector<u8>(second.begin(), second.begin() + 49);
    Patch(tail, 16, 268435480ull, 8);
    const auto bytes = Join(first, tail);
    StartTracking();
    Success("huge-legal-declaration-small-actual-tail", true, bytes,
        worldloom::tests::checkpoint_schema2_compatibility::station_pending, first.size(), 1, 2, true, {});
    tracking = false;
    Require(largest_bytes <= bytes.size() * 4 + 4096, "合法巨大声明不能触发按声明载荷分配");
    Success("huge-tail-exact-cap", true, bytes, worldloom::tests::checkpoint_schema2_compatibility::station_pending,
        first.size(), 1, 2, true, Options{bytes.size(), 2}, true);
    Reject("huge-tail-cap-minus-one", true, bytes, second, Options{bytes.size() - 1, 2}, bytes.size());
    auto huge_document = std::vector<u8>(worldloom::tests::checkpoint_schema2_compatibility::station_pending.begin(),
        worldloom::tests::checkpoint_schema2_compatibility::station_pending.begin() + 41);
    Patch(huge_document, 8, 268435456ull, 8);
    StartTracking();
    Reject("huge-checkpoint-declaration-small-actual", false, huge_document, second, {}, huge_document.size());
    tracking = false;
    Require(largest_bytes <= 65536, "检查点流不按巨大合法声明预分配");
    const auto golden = std::span<const u8>(worldloom::tests::relations_checkpoint_schema3_golden::ownership_created);
    const auto relation_frame = Frame(golden);
    Success("relations-checkpoint-eof", false, golden, golden,
        golden.size(), 0, 0, false, {}, true);
    Success("relations-journal-eof", true, relation_frame, golden,
        relation_frame.size(), 1, 1, false, Options{relation_frame.size(), 1}, true);
}

void CallOriginAndOwnership(const std::vector<u8>& first) {
    const auto pending = std::span<const u8>(worldloom::tests::checkpoint_schema2_compatibility::station_pending);
    for (const bool journal : {false, true}) {
        stage = "relative-call-origin-and-lifetime"; ++groups;
        const std::array<u8, 1> marker{0x5a};
        const auto input = Join(marker, journal ? std::span<const u8>(first) : pending);
        Source output;
        {
            CountingInput buffer(input);
            std::istream stream(&buffer);
            buffer.Attach(&stream);
            Require(stream.get() == 0x5a && buffer.Consumed() == 1, "正式读取来源前缀标记");
            Require(Read(journal, stream, &output, {}) == ErrorCode::SUCCESS, "从调用时真实流位置捕获");
            Require(buffer.Consumed() == input.size() && buffer.SeekAttempts() == 0,
                "捕获不回退到未经验证的流起点");
        }
        const auto expected_bytes = journal ? first.size() : pending.size();
        const auto expected_input = journal ? std::span<const u8>(first) : pending;
        const auto expected_digest = worldloom::tests::IndependentSHA256(expected_input);
        const auto& descriptor = *output.Describe();
        Require(descriptor.actual_bytes == expected_bytes && descriptor.complete_prefix_bytes == expected_bytes &&
            descriptor.actual_sha256 == expected_digest && descriptor.complete_prefix_sha256 == expected_digest &&
            descriptor.checkpoint_sha256 == worldloom::tests::IndependentSHA256(pending) && Equal(output.CheckpointBytes(), pending),
            "来源摘要相对调用位置且不依赖流寿命");
        if (journal) Require(output.FirstFrame()->begin == 0 && output.LastFrame()->end == first.size(),
            "日志帧边界不包含调用前已消费字节");
    }
}
}

int main(int argc, char**) {
    if (argc != 1) return 2;
    const auto first = Frame(worldloom::tests::checkpoint_schema2_compatibility::station_pending);
    const auto second = Frame(worldloom::tests::checkpoint_schema2_compatibility::station_completed);
    Require(first.size() == 1733 && second.size() == 1835, "固定原字节与32B外头尺寸一致");
    LegalAndCaps(first, second);
    Failures(first, second);
    MemoryAndHugeTail(first, second);
    CallOriginAndOwnership(first);
    std::printf("world_migration_source_stream groups=%zu checks=%zu status=passed\n", groups, checks);
    return 0;
}
