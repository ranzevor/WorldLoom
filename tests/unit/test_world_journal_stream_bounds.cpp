// 日志按完整帧读取；非法头不消费长尾，真实读取错误不能降为可恢复截断。
#include <worldloom/kernel/world_persistence.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ios>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool observe_allocations = false;
thread_local std::size_t largest_allocation = 0;
void ObserveAllocation(std::size_t bytes) noexcept {
    if (observe_allocations) largest_allocation = std::max(largest_allocation, bytes);
}
}

#if defined(_MSC_VER)
#define WORLDLOOM_TEST_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_TEST_NOINLINE void* operator new(std::size_t size) {
    ObserveAllocation(size);
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_TEST_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_TEST_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation(size);
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (void* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    const auto rounded = (bytes + align - 1) / align * align;
    if (void* value = std::aligned_alloc(align, rounded)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_TEST_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_TEST_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_TEST_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
#undef WORLDLOOM_TEST_NOINLINE

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{938, 1};
constexpr std::size_t kNoFailure = std::numeric_limits<std::size_t>::max();
std::size_t checks = 0, failures = 0;

void Check(bool value, const char* reason) {
    ++checks;
    if (!value) {
        ++failures;
        std::fprintf(stderr, "FAIL check=%zu reason=%s\n", checks, reason);
    }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}

// 无 get 区和定位能力；只有实际读取推进计数，生成尾部不占整段缓存。
class CountingInput final : public std::streambuf {
public:
    enum class Failure { NONE, RUNTIME, IO };

    CountingInput(std::span<const u8> prefix, std::size_t generated_tail = 0,
        std::size_t throw_at = kNoFailure, Failure failure = Failure::NONE)
        : prefix_(prefix), total_(prefix.size() + generated_tail),
          throw_at_(throw_at), failure_(failure) {}

    [[nodiscard]] std::size_t Consumed() const noexcept { return consumed_; }
    [[nodiscard]] std::size_t SeekAttempts() const noexcept { return seek_attempts_; }
    [[nodiscard]] std::size_t Total() const noexcept { return total_; }

protected:
    int_type underflow() override {
        if (consumed_ == throw_at_) {
            if (failure_ == Failure::RUNTIME) throw std::runtime_error("日志读取中断");
            if (failure_ == Failure::IO) throw std::ios_base::failure("日志读取中断");
        }
        if (consumed_ == total_) return traits_type::eof();
        const auto byte = consumed_ < prefix_.size() ? prefix_[consumed_] :
            static_cast<u8>((consumed_ * 17 + 31) & 0xffu);
        return traits_type::to_int_type(static_cast<char>(byte));
    }
    int_type uflow() override {
        const auto value = underflow();
        if (!traits_type::eq_int_type(value, traits_type::eof())) ++consumed_;
        return value;
    }
    std::streamsize xsgetn(char* output, std::streamsize requested) override {
        std::streamsize copied = 0;
        while (copied < requested) {
            const auto value = uflow();
            if (traits_type::eq_int_type(value, traits_type::eof())) break;
            output[copied++] = traits_type::to_char_type(value);
        }
        return copied;
    }
    pos_type seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) override {
        ++seek_attempts_;
        return pos_type(off_type(-1));
    }
    pos_type seekpos(pos_type, std::ios_base::openmode) override {
        ++seek_attempts_;
        return pos_type(off_type(-1));
    }

private:
    std::span<const u8> prefix_;
    std::size_t total_, throw_at_;
    Failure failure_;
    std::size_t consumed_ = 0, seek_attempts_ = 0;
};

std::vector<u8> Encode(const WorldCheckpoint& point) {
    std::vector<u8> bytes;
    Require(WorldCheckpointCodec::Encode(point, &bytes) == ErrorCode::SUCCESS,
        "正式编码非空行动与历史边界");
    return bytes;
}
void Put32(std::vector<u8>& bytes, u32 value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<u8>(value >> shift));
}
void Put64(std::vector<u8>& bytes, u64 value) {
    for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<u8>(value >> shift));
}

// 按公开 WLJ1 小端布局独立封帧，非法头不依赖正式追加器接受错误数据。
std::vector<u8> Frame(const WorldCheckpoint& point, std::span<const u8> payload) {
    u64 checksum = 14695981039346656037ull;
    for (const auto value : payload) { checksum ^= value; checksum *= 1099511628211ull; }
    std::vector<u8> frame;
    Put32(frame, kWorldCheckpointJournalMagic);
    Put32(frame, point.schema_version);
    Put64(frame, point.revision);
    Put64(frame, payload.size());
    Put64(frame, checksum);
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}
void Patch(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes.at(offset + i) = static_cast<u8>(value >> (8 * i));
}
std::vector<u8> Join(std::span<const u8> first, std::span<const u8> second) {
    std::vector<u8> bytes(first.begin(), first.end());
    bytes.insert(bytes.end(), second.begin(), second.end());
    return bytes;
}

struct Fixture {
    WorldCheckpoint pending, completed;
    ActionId action = 0;
    std::vector<u8> pending_payload, completed_payload, first_frame, last_frame, journal;
};
Fixture MakeFixture() {
    WorldRuntime source(kAddress);
    Require(source.CreateEntity({9}, {{1, PropertyValue(i64{7})},
        {2, PropertyValue(std::string(70003, 'j'))}, {3, PropertyValue(true)}}).Succeeded(),
        "正式创建具有长文本和资源的行动主体");
    Require(source.CreateEntity({10}, {{1, PropertyValue(i64{0})}}).Succeeded(),
        "正式创建行动目标");
    Require(source.RegisterRule(41, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        if (!snapshot.HasEntity(snapshot.request.actor) || !snapshot.HasEntity(snapshot.request.target)) {
            result.state = ActionState::REJECTED;
            result.reason = "行动参与者不存在";
            return result;
        }
        if (snapshot.request.requested_state == ActionState::COMPLETED) {
            result.state = ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.target, 1, MutationOp::SET, PropertyValue(i64{9})});
        } else {
            result.state = ActionState::RUNNING;
            result.reservation_mutations.push_back({snapshot.request.actor, 1,
                MutationOp::ADD, PropertyValue(i64{-2})});
        }
        result.reason = "预约与目标完成";
        return result;
    }) == ErrorCode::SUCCESS, "安装执行真实预约与完成效果的规则");
    const ActionRequest request{kAddress, {9}, {10}, 41, 900, 0, WorldTime{0},
        "日志预约", 0, ActionState::PREPARED};
    const auto started = source.StartLongAction(request);
    Require(started.Succeeded(), "正式采用长行动预约");
    Fixture fixture;
    fixture.action = started.action_id;
    fixture.pending = source.ExportCheckpoint();
    Require(source.AdvanceLongAction(started.action_id, ActionState::COMPLETED, 2, 901).Succeeded(),
        "正式采用长行动完成");
    fixture.completed = source.ExportCheckpoint();
    Require(!fixture.pending.entities.empty() && !fixture.pending.active_actions.empty() &&
        !fixture.pending.receipts.empty() && !fixture.pending.events.empty() &&
        fixture.pending.revision < fixture.completed.revision && fixture.completed.active_actions.empty(),
        "样本包含真实实体、预约、回执、发布历史及较新完成边界");
    fixture.pending_payload = Encode(fixture.pending);
    fixture.completed_payload = Encode(fixture.completed);
    fixture.first_frame = Frame(fixture.pending, fixture.pending_payload);
    fixture.last_frame = Frame(fixture.completed, fixture.completed_payload);
    fixture.journal = Join(fixture.first_frame, fixture.last_frame);
    std::vector<u8> actual;
    Require(WorldEventJournal::Append(fixture.pending.revision, fixture.pending_payload, &actual) ==
        ErrorCode::SUCCESS && actual == fixture.first_frame,
        "合法独立帧与正式追加的原字节一致");
    Require(WorldEventJournal::Append(fixture.completed.revision, fixture.completed_payload, &actual) ==
        ErrorCode::SUCCESS && actual == fixture.journal,
        "合法双帧与正式追加的原字节一致");
    return fixture;
}

void SetOldState(WorldRuntime& target, const Fixture& fixture) {
    Require(target.RestoreCheckpoint(fixture.pending) == ErrorCode::SUCCESS &&
        target.ExportCheckpoint() == fixture.pending,
        "目标先持有完整非空实体、待办、预约、回执与事件");
}

void LegalControl(const Fixture& fixture, bool eof_exceptions) {
    WorldRuntime target(kAddress);
    SetOldState(target, fixture);
    CountingInput input(fixture.journal);
    std::istream stream(&input);
    if (eof_exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    bool truncated = true, escaped = false;
    ErrorCode code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    std::string error;
    try { code = WorldEventJournal::ReplayLatestFromStream(target, stream, &truncated, &error); }
    catch (...) { escaped = true; }
    Check(!escaped && code == ErrorCode::SUCCESS && !truncated,
        eof_exceptions ? "EOF异常开启时接受合法完整日志" : "正常EOF接受合法完整日志");
    Check(target.ExportCheckpoint() == fixture.completed,
        "合法流恢复完整完成边界，不残留旧预约");
    Check(input.Consumed() == fixture.journal.size() && input.SeekAttempts() == 0,
        "合法日志消费实际双帧字节且不依赖定位");
    const auto before_retry = target.ExportCheckpoint();
    Check(target.AdvanceLongAction(fixture.action, ActionState::COMPLETED, 2, 901).Succeeded() &&
        target.ExportCheckpoint() == before_retry,
        "恢复后原完成请求幂等，不重复采用效果");
    std::printf("case=%s consumed=%zu total=%zu code=%u escaped=%u truncated=%u\n",
        eof_exceptions ? "legal-eof-exceptions" : "legal-eof", input.Consumed(), input.Total(),
        static_cast<unsigned>(code), escaped ? 1u : 0u, truncated ? 1u : 0u);
}

void RejectControl(const Fixture& fixture, const char* label, std::span<const u8> prefix,
    std::size_t tail, std::size_t expected_consumed,
    ErrorCode expected_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
    std::size_t throw_at = kNoFailure, CountingInput::Failure failure = CountingInput::Failure::NONE,
    std::ios::iostate preset = std::ios::goodbit, bool exceptions = false) {
    WorldRuntime target(kAddress);
    SetOldState(target, fixture);
    const auto before = target.ExportCheckpoint();
    CountingInput input(prefix, tail, throw_at, failure);
    std::istream stream(&input);
    stream.setstate(preset);
    if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    bool truncated = true, escaped = false;
    ErrorCode code = ErrorCode::SUCCESS;
    std::string error;
    try { code = WorldEventJournal::ReplayLatestFromStream(target, stream, &truncated, &error); }
    catch (...) { escaped = true; }
    Check(!escaped && code == expected_code, "非法输入或真实读取错误返回对应拒绝");
    Check(!truncated, "拒绝不报告已成功恢复截断尾");
    Check(input.Consumed() == expected_consumed && input.SeekAttempts() == 0,
        "拒绝严格限制实际字节消费且不依赖定位");
    Check(target.ExportCheckpoint() == before,
        "拒绝保护旧实体、行动、预约、回执、事件及全部游标");
    std::printf("case=%s consumed=%zu total=%zu expected=%zu code=%u escaped=%u truncated=%u\n",
        label, input.Consumed(), input.Total(), expected_consumed, static_cast<unsigned>(code),
        escaped ? 1u : 0u, truncated ? 1u : 0u);
    CountingInput retry(fixture.journal);
    std::istream retry_stream(&retry);
    bool retry_truncated = true;
    Check(WorldEventJournal::ReplayLatestFromStream(target, retry_stream, &retry_truncated) ==
        ErrorCode::SUCCESS && !retry_truncated && target.ExportCheckpoint() == fixture.completed &&
        retry.Consumed() == fixture.journal.size() && retry.SeekAttempts() == 0,
        "拒绝后同一非空目标可立即以合法完整日志重试");
}

void RejectedRestoreDoesNotReportTruncatedRecovery(const Fixture& fixture) {
    const auto partial = Join(fixture.first_frame,
        std::span<const u8>(fixture.last_frame).first(1));
    const auto read = WorldEventJournal::ReadLatest(partial);
    Require(read.Succeeded() && read.truncated_tail && read.payload == fixture.pending_payload,
        "完整前缀加截断尾可交付最后完整边界");
    for (const bool streamed : {false, true}) {
        WorldRuntime target({939, 1});
        Require(target.CreateEntity({77}, {{1, PropertyValue(i64{5})}}).Succeeded(),
            "不相容目标持有真实非空旧状态");
        const auto before = target.ExportCheckpoint();
        bool truncated = true;
        ErrorCode code = ErrorCode::SUCCESS;
        if (streamed) {
            CountingInput input(partial);
            std::istream stream(&input);
            code = WorldEventJournal::ReplayLatestFromStream(target, stream, &truncated);
            Check(input.Consumed() == partial.size() && input.SeekAttempts() == 0,
                "流恢复失败仍只消费真实输入且不定位");
        } else {
            code = WorldEventJournal::ReplayLatest(target, partial, &truncated);
        }
        Check(code != ErrorCode::SUCCESS && !truncated,
            "目标拒绝安装时不报告已成功恢复截断尾");
        Check(target.ExportCheckpoint() == before,
            "目标拒绝安装时保护非空旧世界");
    }
}

void HeaderBounds(const Fixture& fixture) {
    const auto reject = [&](const char* label, const std::vector<u8>& header) {
        RejectControl(fixture, label, header, 32768, kWorldCheckpointJournalHeaderBytes);
        const auto prefixed = Join(fixture.first_frame, header);
        RejectControl(fixture, label, prefixed, 32768,
            fixture.first_frame.size() + kWorldCheckpointJournalHeaderBytes);
    };
    std::vector<u8> header(fixture.last_frame.begin(),
        fixture.last_frame.begin() + kWorldCheckpointJournalHeaderBytes);
    header[0] ^= 1;
    reject("bad-magic-header", header);
    header.assign(fixture.last_frame.begin(), fixture.last_frame.begin() + kWorldCheckpointJournalHeaderBytes);
    Patch(header, 4, 4, 4);
    reject("unknown-schema-header", header);
    header.assign(fixture.last_frame.begin(), fixture.last_frame.begin() + kWorldCheckpointJournalHeaderBytes);
    Patch(header, 16, 0, 8);
    reject("zero-payload-header", header);
    Patch(header, 16, kWorldCheckpointJournalMaxDocumentBytes + 1, 8);
    reject("over-limit-header", header);
    Patch(header, 16, std::numeric_limits<u64>::max(), 8);
    reject("overflow-header", header);

    auto corrupted = fixture.first_frame;
    corrupted[24] ^= 1;
    RejectControl(fixture, "checksum-before-long-tail", corrupted, 32768, corrupted.size());
    corrupted = fixture.first_frame;
    Patch(corrupted, 8, fixture.pending.revision - 1, 8);
    RejectControl(fixture, "revision-before-long-tail", corrupted, 32768, corrupted.size());
}

void PresetAndReadFailures(const Fixture& fixture) {
    for (const auto state : {std::ios::badbit | std::ios::eofbit,
        std::ios::failbit | std::ios::eofbit, std::ios::badbit, std::ios::failbit, std::ios::eofbit}) {
        RejectControl(fixture, "preset-error-state", fixture.journal, 0, 0,
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, kNoFailure, CountingInput::Failure::NONE, state);
    }
    for (const bool exceptions : {false, true}) {
        for (const auto failure : {CountingInput::Failure::RUNTIME, CountingInput::Failure::IO}) {
            for (const auto offset : {std::size_t{0}, std::size_t{19},
                kWorldCheckpointJournalHeaderBytes, std::size_t{8192}, fixture.first_frame.size(),
                fixture.first_frame.size() + 13, fixture.first_frame.size() +
                kWorldCheckpointJournalHeaderBytes + 37, fixture.journal.size()}) {
                RejectControl(fixture, "actual-read-interruption", fixture.journal, 0, offset,
                    ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, offset, failure, std::ios::goodbit, exceptions);
            }
        }
    }
}

void TruncatedControls(const Fixture& fixture) {
    for (const bool exceptions : {false, true}) {
        for (const auto length : {std::size_t{0}, std::size_t{1}, std::size_t{15}, std::size_t{31},
            std::size_t{32}, std::size_t{4097}, fixture.first_frame.size() - 1}) {
            RejectControl(fixture, "incomplete-first-frame",
                std::span<const u8>(fixture.first_frame).first(length), 0, length,
                ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED, kNoFailure, CountingInput::Failure::NONE,
                std::ios::goodbit, exceptions);
        }
        for (const auto length : {std::size_t{1}, std::size_t{15}, std::size_t{31}, std::size_t{32},
            std::size_t{4097}, fixture.last_frame.size() - 1}) {
            const auto clipped = Join(fixture.first_frame,
                std::span<const u8>(fixture.last_frame).first(length));
            WorldRuntime target(kAddress);
            SetOldState(target, fixture);
            CountingInput input(clipped);
            std::istream stream(&input);
            if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
            bool truncated = false, escaped = false;
            ErrorCode code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            try { code = WorldEventJournal::ReplayLatestFromStream(target, stream, &truncated); }
            catch (...) { escaped = true; }
            Check(!escaped && code == ErrorCode::SUCCESS && truncated,
                "支持且额度内的未完成尾恢复实际完整前缀");
            Check(target.ExportCheckpoint() == fixture.pending,
                "截断尾不采用部分完成效果，完整预约与历史保持");
            Check(input.Consumed() == clipped.size() && input.SeekAttempts() == 0,
                "正常截断仅消费真实存在的字节且不定位");
            std::printf("case=truncated-tail eof_exceptions=%u clipped=%zu consumed=%zu total=%zu code=%u escaped=%u\n",
                exceptions ? 1u : 0u, length, input.Consumed(), input.Total(),
                static_cast<unsigned>(code), escaped ? 1u : 0u);
        }
    }
}

void ResourceCase(const Fixture& fixture, const char* label, const std::vector<u8>& bytes,
    const WorldJournalReadOptions& options, std::size_t expected_consumed, bool permitted,
    const WorldCheckpoint& actual_checkpoint, bool actual_truncated = false) {
    const auto original = bytes;
    const auto payload = Encode(actual_checkpoint);
    const auto expected_code = permitted ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    const auto span_read = WorldEventJournal::ReadLatest(bytes, options);
    Check(span_read.error_code == expected_code && (permitted ?
        (span_read.payload == payload && span_read.revision == actual_checkpoint.revision &&
         span_read.truncated_tail == actual_truncated) :
        (span_read.payload.empty() && !span_read.Succeeded() && !span_read.truncated_tail)),
        "跨度读取按实际总长度与非空帧尝试额度交付完整边界或拒绝");

    for (const bool exceptions : {false, true}) {
        CountingInput input(bytes);
        std::istream stream(&input);
        if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
        WorldJournalReadResult read;
        bool escaped = false;
        try { read = WorldEventJournal::ReadLatestFromStream(stream, options); }
        catch (...) { escaped = true; }
        Check(!escaped && read.error_code == expected_code && (permitted ?
            (read.payload == payload && read.revision == actual_checkpoint.revision &&
             read.truncated_tail == actual_truncated) :
            (read.payload.empty() && !read.Succeeded() && !read.truncated_tail)),
            "拥有型流读取不以较早帧或丢弃尾部伪装额度成功");
        Check(input.Consumed() == expected_consumed && input.SeekAttempts() == 0,
            "拥有型读取到额度后最多消费一个探测字节");
        const auto consumed = static_cast<u64>(input.Consumed());
        Check(consumed <= options.max_total_bytes ||
            (options.max_total_bytes != std::numeric_limits<u64>::max() &&
             consumed == options.max_total_bytes + 1),
            "实际消费不超过总字节额度加一个探测字节");
        std::printf("resource_case=%s entry=read eof_exceptions=%u max_bytes=%llu max_frames=%llu consumed=%zu expected=%zu code=%u escaped=%u\n",
            label, exceptions ? 1u : 0u, static_cast<unsigned long long>(options.max_total_bytes),
            static_cast<unsigned long long>(options.max_frames), input.Consumed(), expected_consumed,
            static_cast<unsigned>(read.error_code), escaped ? 1u : 0u);

        WorldRuntime target(kAddress);
        SetOldState(target, fixture);
        const auto old_checkpoint = target.ExportCheckpoint();
        CountingInput replay_input(bytes);
        std::istream replay_stream(&replay_input);
        if (exceptions) replay_stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
        bool truncated = true;
        ErrorCode replay_code = ErrorCode::SUCCESS;
        escaped = false;
        std::string error;
        try {
            replay_code = WorldEventJournal::ReplayLatestFromStream(
                target, replay_stream, &truncated, &error, options);
        } catch (...) { escaped = true; }
        Check(!escaped && replay_code == expected_code &&
            truncated == (permitted && actual_truncated),
            "流恢复使用相同额度与截断政策");
        Check(target.ExportCheckpoint() == (permitted ? actual_checkpoint : old_checkpoint),
            "资源拒绝保持全部旧边界，成功恢复完整实际边界");
        Check(replay_input.Consumed() == expected_consumed && replay_input.SeekAttempts() == 0,
            "流恢复与拥有型读取采用相同实际消费界限");
        std::printf("resource_case=%s entry=replay eof_exceptions=%u max_bytes=%llu max_frames=%llu consumed=%zu expected=%zu code=%u escaped=%u\n",
            label, exceptions ? 1u : 0u, static_cast<unsigned long long>(options.max_total_bytes),
            static_cast<unsigned long long>(options.max_frames), replay_input.Consumed(), expected_consumed,
            static_cast<unsigned>(replay_code), escaped ? 1u : 0u);

        WorldJournalReadOptions raised;
        raised.max_total_bytes = static_cast<u64>(bytes.size());
        raised.max_frames = 4;
        CountingInput retry_input(bytes);
        std::istream retry_stream(&retry_input);
        bool retry_truncated = false;
        Check(WorldEventJournal::ReplayLatestFromStream(target, retry_stream, &retry_truncated, nullptr, raised) ==
            ErrorCode::SUCCESS && retry_truncated == actual_truncated &&
            target.ExportCheckpoint() == actual_checkpoint && retry_input.Consumed() == bytes.size(),
            "同一完整旧目标提高额度后立即使用全部真实输入重试");
    }
    Check(bytes == original, "额度读取不改写借用的源字节");
}

void TotalByteBudgets(const Fixture& fixture) {
    WorldJournalReadOptions options;
    Check(options.max_total_bytes == u64{512} * 1024 * 1024 && options.max_frames == 4096,
        "默认额度为512MiB总输入和4096次非空帧尝试");
    for (const auto budget : {std::size_t{1}, std::size_t{31}, std::size_t{32}, std::size_t{43},
        fixture.first_frame.size() - 1, fixture.first_frame.size(), fixture.first_frame.size() + 31,
        fixture.journal.size() - 1}) {
        options.max_total_bytes = static_cast<u64>(budget);
        ResourceCase(fixture, "byte-limit-one-probe", fixture.journal, options, budget + 1,
            false, fixture.completed);
    }
    options.max_total_bytes = static_cast<u64>(fixture.journal.size());
    options.max_frames = 2;
    ResourceCase(fixture, "exact-total-and-two-frames", fixture.journal, options,
        fixture.journal.size(), true, fixture.completed);
    options.max_total_bytes += 4096;
    ResourceCase(fixture, "raised-total-bytes", fixture.journal, options,
        fixture.journal.size(), true, fixture.completed);
    options.max_total_bytes = std::numeric_limits<u64>::max();
    options.max_frames = std::numeric_limits<u64>::max();
    ResourceCase(fixture, "u64-maximum-options", fixture.journal, options,
        fixture.journal.size(), true, fixture.completed);

    for (const auto invalid : {WorldJournalReadOptions{0, 2}, WorldJournalReadOptions{512 * 1024, 0},
        WorldJournalReadOptions{0, 0}}) {
        ResourceCase(fixture, "zero-option-rejected-before-read", fixture.journal, invalid,
            0, false, fixture.completed);
    }
}

void FrameBudgets(const Fixture& fixture) {
    WorldJournalReadOptions options;
    options.max_total_bytes = static_cast<u64>(fixture.journal.size() + fixture.last_frame.size() + 4096);
    options.max_frames = 1;
    ResourceCase(fixture, "exact-one-frame", fixture.first_frame, options,
        fixture.first_frame.size(), true, fixture.pending);
    ResourceCase(fixture, "second-frame-over-attempt-budget", fixture.journal, options,
        fixture.first_frame.size() + 1, false, fixture.completed);
    options.max_total_bytes = static_cast<u64>(fixture.first_frame.size());
    ResourceCase(fixture, "byte-and-frame-limit-same-boundary", fixture.journal, options,
        fixture.first_frame.size() + 1, false, fixture.completed);

    for (const auto length : {std::size_t{1}, std::size_t{15}, std::size_t{31}, std::size_t{32},
        std::size_t{43}, fixture.last_frame.size() - 1}) {
        const auto bytes = Join(fixture.first_frame, std::span<const u8>(fixture.last_frame).first(length));
        options.max_total_bytes = static_cast<u64>(bytes.size());
        options.max_frames = 1;
        ResourceCase(fixture, "incomplete-second-attempt-over-budget", bytes, options,
            fixture.first_frame.size() + 1, false, fixture.pending, true);
        options.max_frames = 2;
        ResourceCase(fixture, "incomplete-second-attempt-within-budget", bytes, options,
            bytes.size(), true, fixture.pending, true);
        options.max_total_bytes = static_cast<u64>(bytes.size() - 1);
        ResourceCase(fixture, "truncated-tail-bytes-over-budget", bytes, options,
            bytes.size(), false, fixture.pending, true);
    }

    const auto repeated = Join(fixture.journal, fixture.last_frame);
    options.max_total_bytes = static_cast<u64>(repeated.size());
    options.max_frames = 2;
    ResourceCase(fixture, "identical-third-frame-counts-attempt", repeated, options,
        fixture.journal.size() + 1, false, fixture.completed);
    options.max_frames = 3;
    ResourceCase(fixture, "raised-attempt-budget-keeps-identical-frame", repeated, options,
        repeated.size(), true, fixture.completed);
    const auto incomplete_third = Join(fixture.journal, std::span<const u8>(fixture.last_frame).first(15));
    options.max_total_bytes = static_cast<u64>(incomplete_third.size());
    options.max_frames = 2;
    ResourceCase(fixture, "incomplete-third-attempt-over-budget", incomplete_third, options,
        fixture.journal.size() + 1, false, fixture.completed, true);
    options.max_frames = 3;
    ResourceCase(fixture, "incomplete-third-attempt-within-budget", incomplete_third, options,
        incomplete_third.size(), true, fixture.completed, true);
}

void DirectReadAndOwnership(const Fixture& fixture) {
    for (const auto preset : {std::ios::badbit | std::ios::eofbit, std::ios::failbit | std::ios::eofbit}) {
        CountingInput input(fixture.journal);
        std::istream stream(&input);
        stream.setstate(preset);
        const auto read = WorldEventJournal::ReadLatestFromStream(stream);
        Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty() &&
            !read.truncated_tail && input.Consumed() == 0 && input.SeekAttempts() == 0,
            "拥有型入口消费前拒绝预置坏状态，不交付任何边界");
    }
    for (const bool exceptions : {false, true}) {
        for (const auto offset : {std::size_t{8192}, fixture.first_frame.size() + 13, fixture.journal.size()}) {
            CountingInput input(fixture.journal, 0, offset, CountingInput::Failure::IO);
            std::istream stream(&input);
            if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
            bool escaped = false;
            WorldJournalReadResult read;
            try { read = WorldEventJournal::ReadLatestFromStream(stream); }
            catch (...) { escaped = true; }
            Check(!escaped && read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
                read.payload.empty() && !read.truncated_tail && input.Consumed() == offset &&
                input.SeekAttempts() == 0,
                "拥有型入口真实读错误拒绝，不保留已读成功前缀");
        }
    }
    auto mutable_bytes = fixture.journal;
    CountingInput input(mutable_bytes);
    std::istream stream(&input);
    const auto stream_read = WorldEventJournal::ReadLatestFromStream(stream);
    const auto span_read = WorldEventJournal::ReadLatest(mutable_bytes);
    std::fill(mutable_bytes.begin(), mutable_bytes.end(), u8{0xff});
    std::vector<u8>().swap(mutable_bytes);
    Check(stream_read.Succeeded() && stream_read.payload == fixture.completed_payload &&
        stream_read.revision == fixture.completed.revision && !stream_read.truncated_tail,
        "流结果持有独立完整载荷，源缓冲销毁后仍有效");
    Check(span_read.Succeeded() && span_read.payload == fixture.completed_payload &&
        span_read.revision == fixture.completed.revision && !span_read.truncated_tail,
        "跨度结果持有独立完整载荷，源缓冲销毁后仍有效");
    WorldRuntime target(kAddress);
    SetOldState(target, fixture);
    Check(WorldPersistenceStore::Restore(target, stream_read.payload) == ErrorCode::SUCCESS &&
        target.ExportCheckpoint() == fixture.completed,
        "拥有型结果交付后可独立正式恢复完整行动边界");
}

void LargeDeclarationShortInput(const Fixture& fixture) {
    std::vector<u8> declared(fixture.last_frame.begin(),
        fixture.last_frame.begin() + kWorldCheckpointJournalHeaderBytes + 11);
    Patch(declared, 16, kWorldCheckpointJournalMaxDocumentBytes, 8);
    const auto prefixed = Join(fixture.first_frame, declared);
    for (const bool has_prefix : {false, true}) {
        const auto& bytes = has_prefix ? prefixed : declared;
        WorldJournalReadOptions options;
        options.max_total_bytes = static_cast<u64>(bytes.size());
        options.max_frames = has_prefix ? 2 : 1;
        for (const bool exceptions : {false, true}) {
            CountingInput input(bytes);
            std::istream stream(&input);
            if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
            WorldJournalReadResult read;
            bool escaped = false;
            largest_allocation = 0;
            observe_allocations = true;
            try { read = WorldEventJournal::ReadLatestFromStream(stream, options); }
            catch (...) { escaped = true; }
            observe_allocations = false;
            const auto allocation = largest_allocation;
            Check(!escaped && (has_prefix ?
                (read.Succeeded() && read.payload == fixture.pending_payload && read.truncated_tail &&
                 read.revision == fixture.pending.revision) :
                (read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED && read.payload.empty() &&
                 !read.truncated_tail)),
                "最大合法文档声明的短真实输入按实际截断政策处理");
            Check(input.Consumed() == bytes.size() && input.SeekAttempts() == 0,
                "大声明短输入只消费真实存在的字节");
            Check(allocation < 1024 * 1024,
                "真实短输入不按声明最大载荷预分配大缓存");
            std::printf("case=maximum-declaration-short-input has_prefix=%u eof_exceptions=%u max_bytes=%llu consumed=%zu max_allocation=%zu code=%u escaped=%u\n",
                has_prefix ? 1u : 0u, exceptions ? 1u : 0u,
                static_cast<unsigned long long>(options.max_total_bytes), input.Consumed(), allocation,
                static_cast<unsigned>(read.error_code), escaped ? 1u : 0u);
        }
    }
}
}

int main() {
    const auto fixture = MakeFixture();
    LegalControl(fixture, false);
    LegalControl(fixture, true);
    HeaderBounds(fixture);
    PresetAndReadFailures(fixture);
    TruncatedControls(fixture);
    RejectedRestoreDoesNotReportTruncatedRecovery(fixture);
    TotalByteBudgets(fixture);
    FrameBudgets(fixture);
    DirectReadAndOwnership(fixture);
    LargeDeclarationShortInput(fixture);
    std::printf("checks=%zu failures=%zu\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
