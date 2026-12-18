// 逐个实际分配点核声明演化完整候选、旧输出和借用地址，关闭故障后用同一对象重试。
#include <worldloom/kernel/world_migration.hpp>
#include "../support/world_migration_schema2_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";
std::string_view sample_name = "initial";
std::size_t offset = 0, checks = 0;
void ObserveAllocation() {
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
    ObserveAllocation();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation();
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
namespace golden = worldloom::tests::world_migration_schema2_golden;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL sample=%.*s stage=%s mode=%s offset=%zu injected=%d reason=%s\n",
            static_cast<int>(sample_name.size()), sample_name.data(), stage, mode, offset, injected, reason);
        std::exit(1);
    }
}
void Arm(std::size_t point) noexcept {
    remaining = point; calls = 0; injected = false; armed = true;
}
bool Equal(std::span<const u8> left, std::span<const u8> right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end());
}
struct SavedFrame {
    WorldCapturedJournalFrameBoundary boundary;
    std::vector<u8> bytes, checkpoint;
    const u8* bytes_pointer;
    const u8* checkpoint_pointer;
    explicit SavedFrame(const WorldCapturedJournalFrameView& frame)
        : boundary{frame.begin, frame.end, frame.schema_version, frame.revision},
          bytes(frame.bytes.begin(), frame.bytes.end()), checkpoint(frame.checkpoint_bytes.begin(), frame.checkpoint_bytes.end()),
          bytes_pointer(frame.bytes.data()), checkpoint_pointer(frame.checkpoint_bytes.data()) {}
    void Check(const WorldCapturedJournalFrameView& frame) const {
        Require(boundary == WorldCapturedJournalFrameBoundary{frame.begin, frame.end, frame.schema_version, frame.revision} &&
            Equal(frame.bytes, bytes) && Equal(frame.checkpoint_bytes, checkpoint), "真实首末帧保持完整边界、原帧和检查点字节");
        Require(frame.bytes.data() == bytes_pointer && frame.checkpoint_bytes.data() == checkpoint_pointer,
            "真实首末帧借用地址保持");
    }
};
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> bytes;
    const WorldMigrationSourceDescriptor* descriptor_pointer;
    const WorldCheckpoint* checkpoint_pointer;
    const u8* bytes_pointer;
    std::optional<SavedFrame> first, last;
    explicit SavedSource(const WorldMigrationSource& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          bytes(source.CheckpointBytes().begin(), source.CheckpointBytes().end()), descriptor_pointer(source.Describe()),
          checkpoint_pointer(source.Checkpoint()), bytes_pointer(source.CheckpointBytes().data()) {
        if (const auto frame = source.FirstFrame()) first.emplace(*frame);
        if (const auto frame = source.LastFrame()) last.emplace(*frame);
    }
    void Check(const WorldMigrationSource& source) const {
        Require(source.HasValue() && *source.Describe() == descriptor && *source.Checkpoint() == checkpoint &&
            Equal(source.CheckpointBytes(), bytes), "真实来源保持完整描述、世界状态与原字节");
        Require(source.Describe() == descriptor_pointer && source.Checkpoint() == checkpoint_pointer &&
            source.CheckpointBytes().data() == bytes_pointer, "真实来源拥有对象和借用地址保持");
        const auto a = source.FirstFrame(), b = source.LastFrame();
        Require(a.has_value() == first.has_value() && b.has_value() == last.has_value(), "真实来源首末可见状态保持");
        if (a) first->Check(*a);
        if (b) last->Check(*b);
    }
};
struct SavedPlan {
    WorldMigrationPlanDocument document;
    const WorldMigrationPlanDocument* pointer;
    explicit SavedPlan(const WorldMigrationPlan& plan) : document(*plan.Describe()), pointer(plan.Describe()) {}
    void Check(const WorldMigrationPlan& plan) const {
        Require(plan.HasValue() && *plan.Describe() == document && plan.Describe() == pointer,
            "非空完整计划及Describe借用地址保持");
    }
};
struct SavedLink {
    WorldMigrationLinkDocument document;
    std::vector<u8> bytes;
    const WorldMigrationLinkDocument* pointer;
    const u8* bytes_pointer;
    explicit SavedLink(const WorldMigrationLink& link) : document(*link.Describe()),
        bytes(link.PlanBytes().begin(), link.PlanBytes().end()), pointer(link.Describe()), bytes_pointer(link.PlanBytes().data()) {}
    void Check(const WorldMigrationLink& link) const {
        Require(link.HasValue() && *link.Describe() == document && Equal(link.PlanBytes(), bytes),
            "非空完整关联保持全部字段及原计划字节");
        Require(link.Describe() == pointer && link.PlanBytes().data() == bytes_pointer,
            "关联Describe和PlanBytes借用地址保持");
    }
};
u64 FNV(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (const auto byte : bytes) { result ^= byte; result *= 1099511628211ull; }
    return result;
}
void Put(std::vector<u8>& bytes, std::size_t begin, u64 value) {
    for (unsigned index = 0; index < 8; ++index) bytes.at(begin + index) = static_cast<u8>(value >> (index * 8));
}
struct Inputs {
    const golden::Sample& sample;
    const golden::Sample& other;
    WorldMigrationSource source, target;
    WorldMigrationPlan plan;
    WorldMigrationLink link;
    WorldMigrationPlanDocument rejected_plan;
    std::vector<u8> rejected_plan_bytes, rejected_link_bytes;
    std::unique_ptr<SavedSource> saved_source, saved_target;
    std::unique_ptr<SavedPlan> saved_plan;
    std::unique_ptr<SavedLink> saved_link;
    WorldMigrationPlanDocument saved_rejected_plan;
    std::vector<u8> saved_rejected_plan_bytes, saved_rejected_link_bytes;
    const u8* rejected_plan_pointer = nullptr;
    const u8* rejected_link_pointer = nullptr;
    explicit Inputs(std::size_t index) : sample(golden::samples[index]), other(golden::samples[1 - index]) {
        Require(WorldMigrationPlanCodec::Decode(sample.plan, &plan) == ErrorCode::SUCCESS, "完整独立schema2计划控制成功");
        Require(WorldMigrationLinkCodec::Decode(sample.link, &link) == ErrorCode::SUCCESS, "完整独立WLM2关联控制成功");
        Require(WorldMigrationSourceCapture::CaptureCheckpoint(sample.source, &source) == ErrorCode::SUCCESS &&
            WorldMigrationSourceCapture::CaptureJournal(sample.journal, &target) == ErrorCode::SUCCESS,
            "独立WLC3和目标首WLJ捕获真实资源");
        Require(WorldMigrationLinkBuilder::CheckBinding(link, source, target) == ErrorCode::SUCCESS,
            "完整独立WLM2与真实两端匹配");
        const auto& document = *plan.Describe();
        const auto& checkpoint = *source.Checkpoint();
        Require(document.schema_version == 2 && document.declaration_evolution && !document.entities.empty() &&
            !document.fields.empty() && !document.old_rules.empty() && !document.pending.empty() &&
            !checkpoint.entities.empty() && !checkpoint.actions.empty() && !checkpoint.active_actions.empty() &&
            !checkpoint.events.empty() && !checkpoint.receipts.empty() && checkpoint.relations.IsPresent() &&
            checkpoint.relations.Get()->facts.empty() && checkpoint.relations.Get()->next_relation_id == 1 &&
            checkpoint.relations.Get()->options == document.declaration_evolution->source_options &&
            !checkpoint.relations.Get()->options.types.empty() && !checkpoint.active_actions.begin()->second.reservations.empty(),
            "独立来源精确保持声明、空事实及首游标，实体字段、活动预约和历史回执非空");
        std::size_t probes = 0, steps = 0;
        for (const auto& query : document.queries) {
            if (const auto* expected = std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
                ++probes;
                for (const auto& step : expected->expected.steps) {
                    ++steps;
                    Require(!step.receipt.relation_changes.empty() && !step.receipt.relation_contributions.empty(),
                        "三个活动场景的完整关系效果与贡献非空");
                }
            }
        }
        Require(probes == 3 && steps == 4, "完整独立计划持有三场景四步回执");
        rejected_plan = document;
        rejected_plan.queries.erase(std::remove_if(rejected_plan.queries.begin(), rejected_plan.queries.end(),
            [](const auto& query) { return std::holds_alternative<WorldMigrationDeclarationPreservedState>(query.subject); }),
            rejected_plan.queries.end());
        Require(WorldMigrationPlanCodec::CheckDocument(rejected_plan) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
            "无完整声明保留查询的拒绝控制返回具体原因");
        rejected_plan_bytes.assign(sample.plan.begin(), sample.plan.end()); rejected_plan_bytes.pop_back();
        rejected_link_bytes.assign(sample.link.begin(), sample.link.end());
        const auto plan_begin = sample.link.size() - sample.plan.size();
        Require(plan_begin >= kWorldMigrationLinkHeaderBytes + 40 &&
            Equal(std::span<const u8>(rejected_link_bytes).subspan(plan_begin), sample.plan), "WLM2末尾为完整独立计划原文");
        rejected_link_bytes.pop_back();
        Put(rejected_link_bytes, plan_begin - 40, sample.plan.size() - 1);
        const auto hash = SHA256::Hash(std::span<const u8>(rejected_link_bytes).subspan(plan_begin));
        std::copy(hash.bytes.begin(), hash.bytes.end(), rejected_link_bytes.begin() + static_cast<std::ptrdiff_t>(plan_begin - 32));
        Put(rejected_link_bytes, 8, rejected_link_bytes.size() - kWorldMigrationLinkHeaderBytes);
        Put(rejected_link_bytes, 16, FNV(std::span<const u8>(rejected_link_bytes).subspan(kWorldMigrationLinkHeaderBytes)));
        saved_source = std::make_unique<SavedSource>(source); saved_target = std::make_unique<SavedSource>(target);
        saved_plan = std::make_unique<SavedPlan>(plan); saved_link = std::make_unique<SavedLink>(link);
        saved_rejected_plan = rejected_plan; saved_rejected_plan_bytes = rejected_plan_bytes;
        saved_rejected_link_bytes = rejected_link_bytes;
        rejected_plan_pointer = rejected_plan_bytes.data(); rejected_link_pointer = rejected_link_bytes.data();
    }
    void Check() const {
        saved_source->Check(source); saved_target->Check(target); saved_plan->Check(plan); saved_link->Check(link);
        Require(rejected_plan == saved_rejected_plan && Equal(rejected_plan_bytes, saved_rejected_plan_bytes) &&
            Equal(rejected_link_bytes, saved_rejected_link_bytes), "非法控制保持完整拥有型计划和原字节");
        Require(rejected_plan_bytes.data() == rejected_plan_pointer && rejected_link_bytes.data() == rejected_link_pointer,
            "非法字节输入借用地址保持");
    }
};
enum class Operation { CheckDocument, PlanEncode, PlanDecode, Build, LinkEncode, LinkDecode, CheckBinding };
struct Case {
    const char* name;
    Operation operation;
    bool diagnostic = false, reject = false, alias = false;
};
constexpr std::array<Case, 36> cases{{
    {"check-document", Operation::CheckDocument}, {"check-document-diagnostic", Operation::CheckDocument, true},
    {"plan-encode", Operation::PlanEncode}, {"plan-encode-diagnostic", Operation::PlanEncode, true},
    {"plan-decode", Operation::PlanDecode}, {"plan-decode-diagnostic", Operation::PlanDecode, true},
    {"link-build", Operation::Build}, {"link-build-diagnostic", Operation::Build, true},
    {"link-encode", Operation::LinkEncode}, {"link-encode-diagnostic", Operation::LinkEncode, true},
    {"link-decode", Operation::LinkDecode}, {"link-decode-diagnostic", Operation::LinkDecode, true},
    {"check-binding", Operation::CheckBinding}, {"check-binding-diagnostic", Operation::CheckBinding, true},
    {"check-document-borrow-old-link", Operation::CheckDocument, false, false, true},
    {"check-document-borrow-old-link-diagnostic", Operation::CheckDocument, true, false, true},
    {"plan-encode-borrow-old-link", Operation::PlanEncode, false, false, true},
    {"plan-encode-borrow-old-link-diagnostic", Operation::PlanEncode, true, false, true},
    {"plan-decode-borrow-old-link", Operation::PlanDecode, false, false, true},
    {"plan-decode-borrow-old-link-diagnostic", Operation::PlanDecode, true, false, true},
    {"link-build-borrow-old-link", Operation::Build, false, false, true},
    {"link-build-borrow-old-link-diagnostic", Operation::Build, true, false, true},
    {"check-document-reject", Operation::CheckDocument, false, true},
    {"check-document-reject-diagnostic", Operation::CheckDocument, true, true},
    {"plan-encode-reject", Operation::PlanEncode, false, true},
    {"plan-encode-reject-diagnostic", Operation::PlanEncode, true, true},
    {"plan-decode-reject", Operation::PlanDecode, false, true},
    {"plan-decode-reject-diagnostic", Operation::PlanDecode, true, true},
    {"link-build-reject", Operation::Build, false, true},
    {"link-build-reject-diagnostic", Operation::Build, true, true},
    {"link-encode-reject", Operation::LinkEncode, false, true},
    {"link-encode-reject-diagnostic", Operation::LinkEncode, true, true},
    {"link-decode-reject", Operation::LinkDecode, false, true},
    {"link-decode-reject-diagnostic", Operation::LinkDecode, true, true},
    {"check-binding-reject", Operation::CheckBinding, false, true},
    {"check-binding-reject-diagnostic", Operation::CheckBinding, true, true}
}};
struct Outputs {
    WorldMigrationPlan plan;
    WorldMigrationLink link;
    std::vector<u8> bytes;
    std::unique_ptr<SavedPlan> saved_plan;
    std::unique_ptr<SavedLink> saved_link;
    std::vector<u8> saved_bytes;
    const u8* bytes_pointer = nullptr;
    Outputs(const Case& test, const Inputs& input) {
        Require(WorldMigrationPlanCodec::Decode(input.other.plan, &plan) == ErrorCode::SUCCESS,
            "旧计划输出为另一完整非空schema2样本");
        Require(WorldMigrationLinkCodec::Decode(test.alias ? input.sample.link : input.other.link, &link) == ErrorCode::SUCCESS,
            "旧关联输出为完整非空WLM2样本");
        bytes.assign(input.other.link.begin(), input.other.link.end());
        saved_plan = std::make_unique<SavedPlan>(plan); saved_link = std::make_unique<SavedLink>(link);
        saved_bytes = bytes; bytes_pointer = bytes.data();
    }
    void CheckBytes() const {
        Require(Equal(bytes, saved_bytes) && bytes.data() == bytes_pointer, "非空旧字节输出全部内容和借用地址保持");
    }
    void CheckOld() const { saved_plan->Check(plan); saved_link->Check(link); CheckBytes(); }
};
ErrorCode Expected(const Case& test) noexcept {
    if (!test.reject) return ErrorCode::SUCCESS;
    if (test.operation == Operation::Build || test.operation == Operation::CheckBinding)
        return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
    if (test.operation == Operation::LinkEncode) return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    return ErrorCode::ERR_WORLD_MIGRATION_INVALID;
}
ErrorCode Invoke(const Case& test, const Inputs& input, Outputs& output, std::string* diagnostic) {
    const auto& document = test.alias ? output.link.Describe()->plan : test.reject ? input.rejected_plan : *input.plan.Describe();
    switch (test.operation) {
        case Operation::CheckDocument: return WorldMigrationPlanCodec::CheckDocument(document, diagnostic);
        case Operation::PlanEncode: return WorldMigrationPlanCodec::Encode(document, &output.bytes, diagnostic);
        case Operation::PlanDecode: return WorldMigrationPlanCodec::Decode(test.alias ? output.link.PlanBytes() : test.reject ?
            std::span<const u8>(input.rejected_plan_bytes) : input.sample.plan, &output.plan, diagnostic);
        case Operation::Build: return WorldMigrationLinkBuilder::Build(test.reject ? input.target : input.source, input.target,
            test.alias ? output.link.Describe()->plan : *input.plan.Describe(), &output.link, diagnostic);
        case Operation::LinkEncode: {
            auto options = WorldMigrationCodecOptions{};
            if (test.reject) options.max_payload_bytes = input.sample.plan.size();
            return WorldMigrationLinkCodec::Encode(input.link, &output.bytes, diagnostic, options);
        }
        case Operation::LinkDecode: return WorldMigrationLinkCodec::Decode(test.reject ?
            std::span<const u8>(input.rejected_link_bytes) : input.sample.link, &output.link, diagnostic);
        case Operation::CheckBinding: return WorldMigrationLinkBuilder::CheckBinding(input.link,
            test.reject ? input.target : input.source, input.target, diagnostic);
    }
    std::abort();
}
void CheckSuccess(const Case& test, const Inputs& input, const Outputs& output) {
    switch (test.operation) {
        case Operation::PlanEncode: case Operation::LinkEncode:
            Require(Equal(output.bytes, test.operation == Operation::PlanEncode ? input.sample.plan : input.sample.link),
                "成功编码与完整独立原文逐字节一致");
            output.saved_plan->Check(output.plan); output.saved_link->Check(output.link); break;
        case Operation::PlanDecode:
            Require(output.plan.HasValue() && *output.plan.Describe() == *input.plan.Describe(), "成功解码保持完整schema2字段");
            output.saved_link->Check(output.link); output.CheckBytes(); break;
        case Operation::Build: case Operation::LinkDecode:
            Require(output.link.HasValue() && *output.link.Describe() == *input.link.Describe() &&
                Equal(output.link.PlanBytes(), input.sample.plan), "成功交付完整WLM2绑定和原计划字节");
            output.saved_plan->Check(output.plan); output.CheckBytes(); break;
        case Operation::CheckDocument: case Operation::CheckBinding: output.CheckOld(); break;
    }
}
struct RunResult { std::size_t points; bool threw, injected_success; };
RunResult Run(const Case& test, const Inputs& input, std::size_t point) {
    Outputs output(test, input);
    std::string diagnostic(0, '\0');
    auto code = ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    bool threw = false;
    Arm(point);
    try { code = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr); }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { armed = false; Require(false, "分配注入只允许bad_alloc诊断异常"); }
    armed = false;
    const auto points = calls;
    input.Check();
    if (threw) {
        Require(injected && test.diagnostic, "仅实际失败的诊断分配允许bad_alloc传播");
        output.CheckOld();
    } else if (code == ErrorCode::SUCCESS) {
        Require(!test.reject, "非法输入控制不能交付成功");
        CheckSuccess(test, input, output);
    } else {
        Require(code == Expected(test) || (injected && code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED),
            "失败必须返回具体拒绝原因或分配失败");
        Require(injected || test.reject, "合法无故障控制和末尾哨兵必须成功");
        output.CheckOld();
    }
    if (!injected) Require(!threw && code == Expected(test), "无故障控制与末尾哨兵返回完整成功或具体拒绝");
    // 原有借用视图仍有效；重试沿用相同来源、候选和诊断对象。
    if (injected) {
        Require(Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr) == Expected(test),
            "关闭故障后同对象同输入完整重试");
        if (test.reject) output.CheckOld(); else CheckSuccess(test, input, output);
        input.Check();
    }
    return {points, threw, injected && !threw && code == ErrorCode::SUCCESS};
}
void ViewsAndSwap(const Inputs& input) {
    WorldMigrationPlan plan, other_plan;
    WorldMigrationLink link, other_link;
    Require(WorldMigrationPlanCodec::Decode(input.sample.plan, &plan) == ErrorCode::SUCCESS &&
        WorldMigrationLinkCodec::Decode(input.sample.link, &link) == ErrorCode::SUCCESS, "视图和Swap控制成功");
    const auto* plan_pointer = plan.Describe();
    const auto* link_pointer = link.Describe();
    const auto* bytes_pointer = link.PlanBytes().data();
    Arm(kMeasure);
    const bool present = plan.HasValue() && link.HasValue() && plan.Describe() && link.Describe() && !link.PlanBytes().empty();
    plan.Swap(other_plan); link.Swap(other_link);
    const bool transferred = !plan.HasValue() && !link.HasValue() && other_plan.Describe() == plan_pointer &&
        other_link.Describe() == link_pointer && other_link.PlanBytes().data() == bytes_pointer;
    armed = false;
    Require(present && transferred && calls == 0 && !injected, "schema2只读视图与Swap无分配并转交原拥有地址");
}
}

int main(int argc, char** argv) {
    if (argc > 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE sample=%.*s stage=%s mode=%s offset=%zu injected=%d\n",
            static_cast<int>(sample_name.size()), sample_name.data(), stage, mode, offset, injected);
        std::_Exit(86);
    });
    std::size_t groups = 0, fault_points = 0, propagated = 0, injected_success = 0;
    for (std::size_t index = 0; index < 2; ++index) {
        sample_name = golden::samples[index].name;
        const Inputs input(index);
        ViewsAndSwap(input);
        for (const auto& test : cases) {
            if (argc == 2 && std::strstr(test.name, argv[1]) == nullptr) continue;
            stage = test.name;
            for (const auto* selected : {"single", "persistent"}) {
                mode = selected; persistent = mode[0] == 'p'; offset = kMeasure;
                const auto first = Run(test, input, kMeasure), second = Run(test, input, kMeasure);
                Require(first.points == second.points && first.points != 0, "两次控制实际分配点相等且非零");
                std::size_t group_throws = 0, group_success = 0;
                for (offset = 0; offset <= first.points; ++offset) {
                    const auto result = Run(test, input, offset);
                    Require(injected == (offset < first.points), "全部测得分配点均实际注入且末尾哨兵无注入");
                    fault_points += injected; group_throws += result.threw; group_success += result.injected_success;
                }
                if (persistent && test.diagnostic) Require(group_throws != 0, "持续不足覆盖实际诊断分配异常传播");
                if (!test.diagnostic) Require(group_throws == 0, "无诊断路径不传播分配异常");
                propagated += group_throws; injected_success += group_success; ++groups;
                std::printf("allocation_group=%s sample=%.*s mode=%s points=%zu propagated=%zu injected_success=%zu status=passed\n",
                    stage, static_cast<int>(sample_name.size()), sample_name.data(), mode, first.points, group_throws, group_success);
            }
        }
    }
    if (groups == 0) return 2;
    std::printf("world_migration_schema2_allocation groups=%zu fault_points=%zu propagated=%zu injected_success=%zu checks=%zu status=passed\n",
        groups, fault_points, propagated, injected_success, checks);
    return 0;
}
