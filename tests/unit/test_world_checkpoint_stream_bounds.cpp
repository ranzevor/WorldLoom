// 检查点流读取须先验证头部，再按真实输入增长，并保护存活边界与旧实例。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ios>
#include <limits>
#include <memory>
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
constexpr WorldAddress kAddress{927, 1};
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

// 无get区、无定位；只有uflow或xsgetn实际消耗输入，尾段按确定公式有限生成。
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
            if (failure_ == Failure::RUNTIME) throw std::runtime_error("读取中断");
            if (failure_ == Failure::IO) throw std::ios_base::failure("读取中断");
        }
        if (consumed_ == total_) return traits_type::eof();
        const auto byte = consumed_ < prefix_.size() ? prefix_[consumed_] :
            static_cast<u8>((consumed_ * 17 + 31) & 0xffu);
        return traits_type::to_int_type(static_cast<char>(byte));
    }
    int_type uflow() override {
        const auto result = underflow();
        if (!traits_type::eq_int_type(result, traits_type::eof())) ++consumed_;
        return result;
    }
    std::streamsize xsgetn(char* target, std::streamsize requested) override {
        std::streamsize copied = 0;
        while (copied < requested) {
            const auto value = uflow();
            if (traits_type::eq_int_type(value, traits_type::eof())) break;
            target[copied++] = traits_type::to_char_type(value);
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

std::unique_ptr<WorldRuntime> Populated(WorldTime time) {
    auto world = std::make_unique<WorldRuntime>(kAddress, 5, 0, 7, 3);
    Require(world->CreateEntity({1}, {{1, PropertyValue(i64{37})},
        {2, PropertyValue(std::string(70003, 's'))}, {3, PropertyValue(true)}}).Succeeded(),
        "正式创建非空字段与发布历史");
    if (time != 0) Require(world->AdvanceTime(time) == ErrorCode::SUCCESS, "正式推进检查点时刻");
    return world;
}
std::vector<u8> Encode(const WorldRuntime& world) {
    std::vector<u8> bytes;
    Require(WorldCheckpointCodec::Encode(world.ExportCheckpoint(), &bytes) == ErrorCode::SUCCESS,
        "正式codec编码非空边界");
    return bytes;
}
WorldRuntimeInstallation Installation() {
    WorldRuntimeInstallation result;
    result.address = kAddress;
    result.time_domain = 5;
    result.definition_version = 7;
    result.time_domain_version = 3;
    return result;
}
void Patch(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes[offset + i] = static_cast<u8>(value >> (8 * i));
}

void LegalControl(const std::vector<u8>& bytes, bool eof_exceptions) {
    auto target = Populated(0);
    CountingInput input(bytes);
    std::istream stream(&input);
    if (eof_exceptions) stream.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);
    std::string error;
    ErrorCode code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    bool escaped = false;
    try { code = WorldPersistenceStore::RestoreFromStream(*target, stream, &error); }
    catch (...) { escaped = true; }
    Check(!escaped && code == ErrorCode::SUCCESS,
        eof_exceptions ? "开启EOF异常仍接受真实合法结束" : "普通EOF接受非寻址合法检查点");
    Check(Encode(*target) == bytes, "合法流恢复完整非空字段与历史");
    Check(input.Consumed() == bytes.size(), "合法输入只消费完整文档");
    Check(input.SeekAttempts() == 0, "合法恢复不依赖流定位");
    Check(target->AdvanceTime(19) == ErrorCode::SUCCESS && target->ReadField({1}, 1).has_value(),
        "恢复后继续正式时间与字段查询");
}

void RejectControl(const char* label, std::span<const u8> prefix, std::size_t tail,
    std::size_t expected_consumed, const std::vector<u8>& legal,
    std::size_t throw_at = kNoFailure, CountingInput::Failure failure = CountingInput::Failure::NONE,
    std::ios::iostate preset = std::ios::goodbit, bool exceptions = false,
    bool bound_allocation = false) {
    auto target = Populated(0);
    const auto before = Encode(*target);
    CountingInput input(prefix, tail, throw_at, failure);
    std::istream stream(&input);
    stream.setstate(preset);
    if (exceptions) stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    std::string error;
    largest_allocation = 0;
    observe_allocations = true;
    ErrorCode code = ErrorCode::SUCCESS;
    bool escaped = false;
    try { code = WorldPersistenceStore::RestoreFromStream(*target, stream, &error); }
    catch (...) { escaped = true; }
    observe_allocations = false;
    const auto allocation = largest_allocation;
    Check(!escaped && code != ErrorCode::SUCCESS, "非法流或真实读取错误明确拒绝");
    Check(input.Consumed() == expected_consumed, "拒绝严格限制实际输入消费量");
    Check(input.SeekAttempts() == 0, "拒绝不依赖流定位");
    Check(Encode(*target) == before, "拒绝保护非空存活边界与完整历史");
    if (bound_allocation) Check(allocation < kWorldCheckpointMaxPayloadBytes / 2,
        "真实短输入不按声明最大载荷预分配");
    std::printf("case=%s consumed=%zu total=%zu expected=%zu max_allocation=%zu code=%u escaped=%u\n",
        label, input.Consumed(), input.Total(), expected_consumed, allocation,
        static_cast<unsigned>(code), escaped ? 1u : 0u);
    CountingInput retry(legal);
    std::istream retry_stream(&retry);
    Check(WorldPersistenceStore::RestoreFromStream(*target, retry_stream) == ErrorCode::SUCCESS &&
        Encode(*target) == legal && retry.Consumed() == legal.size(),
        "相同非空目标在拒绝后立即合法重试");
}

void ReadDiagnosticControl(const std::vector<u8>& legal) {
    auto target = Populated(0);
    const auto before = Encode(*target);
    CountingInput input(legal, 0, 8192, CountingInput::Failure::IO);
    std::istream stream(&input);
    stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    std::string error;
    ErrorCode code = ErrorCode::SUCCESS;
    bool escaped = false;
    try { code = WorldPersistenceStore::RestoreFromStream(*target, stream, &error); }
    catch (...) { escaped = true; }
    Check(!escaped && code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
        "开启异常的真实读中断明确拒绝");
    Check(error == "检查点读取失败", "真实读取中断不得归为分配失败");
    Check(input.Consumed() == 8192 && Encode(*target) == before,
        "读中断诊断保持实际消费证据与非空正式边界");
    std::printf("diagnostic_case=read-exception consumed=%zu code=%u error=%s\n",
        input.Consumed(), static_cast<unsigned>(code), error.c_str());
    CountingInput retry(legal);
    std::istream retry_stream(&retry);
    Check(WorldPersistenceStore::RestoreFromStream(*target, retry_stream) == ErrorCode::SUCCESS &&
        Encode(*target) == legal, "真实读中断返回准确诊断后立即合法重试");
}

template<class Store>
void FactoryControls(const std::vector<u8>& legal) {
    if constexpr (requires(std::istream& stream, const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output, std::string* error) {
        Store::CreateFromStream(stream, installation, output, error);
    }) {
        auto installation = Installation();
        const auto reject = [&](const char* label, std::span<const u8> prefix, std::size_t tail,
            std::size_t expected, std::size_t throw_at = kNoFailure,
            CountingInput::Failure failure = CountingInput::Failure::NONE,
            std::ios::iostate preset = std::ios::goodbit, bool bound_allocation = false) {
            auto owner = Populated(0);
            const auto* old_owner = owner.get();
            const auto old_bytes = Encode(*owner);
            CountingInput input(prefix, tail, throw_at, failure);
            std::istream stream(&input);
            stream.setstate(preset);
            std::string error;
            ErrorCode code = ErrorCode::SUCCESS;
            bool escaped = false;
            largest_allocation = 0;
            observe_allocations = true;
            try { code = Store::CreateFromStream(stream, installation, &owner, &error); }
            catch (...) { escaped = true; }
            observe_allocations = false;
            const auto allocation = largest_allocation;
            Check(!escaped && code != ErrorCode::SUCCESS, "实际安装流工厂明确拒绝非法输入");
            Check(owner.get() == old_owner && Encode(*owner) == old_bytes,
                "流工厂失败保护非空旧实例及完整边界");
            Check(input.Consumed() == expected && input.SeekAttempts() == 0,
                "流工厂拒绝采用同一非寻址消费额度");
            if (bound_allocation) Check(allocation < kWorldCheckpointMaxPayloadBytes / 2,
                "流工厂真实短输入不按最大声明预分配");
            std::printf("factory_case=%s consumed=%zu total=%zu expected=%zu max_allocation=%zu code=%u escaped=%u\n",
                label, input.Consumed(), input.Total(), expected, allocation,
                static_cast<unsigned>(code), escaped ? 1u : 0u);
            CountingInput retry(legal);
            std::istream retry_stream(&retry);
            Check(Store::CreateFromStream(retry_stream, installation, &owner) == ErrorCode::SUCCESS &&
                owner.get() != old_owner && Encode(*owner) == legal,
                "流工厂拒绝后以同一输入和实际安装立即重试");
        };
        for (const auto length : {std::size_t{0}, std::size_t{13}, std::size_t{23}, std::size_t{24},
            std::size_t{255}, legal.size() - 1}) {
            reject("truncated", std::span<const u8>(legal).first(length), 0, length);
        }
        auto header = std::vector<u8>(legal.begin(), legal.begin() + kWorldCheckpointHeaderBytes);
        header[0] ^= 1;
        reject("bad-magic", header, 32768, 24);
        header.assign(legal.begin(), legal.begin() + kWorldCheckpointHeaderBytes);
        Patch(header, 4, 4, 4);
        reject("unknown-schema", header, 32768, 24);
        header.assign(legal.begin(), legal.begin() + kWorldCheckpointHeaderBytes + 11);
        Patch(header, 8, kWorldCheckpointMaxPayloadBytes, 8);
        reject("maximum-declaration-short-input", header, 0, header.size(), kNoFailure,
            CountingInput::Failure::NONE, std::ios::goodbit, true);
        reject("trailing-input", legal, 32768, legal.size() + 1);
        auto corrupt = legal;
        corrupt[16] ^= 1;
        reject("checksum", corrupt, 0, corrupt.size());
        reject("payload-read-error", legal, 0, 8192, 8192, CountingInput::Failure::RUNTIME);
        reject("end-read-error", legal, 0, legal.size(), legal.size(), CountingInput::Failure::IO);
        reject("preset-bad-eof", legal, 0, 0, kNoFailure, CountingInput::Failure::NONE,
            std::ios::badbit | std::ios::eofbit);
        for (const bool eof_exceptions : {false, true}) {
            auto owner = Populated(0);
            const auto* old_owner = owner.get();
            const auto old_bytes = Encode(*owner);
            auto header = std::vector<u8>(legal.begin(), legal.begin() + kWorldCheckpointHeaderBytes);
            Patch(header, 8, std::numeric_limits<u64>::max(), 8);
            CountingInput bad(header, 2048);
            std::istream bad_stream(&bad);
            std::string error;
            Check(Store::CreateFromStream(bad_stream, installation, &owner, &error) != ErrorCode::SUCCESS,
                "安装流工厂拒绝超额声明");
            Check(owner.get() == old_owner && Encode(*owner) == old_bytes,
                "流工厂失败保护非空旧实例及其边界");
            Check(bad.Consumed() == kWorldCheckpointHeaderBytes && bad.SeekAttempts() == 0,
                "流工厂采用同一头部消费额度");
            CountingInput retry(legal);
            std::istream retry_stream(&retry);
            if (eof_exceptions) retry_stream.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);
            Check(Store::CreateFromStream(retry_stream, installation, &owner, &error) == ErrorCode::SUCCESS &&
                owner.get() != old_owner && Encode(*owner) == legal,
                "显式实际安装合法重试后交付完整新实例");
            Check(retry.Consumed() == legal.size() && retry.SeekAttempts() == 0,
                "工厂合法结束遵守非寻址流消费额度");
        }
    } else {
        Check(false, "实际安装流工厂必须提供");
    }
}

template<class Store>
void RelationControls() {
    if constexpr (requires(std::istream& stream, const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output, std::string* error) {
        Store::CreateFromStream(stream, installation, output, error);
    }) {
        namespace golden = worldloom::tests::relations_checkpoint_schema3_golden;
        const auto source = golden::RebuildRuntime();
        const auto bytes = Encode(*source);
        Require(std::equal(bytes.begin(), bytes.end(), golden::ownership_created.begin(),
            golden::ownership_created.end()), "非空schema3流样本与独立固定字节相等");
        auto installation = WorldRuntimeInstallation{};
        installation.address = golden::address;
        installation.time_domain = 4;
        installation.definition_version = 2;
        installation.time_domain_version = 3;
        installation.profile = WorldRuntimeProfile::RELATIONS;
        installation.relations = golden::Options();
        RuleDefinition rule;
        rule.source = {"golden-custody-rule", 2, 78011};
        rule.evaluator = [](const ActionSnapshot& view) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            result.reason = "保管建立";
            RelationFactSpec fact;
            fact.type = {100, 1};
            fact.endpoints = {{1, view.request.target}, {2, view.request.actor}};
            fact.attributes.emplace(31, PropertyValue(view.request.parameters));
            fact.begin = view.time;
            result.relation_effects = {{RelationEffectKind::CREATE, {}, fact}};
            return result;
        };
        installation.rules.emplace(11, rule);
        for (const bool exceptions : {false, true}) {
            auto target = golden::RebuildRuntime();
            CountingInput input(bytes);
            std::istream stream(&input);
            if (exceptions) stream.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);
            Check(Store::RestoreFromStream(*target, stream) == ErrorCode::SUCCESS && Encode(*target) == bytes,
                "schema3非空关系与来源在普通或异常EOF完整恢复");
            Check(input.Consumed() == bytes.size() && input.SeekAttempts() == 0,
                "schema3非寻址流严格读取完整文档");
            const auto before = Encode(*target);
            CountingInput tail(bytes, 32768);
            std::istream tail_stream(&tail);
            Check(Store::RestoreFromStream(*target, tail_stream) != ErrorCode::SUCCESS &&
                tail.Consumed() == bytes.size() + 1 && Encode(*target) == before,
                "关系目标拒绝尾部只消耗一字节并保留完整来源");
            auto owner = Populated(0);
            const auto* old_owner = owner.get();
            const auto old_bytes = Encode(*owner);
            auto header = std::vector<u8>(bytes.begin(), bytes.begin() + kWorldCheckpointHeaderBytes);
            Patch(header, 8, kWorldCheckpointMaxPayloadBytes + 1, 8);
            CountingInput bad(header, 32768);
            std::istream bad_stream(&bad);
            Check(Store::CreateFromStream(bad_stream, installation, &owner) != ErrorCode::SUCCESS &&
                owner.get() == old_owner && Encode(*owner) == old_bytes && bad.Consumed() == 24,
                "关系流工厂拒绝超额头并保护已有非空实例");
            CountingInput retry(bytes);
            std::istream retry_stream(&retry);
            if (exceptions) retry_stream.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);
            Check(Store::CreateFromStream(retry_stream, installation, &owner) == ErrorCode::SUCCESS &&
                owner.get() != old_owner && owner->GetProfile() == WorldRuntimeProfile::RELATIONS && Encode(*owner) == bytes,
                "实际关系安装在合法EOF重试后交付完整实例");
            auto request = golden::Request();
            request.request_id = 102;
            request.expected_revision = owner->GetRevision();
            request.at_time = 6;
            request.actor = {2};
            request.target = {1};
            Check(owner->SubmitAction(request).Succeeded() && owner->ExportCheckpoint().relations.Get()->facts.size() == 2,
                "关系流工厂恢复后以实际规则继续发布并查询关系");
        }
    } else {
        Check(false, "完整关系流工厂必须提供");
    }
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto source = Populated(9);
    const auto bytes = Encode(*source);
    Require(bytes.size() > 65536 && source->ExportCheckpoint().entities.size() == 1,
        "合法样本跨多个读取块并具有非空业务状态");
    LegalControl(bytes, false);
    LegalControl(bytes, true);

    for (std::size_t length = 0; length < kWorldCheckpointHeaderBytes; ++length) {
        RejectControl("short-header", std::span<const u8>(bytes).first(length), 0, length, bytes);
    }
    for (const std::size_t length : std::array<std::size_t, 8>{24, 25, 31, 79, 255, 4095, 65537, bytes.size() - 1}) {
        RejectControl("short-payload", std::span<const u8>(bytes).first(length), 0, length, bytes);
    }
    for (const auto schema : {0ull, 1ull, 4ull, 0xffffffffull}) {
        auto header = std::vector<u8>(bytes.begin(), bytes.begin() + kWorldCheckpointHeaderBytes);
        Patch(header, 4, schema, 4);
        RejectControl("unknown-schema", header, 32768, 24, bytes, kNoFailure,
            CountingInput::Failure::NONE, std::ios::goodbit, false, true);
    }
    auto header = std::vector<u8>(bytes.begin(), bytes.begin() + kWorldCheckpointHeaderBytes);
    header[0] ^= 0xff;
    RejectControl("bad-magic", header, 131072, 24, bytes, kNoFailure,
        CountingInput::Failure::NONE, std::ios::goodbit, false, true);
    for (const auto declared : {kWorldCheckpointMaxPayloadBytes + 1, std::numeric_limits<u64>::max()}) {
        header.assign(bytes.begin(), bytes.begin() + kWorldCheckpointHeaderBytes);
        Patch(header, 8, declared, 8);
        RejectControl("oversized-declaration", header, 32768, 24, bytes, kNoFailure,
            CountingInput::Failure::NONE, std::ios::goodbit, false, true);
    }
    header.assign(bytes.begin(), bytes.begin() + kWorldCheckpointHeaderBytes + 11);
    Patch(header, 8, kWorldCheckpointMaxPayloadBytes, 8);
    RejectControl("maximum-declaration-short-input", header, 0, header.size(), bytes, kNoFailure,
        CountingInput::Failure::NONE, std::ios::goodbit, false, true);
    for (const auto tail : {std::size_t{1}, std::size_t{32768}, std::size_t{131072}}) {
        RejectControl("trailing-input", bytes, tail, bytes.size() + 1, bytes);
    }
    auto corrupt = bytes;
    corrupt[16] ^= 1;
    RejectControl("checksum", corrupt, 0, corrupt.size(), bytes);
    for (const auto failure : {CountingInput::Failure::RUNTIME, CountingInput::Failure::IO}) {
        for (const auto at : {std::size_t{0}, std::size_t{13}, std::size_t{24}, std::size_t{8192}, bytes.size()}) {
            RejectControl("read-exception", bytes, 0, at, bytes, at, failure);
        }
    }
    RejectControl("exception-mask-read-error", bytes, 0, 8192, bytes, 8192,
        CountingInput::Failure::IO, std::ios::goodbit, true);
    for (const auto preset : {std::ios::badbit, std::ios::badbit | std::ios::eofbit,
        std::ios::failbit, std::ios::failbit | std::ios::eofbit}) {
        RejectControl("preset-stream-error", bytes, 0, 0, bytes, kNoFailure,
            CountingInput::Failure::NONE, preset);
    }
    RejectControl("short-payload-eof-exceptions", std::span<const u8>(bytes).first(255), 0, 255,
        bytes, kNoFailure, CountingInput::Failure::NONE, std::ios::goodbit, true);
    ReadDiagnosticControl(bytes);
    FactoryControls<WorldPersistenceStore>(bytes);
    RelationControls<WorldPersistenceStore>();
    std::printf("checkpoint_stream_bounds checks=%zu failures=%zu\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
