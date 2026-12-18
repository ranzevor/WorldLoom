// 逐个真实分配点核计划和关联候选、完整旧输出、借用输入及关闭故障后的同调用重试。
#include <worldloom/kernel/world_migration.hpp>
#include "../support/world_migration_fixtures.hpp"
#include "../support/world_migration_schema1_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <span>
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
namespace fixture = worldloom::tests::migration;
namespace golden = worldloom::tests::world_migration_schema1_golden;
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
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> document, first, last;
    const WorldMigrationSourceDescriptor* descriptor_pointer;
    const WorldCheckpoint* checkpoint_pointer;
    const u8* document_pointer;
    const u8* first_pointer = nullptr;
    const u8* last_pointer = nullptr;
    explicit SavedSource(const WorldMigrationSource& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          document(source.CheckpointBytes().begin(), source.CheckpointBytes().end()),
          descriptor_pointer(source.Describe()), checkpoint_pointer(source.Checkpoint()),
          document_pointer(source.CheckpointBytes().data()) {
        if (const auto view = source.FirstFrame()) {
            first.assign(view->bytes.begin(), view->bytes.end()); first_pointer = view->bytes.data();
        }
        if (const auto view = source.LastFrame()) {
            last.assign(view->bytes.begin(), view->bytes.end()); last_pointer = view->bytes.data();
        }
    }
    void Check(const WorldMigrationSource& source) const {
        Require(source.HasValue() && *source.Describe() == descriptor && *source.Checkpoint() == checkpoint &&
            Equal(source.CheckpointBytes(), document), "实际来源完整描述、检查点和原字节保持");
        Require(source.Describe() == descriptor_pointer && source.Checkpoint() == checkpoint_pointer &&
            source.CheckpointBytes().data() == document_pointer, "实际来源所有权和借用视图保持");
        const auto a = source.FirstFrame(), b = source.LastFrame();
        Require(a.has_value() == !first.empty() && b.has_value() == !last.empty(), "实际来源首末可见状态保持");
        if (a) Require(Equal(a->bytes, first) && Equal(b->bytes, last) &&
            a->bytes.data() == first_pointer && b->bytes.data() == last_pointer, "实际来源首末完整原帧与借用地址保持");
    }
};
struct SavedPlan {
    WorldMigrationPlanDocument document;
    const WorldMigrationPlanDocument* pointer;
    explicit SavedPlan(const WorldMigrationPlan& value) : document(*value.Describe()), pointer(value.Describe()) {}
    void Check(const WorldMigrationPlan& value, bool identity) const {
        Require(value.HasValue() && *value.Describe() == document, "完整非空计划保持全部字段和值");
        if (identity) Require(value.Describe() == pointer, "计划失败保持旧拥有对象与借用地址");
    }
};
struct SavedLink {
    WorldMigrationLinkDocument document;
    std::vector<u8> plan;
    const WorldMigrationLinkDocument* pointer;
    const u8* bytes_pointer;
    explicit SavedLink(const WorldMigrationLink& value) : document(*value.Describe()),
        plan(value.PlanBytes().begin(), value.PlanBytes().end()), pointer(value.Describe()), bytes_pointer(value.PlanBytes().data()) {}
    void Check(const WorldMigrationLink& value, bool identity) const {
        Require(value.HasValue() && *value.Describe() == document && Equal(value.PlanBytes(), plan),
            "完整非空关联保持全部文档和原计划字节");
        if (identity) Require(value.Describe() == pointer && value.PlanBytes().data() == bytes_pointer,
            "关联失败保持旧拥有对象和借用原计划地址");
    }
};
u64 FNV(std::span<const u8> bytes) {
    u64 result = 14695981039346656037ull;
    for (const auto byte : bytes) { result ^= byte; result *= 1099511628211ull; }
    return result;
}
void Put(std::vector<u8>& bytes, std::size_t begin, u64 value) {
    for (unsigned i = 0; i < 8; ++i) bytes.at(begin + i) = static_cast<u8>(value >> (i * 8));
}
struct Inputs {
    WorldMigrationSource source, target, wrong_source;
    WorldMigrationPlanDocument plan, rejected_plan;
    WorldMigrationLink link;
    std::vector<u8> plan_bytes, link_bytes, rejected_plan_bytes, rejected_link_bytes;
    std::unique_ptr<SavedSource> saved_source, saved_target, saved_wrong;
    std::unique_ptr<SavedLink> saved_link;
    WorldMigrationPlanDocument saved_plan, saved_rejected_plan;
    std::vector<u8> saved_plan_bytes, saved_link_bytes, saved_rejected_plan_bytes, saved_rejected_link_bytes;
    Inputs() {
        auto runtime = fixture::Source();
        const auto checkpoint = runtime->ExportCheckpoint();
        WorldCheckpoint changed; fixture::ChangedTarget(checkpoint, &changed);
        fixture::Capture(checkpoint, &source, true, 2, true);
        fixture::Capture(changed, &target, true, 2);
        fixture::Capture(checkpoint, &wrong_source);
        fixture::Plan(source, changed, &plan);
        Require(!checkpoint.events.empty() && !checkpoint.actions.empty() && !checkpoint.active_actions.empty() &&
            !checkpoint.receipts.empty() && checkpoint.entities.size() == 2 && checkpoint.relations.IsPresent() &&
            !checkpoint.relations.Get()->facts.empty() && !checkpoint.active_actions.begin()->second.reservations.empty() &&
            !plan.losses.empty() && !plan.pending.empty(),
            "实际夹具包含历史、关系、活动、预约、回执、所有类型字段和损失");
        Require(WorldMigrationPlanCodec::CheckDocument(plan) == ErrorCode::SUCCESS, "实际非空计划合法");
        Require(WorldMigrationPlanCodec::Encode(plan, &plan_bytes) == ErrorCode::SUCCESS, "实际非空计划编码成功");
        Require(WorldMigrationLinkBuilder::Build(source, target, plan, &link) == ErrorCode::SUCCESS, "实际来源绑定成功");
        Require(WorldMigrationLinkCodec::Encode(link, &link_bytes) == ErrorCode::SUCCESS, "实际非空关联编码成功");
        Require(WorldMigrationLinkBuilder::CheckBinding(link, source, target) == ErrorCode::SUCCESS, "真实关联可重核");
        Require(WorldMigrationLinkBuilder::CheckBinding(link, wrong_source, target) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
            "同状态异实际来源不能匹配");
        rejected_plan = plan;
        rejected_plan.queries.erase(std::remove_if(rejected_plan.queries.begin(), rejected_plan.queries.end(),
            [](const auto& query) { return std::holds_alternative<WorldMigrationPreservedState>(query.subject); }),
            rejected_plan.queries.end());
        Require(WorldMigrationPlanCodec::CheckDocument(rejected_plan) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
            "拒绝控制缺完整状态验收查询");
        rejected_plan_bytes = plan_bytes; rejected_plan_bytes.pop_back();
        rejected_link_bytes = link_bytes; rejected_link_bytes.pop_back();
        Put(rejected_link_bytes, 8, rejected_link_bytes.size() - kWorldMigrationLinkHeaderBytes);
        Put(rejected_link_bytes, 16, FNV(std::span<const u8>(rejected_link_bytes).subspan(kWorldMigrationLinkHeaderBytes)));
        saved_source = std::make_unique<SavedSource>(source); saved_target = std::make_unique<SavedSource>(target);
        saved_wrong = std::make_unique<SavedSource>(wrong_source); saved_link = std::make_unique<SavedLink>(link);
        saved_plan = plan; saved_rejected_plan = rejected_plan;
        saved_plan_bytes = plan_bytes; saved_link_bytes = link_bytes;
        saved_rejected_plan_bytes = rejected_plan_bytes; saved_rejected_link_bytes = rejected_link_bytes;
    }
    void Check() const {
        saved_source->Check(source); saved_target->Check(target); saved_wrong->Check(wrong_source);
        saved_link->Check(link, true);
        Require(plan == saved_plan && rejected_plan == saved_rejected_plan, "实际拥有型输入计划保持全部条目和值");
        Require(Equal(plan_bytes, saved_plan_bytes) && Equal(link_bytes, saved_link_bytes) &&
            Equal(rejected_plan_bytes, saved_rejected_plan_bytes) && Equal(rejected_link_bytes, saved_rejected_link_bytes),
            "合法及非法编解码输入保持全部原字节");
    }
};
enum class Operation { CheckDocument, PlanEncode, PlanDecode, Build, LinkEncode, LinkDecode, CheckBinding, ReturnPlan, ReturnLink };
struct Case {
    const char* name;
    Operation operation;
    bool diagnostic = false, reject = false, alias = false, independent = false;
};
constexpr std::array<Case, 34> cases{{
    {"check-document", Operation::CheckDocument}, {"check-document-diagnostic", Operation::CheckDocument, true},
    {"plan-encode", Operation::PlanEncode}, {"plan-encode-diagnostic", Operation::PlanEncode, true},
    {"plan-decode", Operation::PlanDecode}, {"plan-decode-diagnostic", Operation::PlanDecode, true},
    {"link-build", Operation::Build}, {"link-build-diagnostic", Operation::Build, true},
    {"link-encode", Operation::LinkEncode}, {"link-encode-diagnostic", Operation::LinkEncode, true},
    {"link-decode", Operation::LinkDecode}, {"link-decode-diagnostic", Operation::LinkDecode, true},
    {"check-binding", Operation::CheckBinding}, {"check-binding-diagnostic", Operation::CheckBinding, true},
    {"plan-decode-borrow-old-link", Operation::PlanDecode, false, false, true},
    {"plan-decode-borrow-old-link-diagnostic", Operation::PlanDecode, true, false, true},
    {"link-build-borrow-old-plan", Operation::Build, false, false, true},
    {"link-build-borrow-old-plan-diagnostic", Operation::Build, true, false, true},
    {"check-document-reject", Operation::CheckDocument, false, true},
    {"check-document-reject-diagnostic", Operation::CheckDocument, true, true},
    {"plan-decode-reject", Operation::PlanDecode, false, true},
    {"plan-decode-reject-diagnostic", Operation::PlanDecode, true, true},
    {"link-build-reject", Operation::Build, false, true},
    {"link-build-reject-diagnostic", Operation::Build, true, true},
    {"link-decode-reject", Operation::LinkDecode, false, true},
    {"link-decode-reject-diagnostic", Operation::LinkDecode, true, true},
    {"check-binding-reject", Operation::CheckBinding, false, true},
    {"check-binding-reject-diagnostic", Operation::CheckBinding, true, true},
    {"plan-decode-independent", Operation::PlanDecode, false, false, false, true},
    {"plan-decode-independent-diagnostic", Operation::PlanDecode, true, false, false, true},
    {"link-decode-independent", Operation::LinkDecode, false, false, false, true},
    {"link-decode-independent-diagnostic", Operation::LinkDecode, true, false, false, true},
    {"owning-plan-return", Operation::ReturnPlan}, {"owning-link-return", Operation::ReturnLink}
}};
WorldMigrationPlanDocument ReturnPlan(const WorldMigrationPlanDocument& source) {
    WorldMigrationPlanDocument candidate(source);
    return candidate;
}
WorldMigrationLinkDocument ReturnLink(const WorldMigrationLinkDocument& source) {
    WorldMigrationLinkDocument candidate(source);
    return candidate;
}
struct Outputs {
    WorldMigrationPlan plan;
    WorldMigrationLink link;
    std::vector<u8> bytes;
    std::unique_ptr<WorldMigrationPlanDocument> returned_plan;
    std::unique_ptr<WorldMigrationLinkDocument> returned_link;
    std::unique_ptr<SavedPlan> saved_plan;
    std::unique_ptr<SavedLink> saved_link;
    std::vector<u8> saved_bytes;
    const u8* bytes_pointer = nullptr;
    std::unique_ptr<WorldMigrationPlanDocument> saved_returned_plan;
    std::unique_ptr<WorldMigrationLinkDocument> saved_returned_link;
    const WorldMigrationPlanDocument* returned_plan_pointer = nullptr;
    const WorldMigrationLinkDocument* returned_link_pointer = nullptr;
    Outputs(const Case& test, const Inputs& input) {
        if (test.operation == Operation::PlanDecode) {
            const auto old_bytes = test.alias || test.independent ? std::span<const u8>(input.plan_bytes) :
                std::span<const u8>(golden::active_journal_plan);
            Require(WorldMigrationPlanCodec::Decode(old_bytes, &plan) == ErrorCode::SUCCESS, "计划旧输出为完整非空合法值");
            saved_plan = std::make_unique<SavedPlan>(plan);
            if (test.alias) {
                Require(WorldMigrationLinkCodec::Decode(golden::active_journal_wlm1, &link) == ErrorCode::SUCCESS,
                    "借用来源为独立完整旧关联");
                saved_link = std::make_unique<SavedLink>(link);
            }
        }
        if (test.operation == Operation::Build || test.operation == Operation::LinkDecode) {
            const auto old_bytes = test.alias ? std::span<const u8>(input.link_bytes) : std::span<const u8>(golden::active_journal_wlm1);
            Require(WorldMigrationLinkCodec::Decode(old_bytes, &link) == ErrorCode::SUCCESS, "关联旧输出为完整非空合法值");
            saved_link = std::make_unique<SavedLink>(link);
        }
        if (test.operation == Operation::PlanEncode || test.operation == Operation::LinkEncode) {
            bytes.assign(golden::active_journal_wlm1.begin(), golden::active_journal_wlm1.end());
            saved_bytes = bytes; bytes_pointer = bytes.data();
        }
        if (test.operation == Operation::ReturnPlan) {
            returned_plan = std::make_unique<WorldMigrationPlanDocument>(golden::ExpectedActiveJournalPlan());
            saved_returned_plan = std::make_unique<WorldMigrationPlanDocument>(*returned_plan);
            returned_plan_pointer = returned_plan.get();
        }
        if (test.operation == Operation::ReturnLink) {
            returned_link = std::make_unique<WorldMigrationLinkDocument>(golden::ExpectedLink("active_journal"));
            saved_returned_link = std::make_unique<WorldMigrationLinkDocument>(*returned_link);
            returned_link_pointer = returned_link.get();
        }
    }
    void CheckOld(const Case& test) const {
        if (saved_plan) saved_plan->Check(plan, true);
        if (saved_link) saved_link->Check(link, true);
        if (!saved_bytes.empty()) Require(Equal(bytes, saved_bytes) && bytes.data() == bytes_pointer,
            "字节失败保持完整旧输出和借用地址");
        if (test.operation == Operation::ReturnPlan) Require(*returned_plan == *saved_returned_plan &&
            returned_plan.get() == returned_plan_pointer, "拥有型计划返回失败保持完整旧候选");
        if (test.operation == Operation::ReturnLink) Require(*returned_link == *saved_returned_link &&
            returned_link.get() == returned_link_pointer, "拥有型关联返回失败保持完整旧候选");
    }
};
ErrorCode Invoke(const Case& test, const Inputs& input, Outputs& output, std::string* diagnostic) {
    switch (test.operation) {
        case Operation::CheckDocument:
            return WorldMigrationPlanCodec::CheckDocument(test.reject ? input.rejected_plan : input.plan, diagnostic);
        case Operation::PlanEncode:
            return WorldMigrationPlanCodec::Encode(input.plan, &output.bytes, diagnostic);
        case Operation::PlanDecode: {
            const auto bytes = test.alias ? output.link.PlanBytes() : test.independent ?
                std::span<const u8>(golden::active_journal_plan) : test.reject ?
                std::span<const u8>(input.rejected_plan_bytes) : std::span<const u8>(input.plan_bytes);
            return WorldMigrationPlanCodec::Decode(bytes, &output.plan, diagnostic);
        }
        case Operation::Build:
            return WorldMigrationLinkBuilder::Build(test.reject ? input.wrong_source : input.source, input.target,
                test.alias ? output.link.Describe()->plan : input.plan, &output.link, diagnostic);
        case Operation::LinkEncode:
            return WorldMigrationLinkCodec::Encode(input.link, &output.bytes, diagnostic);
        case Operation::LinkDecode:
            return WorldMigrationLinkCodec::Decode(test.independent ? std::span<const u8>(golden::active_journal_wlm1) :
                test.reject ? std::span<const u8>(input.rejected_link_bytes) : std::span<const u8>(input.link_bytes), &output.link, diagnostic);
        case Operation::CheckBinding:
            return WorldMigrationLinkBuilder::CheckBinding(input.link, test.reject ? input.wrong_source : input.source, input.target, diagnostic);
        case Operation::ReturnPlan: {
            auto candidate = std::make_unique<WorldMigrationPlanDocument>(ReturnPlan(input.plan));
            output.returned_plan.swap(candidate); return ErrorCode::SUCCESS;
        }
        case Operation::ReturnLink: {
            auto candidate = std::make_unique<WorldMigrationLinkDocument>(ReturnLink(*input.link.Describe()));
            output.returned_link.swap(candidate); return ErrorCode::SUCCESS;
        }
    }
    std::abort();
}
void CheckSuccess(const Case& test, const Inputs& input, const Outputs& output) {
    switch (test.operation) {
        case Operation::PlanEncode: Require(Equal(output.bytes, input.plan_bytes), "成功交付完整实际计划字节"); break;
        case Operation::LinkEncode: Require(Equal(output.bytes, input.link_bytes), "成功交付完整实际WLM1字节"); break;
        case Operation::PlanDecode:
            Require(output.plan.HasValue() && *output.plan.Describe() == (test.alias || test.independent ?
                golden::ExpectedActiveJournalPlan() : input.plan), "成功解码完整计划逐项等于实际或独立固定期望");
            if (test.alias) output.saved_link->Check(output.link, true);
            break;
        case Operation::Build:
            Require(*output.link.Describe() == *input.link.Describe() && Equal(output.link.PlanBytes(), input.link.PlanBytes()),
                "成功绑定完整实际关联及原计划字节"); break;
        case Operation::LinkDecode:
            Require(output.link.HasValue() && *output.link.Describe() == (test.independent ?
                golden::ExpectedLink("active_journal") : *input.link.Describe()) && Equal(output.link.PlanBytes(), test.independent ?
                std::span<const u8>(golden::active_journal_plan) : input.link.PlanBytes()),
                "成功解码完整关联逐项等于实际或独立固定期望"); break;
        case Operation::ReturnPlan: Require(*output.returned_plan == input.plan, "拥有型返回交付完整计划"); break;
        case Operation::ReturnLink: Require(*output.returned_link == *input.link.Describe(), "拥有型返回交付完整关联"); break;
        case Operation::CheckDocument: case Operation::CheckBinding: break;
    }
}
struct RunResult { std::size_t points; bool threw; };
RunResult Run(const Case& test, const Inputs& input, std::size_t point) {
    Outputs output(test, input);
    std::string diagnostic(0, '\0');
    auto code = ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    bool threw = false;
    Arm(point);
    try { code = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr); }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { armed = false; Require(false, "只允许分配故障bad_alloc传播"); }
    armed = false;
    const auto points = calls;
    input.Check();
    if (injected || test.reject) {
        Require(threw || code != ErrorCode::SUCCESS, "实际分配故障或非法输入不交付成功");
        if (injected && !threw) Require(code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "分配故障使用既有0x10ED或bad_alloc传播");
        output.CheckOld(test);
    } else {
        Require(!threw && code == ErrorCode::SUCCESS, "无故障控制及末尾哨兵成功");
        CheckSuccess(test, input, output);
    }
    // 原借用仍保持有效；故障后的重试调用使用原对象和同一输入，不重新构造来源。
    if (injected) {
        const auto retry = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr);
        const auto rejected = test.operation == Operation::Build || test.operation == Operation::CheckBinding ?
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH : ErrorCode::ERR_WORLD_MIGRATION_INVALID;
        Require(retry == (test.reject ? rejected : ErrorCode::SUCCESS), "关闭故障后同对象同输入同调用合法重试");
        if (test.reject) output.CheckOld(test); else CheckSuccess(test, input, output);
        input.Check();
    }
    if (test.reject && !injected) {
        const auto rejected = test.operation == Operation::Build || test.operation == Operation::CheckBinding ?
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH : ErrorCode::ERR_WORLD_MIGRATION_INVALID;
        Require(code == rejected, "无故障非法控制返回具体拒绝原因");
    }
    return {points, threw};
}
void ViewsAndSwap(const Inputs& input) {
    WorldMigrationPlan plan, other_plan;
    WorldMigrationLink link, other_link;
    Require(WorldMigrationPlanCodec::Decode(input.plan_bytes, &plan) == ErrorCode::SUCCESS, "计划视图控制成功");
    Require(WorldMigrationLinkCodec::Decode(input.link_bytes, &link) == ErrorCode::SUCCESS, "关联视图控制成功");
    const auto* plan_pointer = plan.Describe(); const auto* link_pointer = link.Describe();
    const auto* bytes_pointer = link.PlanBytes().data();
    Arm(kMeasure);
    const bool present = plan.HasValue() && link.HasValue() && plan.Describe() && link.Describe() && !link.PlanBytes().empty();
    plan.Swap(other_plan); link.Swap(other_link);
    const bool transferred = !plan.HasValue() && !link.HasValue() && other_plan.Describe() == plan_pointer &&
        other_link.Describe() == link_pointer && other_link.PlanBytes().data() == bytes_pointer;
    armed = false;
    Require(present && transferred && calls == 0 && !injected, "计划关联只读视图和Swap无分配并保持所有权地址");
}
}

int main(int argc, char** argv) {
    if (argc > 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d\n", stage, mode, offset, injected);
        std::_Exit(86);
    });
    const Inputs input;
    ViewsAndSwap(input);
    std::size_t groups = 0, fault_points = 0, propagated = 0;
    for (const auto& test : cases) {
        if (argc == 2 && std::strstr(test.name, argv[1]) == nullptr) continue;
        stage = test.name;
        for (const char* selected : {"single", "persistent"}) {
            mode = selected; persistent = mode[0] == 'p';
            const auto first = Run(test, input, kMeasure), second = Run(test, input, kMeasure);
            Require(first.points == second.points && first.points != 0, "两次控制实际分配数相等且存在真实分配点");
            std::size_t group_throws = 0;
            for (offset = 0; offset <= first.points; ++offset) {
                const auto result = Run(test, input, offset);
                Require(injected == (offset < first.points), "全部测得分配点实际注入且末尾哨兵无注入");
                fault_points += injected; group_throws += result.threw;
            }
            if (persistent && test.diagnostic) Require(group_throws != 0, "持续不足实际覆盖诊断分配异常传播");
            propagated += group_throws; ++groups;
            std::printf("allocation_group=%s mode=%s points=%zu propagated=%zu status=passed\n", stage, mode, first.points, group_throws);
        }
    }
    if (groups == 0) return 2;
    std::printf("world_migration_allocation groups=%zu fault_points=%zu propagated=%zu checks=%zu status=passed\n",
        groups, fault_points, propagated, checks);
    return 0;
}
