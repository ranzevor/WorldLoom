#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_exact_fixtures.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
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
std::size_t checks = 0;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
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
void Arm(std::size_t point) noexcept { remaining = point; calls = 0; injected = false; armed = true; }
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
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete[](value, alignment); }
#undef WORLDLOOM_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace ex2=worldloom::tests::migration_execution_schema2;
void Require(bool ok,const char* reason) {
    ++checks;
    if (!ok) {
        armed=false;
        std::fprintf(stderr,"FAIL stage=%s mode=%s reason=%s\n",stage,mode,reason);
        std::exit(1);
    }
}
struct CallableCopyWitness {
    u64* copies;
    explicit CallableCopyWitness(u64* value):copies(value) {}
    CallableCopyWitness(const CallableCopyWitness& other):copies(other.copies) {++*copies;}
    CallableCopyWitness(CallableCopyWitness&&)=default;
};
bool SameCalls(const ex2::Calls& a,const ex2::Calls& b) noexcept {
    return a.global==b.global && a.recovery==b.recovery && a.legacy_query==b.legacy_query &&
        a.typed_query==b.typed_query && a.old_rule==b.old_rule && a.new_rule==b.new_rule;
}
void InstrumentRule(RuleDefinition* rule,u64* copies,u64* executions=nullptr) {
    const auto wrap=[copies,executions](auto& callback) {
        const auto original=callback;
        callback=[original,witness=CallableCopyWitness(copies),executions](const ActionSnapshot& view){
            (void)witness;
            if (executions) ++*executions;
            return original(view);
        };
    };
    wrap(rule->evaluator);
    for (auto& callback:rule->companions) wrap(callback);
    for (auto& callback:rule->reactions) wrap(callback);
}
void Instrument(ex2::Scenario& s,u64* copies) {
    auto old=ex2::Rule(1,&s.calls);
    InstrumentRule(&old,copies);
    const auto& cp=*s.source.Checkpoint();
    WorldRuntimeInstallation installation;
    installation.address=cp.address;installation.time_domain=cp.time_domain;
    installation.definition_version=cp.definition_version;installation.time_domain_version=cp.time_domain_version;
    installation.profile=cp.profile;installation.relations=cp.relations.Get()->options;
    installation.rules={{11,std::move(old)}};
    Require(WorldRuntime::CreateFromCheckpoint(cp,installation,&s.owner)==ErrorCode::SUCCESS &&
        s.owner->ExportCheckpoint()==cp && s.owner->GetDispatchPolicy().value==WorldActionDispatchPolicy::DEFAULT_MATCH,
        "正式冷工厂从相同完整source建立带copy计数的真实旧安装");
    auto& next=std::get<WorldMigrationNewRuleSelection>(s.inputs.defaults.front().selection).definition;
    InstrumentRule(&next,copies);
    for (auto& registration:s.inputs.registrations)
        std::visit([copies](auto& executor){
            const auto original=executor;
            executor.execute=[original,witness=CallableCopyWitness(copies)](auto&&... args){
                (void)witness;
                return original.execute(std::forward<decltype(args)>(args)...);
            };
        },registration.executor);
}
enum class Case {Applied,Stale,Empty};
const char* Name(Case value) noexcept {
    switch (value) {
        case Case::Applied:return "applied";
        case Case::Stale:return "stale_source";
        case Case::Empty:return "invalid_prepared";
    }
    return "invalid_case";
}
void Run(Case value,std::size_t point) {
    ex2::Scenario s(ex2::golden::samples[0]);
    u64 copies=0;
    Instrument(s,&copies);
    copies=0;
    WorldPreparedMigration prepared,empty;
    Require(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&prepared)==ErrorCode::SUCCESS &&
        prepared.HasValue(),"真实Plan2成功准备采用凭证");
    Require(copies>0 && s.calls.global==1 && s.calls.old_rule==4 && s.calls.new_rule==0,
        "无故障准备实际复制计数器并执行完整三场景旧规则");
    const ex2::SavedPrepared old_prepared(prepared);
    const ex2::SavedSource old_source(s.source);
    if (value==Case::Stale) {
        auto stale_rule=ex2::Rule(2,&s.calls);
        InstrumentRule(&stale_rule,&copies);
        Require(s.owner->RegisterRuleSet(99,stale_rule)==ErrorCode::SUCCESS,
            "正式安装改变source代数建立带copy计数的真实陈旧采用");
    }
    const auto owner=s.owner->CaptureAdoptionBoundary();
    const auto dispatch=s.owner->GetDispatchPolicy();
    const auto calls_before=s.calls;
    copies=0;
    bool threw=false;
    WorldMigrationAdoptionReceipt receipt;
    Arm(point);
    try {receipt=WorldMigrationExecution::Adopt(*s.owner,value==Case::Empty ? empty : prepared);}
    catch (...) {threw=true;}
    armed=false;
    const auto allocations=calls;
    const auto fault=injected;
    Require(!threw && allocations==0 && !fault,"真实Adopt从入口到静态回执零分配，无注入或异常");
    Require(copies==0 && SameCalls(s.calls,calls_before),"真实Adopt不复制callable或调用任何规则与宿主");
    Require(old_prepared.Matches(prepared) && old_source.Matches(s.source),
        "采用保护完整Prepared和借用源全部视图地址及内容");
    const auto after=s.owner->CaptureAdoptionBoundary();
    if (value==Case::Applied) {
        Require(receipt.Applied() && receipt.state==WorldMigrationAdoptionState::APPLIED && receipt.error_code==ErrorCode::SUCCESS &&
            after.owner==owner.owner && after.binding_generation==owner.binding_generation+1 && after.checkpoint==s.target &&
            s.owner->GetDispatchPolicy()==s.plan.declaration_evolution->target_dispatch,
            "零分配采用实际共同交付完整目标、dispatch及generation恰加一");
        const auto before_repeat=after;
        copies=0;
        Arm(point);
        try {receipt=WorldMigrationExecution::Adopt(*s.owner,prepared);}
        catch (...) {threw=true;}
        armed=false;
        Require(!threw && calls==0 && !injected && copies==0 && SameCalls(s.calls,calls_before) &&
            receipt.state==WorldMigrationAdoptionState::STALE_SOURCE && receipt.error_code==ErrorCode::ERR_WORLD_STALE_REVISION &&
            s.owner->MatchesAdoptionBoundary(before_repeat) && old_prepared.Matches(prepared),
            "成功后重复采用仍零分配零copy零call且不重复交付");
    } else {
        Require(!receipt.Applied() && receipt.state==(value==Case::Stale ? WorldMigrationAdoptionState::STALE_SOURCE :
            WorldMigrationAdoptionState::INVALID_PREPARED) && receipt.error_code==(value==Case::Stale ?
            ErrorCode::ERR_WORLD_STALE_REVISION : ErrorCode::ERR_WORLD_MIGRATION_INVALID) &&
            s.owner->MatchesAdoptionBoundary(owner) && s.owner->GetDispatchPolicy()==dispatch,
            "零分配拒绝静态回执准确且完整正式owner/安装代数保持");
        Require(!empty.HasValue() && !empty.Source() && !empty.TargetCheckpoint() && empty.PlanBytes().empty(),
            "拒绝保持完整空凭证");
    }
}

namespace rich=worldloom::tests::migration_execution_schema2_strong;
namespace exact=worldloom::tests::migration_execution_schema2_strong_exact;
namespace fixture=worldloom::tests::migration;
namespace execution=worldloom::tests::migration_execution;

bool SameView(const std::optional<WorldRuleDefinitionView>& a,const std::optional<WorldRuleDefinitionView>& b) {
    if (a.has_value()!=b.has_value()) return false;
    return !a || (a->source==b->source && a->composition==b->composition &&
        a->budget.max_reaction_rounds==b->budget.max_reaction_rounds &&
        a->budget.max_derived_events==b->budget.max_derived_events &&
        a->companion_count==b->companion_count && a->reaction_count==b->reaction_count);
}
struct SavedCapture {
    const WorldCheckpoint* address;
    std::optional<WorldCheckpoint> checkpoint;
    std::optional<WorldRuntimeDispatchPolicy> dispatch;
    u64 defaults,entries;
    std::array<std::optional<WorldRuleDefinitionView>,6> views;
    explicit SavedCapture(const WorldMigrationCapture& captured):address(captured.Checkpoint()),
        checkpoint(address ? std::optional<WorldCheckpoint>(*address) : std::nullopt),
        dispatch(captured.DispatchPolicy()),defaults(captured.DefaultRuleCount()),entries(captured.RuleEntryCount()),
        views{captured.DefaultRule(11),captured.DefaultRule(12),captured.DefaultRule(99),
            captured.FindRule(11,{"ex2-rich-rule",1,701}),captured.FindRule(11,{"ex2-rich-rule",2,702}),
            captured.FindRule(12,{"probe-relation",1,203})} {}
    bool Matches(const WorldMigrationCapture& captured) const {
        const SavedCapture after(captured);
        return address==after.address && checkpoint==after.checkpoint && dispatch==after.dispatch &&
            defaults==after.defaults && entries==after.entries &&
            std::equal(views.begin(),views.end(),after.views.begin(),SameView);
    }
};
void Capture(const WorldRuntime& runtime,WorldMigrationCapture& captured) {
    Require(runtime.CaptureMigrationBoundary(&captured)==ErrorCode::SUCCESS && captured.HasValue(),
        "正式入口捕获完整非空候选和真实共享安装");
}
std::unique_ptr<WorldRuntime> Clone(const WorldRuntime& runtime,const WorldCheckpoint& checkpoint) {
    std::unique_ptr<WorldRuntime> output;
    Require(runtime.CloneForCheckpoint(checkpoint,&output)==ErrorCode::SUCCESS && output &&
        output->ExportCheckpoint()==checkpoint,"正式Clone恢复完整独立候选");
    return output;
}
void SharedIdentity(const WorldMigrationCapture& a,const WorldMigrationCapture& b) {
    Require(a.DefaultRuleCount()==b.DefaultRuleCount() && a.RuleEntryCount()==b.RuleEntryCount(),
        "独立控制的默认及完整目录数量相同");
    for (const auto id:{RuleId{11},RuleId{12}})
        Require(SameView(a.DefaultRule(id),b.DefaultRule(id)),"独立控制保留同一默认EntryRef和完整元信息");
    for (const auto& key:std::array{RuleImplementationSource{"ex2-rich-rule",1,701},
        RuleImplementationSource{"ex2-rich-rule",2,702}})
        Require(SameView(a.FindRule(11,key),b.FindRule(11,key)),"独立控制保留同一历史EntryRef和完整元信息");
}
void Guard(WorldRuntime& candidate,const WorldMigrationCapture& expected,bool matched,u64& copies,u64& executions) {
    const auto before=candidate.CaptureAdoptionBoundary();
    const auto limits=candidate.GetCatalogLimits();
    WorldMigrationCapture installation;
    Capture(candidate,installation);
    const SavedCapture saved_expected(expected),saved_installation(installation);
    for (const bool continual:{false,true}) {
        persistent=continual;mode=continual ? "persistent" : "single";
        for (const auto point:{kMeasure,kMeasure,std::size_t{0}}) {
            copies=0;
            const auto calls_before=executions;
            bool actual=!matched,threw=false;
            Arm(point);
            try {actual=WorldMigrationExecution::MatchesCandidateBoundary(candidate,expected);}
            catch (...) {threw=true;}
            armed=false;
            Require(!threw && actual==matched && calls==0 && !injected,
                "同一生产候选守卫实际执行正向或失配且零分配");
            Require(copies==0 && executions==calls_before,"候选守卫零callable复制和执行");
            Require(candidate.MatchesAdoptionBoundary(before) && candidate.GetCatalogLimits()==limits &&
                candidate.GetDispatchPolicy()==installation.DispatchPolicy() && candidate.MatchesMigrationBoundary(installation) &&
                saved_expected.Matches(expected) && saved_installation.Matches(installation),
                "只读守卫保护完整候选、代数、安装及封闭捕获的全部已知视图");
        }
        std::printf("guard_group=%s mode=%s matched=%u measured_points=0 fault_points=0 status=passed\n",
            stage,mode,static_cast<unsigned>(matched));
    }
}
template<class Scenario> void RichGuardControls(Scenario& s,bool source_exact) {
    u64 copies=0,executions=0;
    const auto& source=*s.source.Checkpoint();
    if (source_exact) {
        auto installation=TargetInstall(source,s.rules);
        for (auto& [id,rule]:installation.installation.rules) {(void)id;InstrumentRule(&rule,&copies,&executions);}
        for (auto& row:installation.historical) InstrumentRule(&row.definition,&copies,&executions);
        Require(WorldRuntime::CreateFromCheckpointWithCatalog(source,installation,&s.owner)==ErrorCode::SUCCESS,
            "EXACT真实目录冷工厂安装全部计数规则");
    } else {
        auto installation=SourceInstall(source,s.rules);
        for (auto& [id,rule]:installation.rules) {(void)id;InstrumentRule(&rule,&copies,&executions);}
        Require(WorldRuntime::CreateFromCheckpoint(source,installation,&s.owner)==ErrorCode::SUCCESS,
            "DEFAULT真实冷工厂安装全部计数规则");
        auto& rule=std::get<WorldMigrationNewRuleSelection>(s.inputs.defaults.front().selection).definition;
        InstrumentRule(&rule,&copies,&executions);
    }
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&prepared)==ErrorCode::SUCCESS &&
        copies>0 && executions>0,"真实丰富Plan2准备执行并复制非空主、伴随及反应规则");
    const ex2::SavedPrepared saved_prepared(prepared);
    Require(WorldMigrationExecution::Adopt(*s.owner,prepared).Applied() && s.owner->ExportCheckpoint()==s.target,
        "实际Adopt交付完整丰富目标");
    const auto saved_owner=s.owner->CaptureAdoptionBoundary();
    auto reference=Clone(*s.owner,s.target);
    WorldMigrationCapture expected;
    Capture(*reference,expected);
    Require(!s.target.entities.empty() && !s.target.actions.empty() && !s.target.active_actions.empty() &&
        !s.target.receipts.empty() && !s.target.events.empty() && s.target.relations.IsPresent() &&
        !s.target.relations.Get()->facts.empty() && s.target.branch.IsPresent(),
        "控制包含实体、完整行动阶段、活动、缓存、事件、关系和出生链");
    auto candidate=Clone(*reference,s.target);
    WorldMigrationCapture actual;
    Capture(*candidate,actual);
    SharedIdentity(expected,actual);
    Require(!candidate->MatchesMigrationBoundary(expected),"共享安装独立候选的authority仍不同");
    stage="shared-positive";Guard(*candidate,expected,true,copies,executions);
    WorldMigrationCapture empty;
    stage="empty-capture";Guard(*candidate,empty,false,copies,executions);

    const auto old_generation=candidate->CaptureAdoptionBoundary().binding_generation;
    const auto state=s.target.active_actions.at(1).state;
    const auto advanced=candidate->AdvanceLongAction(1,state==ActionState::RUNNING ? ActionState::WAITING :
        ActionState::RUNNING,std::nullopt,0);
    Require(advanced.Succeeded() && candidate->ExportCheckpoint()!=s.target &&
        candidate->CaptureAdoptionBoundary().binding_generation==old_generation,
        "正式旧活动实际改变完整状态且不推进安装代数");
    stage="action-state";Guard(*candidate,expected,false,copies,executions);
    candidate=Clone(*reference,s.target);
    Require(candidate->AdvanceTime(s.target.time+1)==ErrorCode::SUCCESS &&
        candidate->ExportCheckpoint()!=s.target && candidate->CaptureAdoptionBoundary().binding_generation==old_generation,
        "正式时间推进实际改变边界且不推进安装代数");
    stage="world-time";Guard(*candidate,expected,false,copies,executions);
    candidate=Clone(*reference,s.target);
    Require(candidate->RestoreCheckpoint(s.target)==ErrorCode::SUCCESS && candidate->ExportCheckpoint()==s.target &&
        candidate->CaptureAdoptionBoundary().binding_generation==old_generation+1,
        "正式同状态Restore只推进实际代数");
    WorldMigrationCapture restored;
    Capture(*candidate,restored);SharedIdentity(expected,restored);
    Require(candidate->GetCatalogLimits()==reference->GetCatalogLimits() && candidate->GetDispatchPolicy()==reference->GetDispatchPolicy(),
        "Restore代数独立控制保持三项额度和完整dispatch");
    stage="generation-only";Guard(*candidate,expected,false,copies,executions);

    auto published=Clone(*reference,s.target);
    Require(published->AdvanceTime(s.target.time+1)==ErrorCode::SUCCESS,
        "正式时间发布产生字段及游标控制的真实完整参考边界");
    const auto future=published->ExportCheckpoint();
    WorldMigrationCapture future_expected;
    Capture(*published,future_expected);
    for (unsigned field=0;field<5;++field) {
        WorldCheckpoint changed(future);
        if (field==0) changed.entities.at({41}).fields.at(2)=PropertyValue(rich::Value(changed,2)+1);
        else if (field==1) ++changed.next_identity;
        else if (field==2) ++changed.next_action_id;
        else if (field==3) ++changed.next_event_id;
        else ++changed.relations.Get()->next_relation_id;
        candidate=Clone(*reference,changed);
        WorldMigrationCapture control;
        Capture(*candidate,control);SharedIdentity(future_expected,control);
        Require(candidate->CaptureAdoptionBoundary().binding_generation==old_generation &&
            candidate->GetCatalogLimits()==reference->GetCatalogLimits() && candidate->GetDispatchPolicy()==reference->GetDispatchPolicy(),
            "正式Clone的当前字段或单一游标控制保持代数、安装和dispatch");
        const char* names[]={"current-field","entity-cursor","action-cursor","event-cursor","relation-cursor"};
        stage=names[field];Guard(*candidate,future_expected,false,copies,executions);
    }
    auto independent=TargetInstall(s.target,s.rules);
    independent.limits=*reference->GetCatalogLimits();
    for (auto& [id,rule]:independent.installation.rules) {(void)id;InstrumentRule(&rule,&copies,&executions);}
    for (auto& row:independent.historical) InstrumentRule(&row.definition,&copies,&executions);
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(s.target,independent,&candidate)==ErrorCode::SUCCESS,
        "相同完整来源文本经真实冷工厂生成独立EntryRef");
    WorldMigrationCapture replacement;
    Capture(*candidate,replacement);
    Require(candidate->ExportCheckpoint()==s.target && candidate->CaptureAdoptionBoundary().binding_generation==old_generation &&
        candidate->GetCatalogLimits()==reference->GetCatalogLimits() && replacement.DispatchPolicy()==expected.DispatchPolicy() &&
        *replacement.DefaultRule(11)->source==*expected.DefaultRule(11)->source &&
        replacement.DefaultRule(11)->source!=expected.DefaultRule(11)->source &&
        *replacement.FindRule(11,{"ex2-rich-rule",1,701})->source==*expected.FindRule(11,{"ex2-rich-rule",1,701})->source &&
        replacement.FindRule(11,{"ex2-rich-rule",1,701})->source!=expected.FindRule(11,{"ex2-rich-rule",1,701})->source,
        "完整CP、代数、额度及dispatch相同，同文本默认和历史定义身份均不同");
    stage="independent-entry-identity";Guard(*candidate,expected,false,copies,executions);
    auto added=New(s.rules);added.source={"guard-added",1,9901};
    InstrumentRule(&added,&copies,&executions);
    candidate=Clone(*reference,s.target);
    Require(candidate->RegisterRuleSet(99,added)==ErrorCode::SUCCESS && candidate->ExportCheckpoint()==s.target &&
        candidate->CaptureAdoptionBoundary().binding_generation==old_generation+1,"正式规则安装保持状态并改变真实绑定");
    stage="formal-rule-installation";Guard(*candidate,expected,false,copies,executions);
    Require(saved_prepared.Matches(prepared) && s.owner->MatchesAdoptionBoundary(saved_owner) &&
        reference->MatchesMigrationBoundary(expected),"全部控制保护真实Prepared、已交付owner及原封闭捕获");
    std::printf("rich_guard_sample=%.*s source_dispatch=%s status=passed\n",static_cast<int>(s.sample.name.size()),
        s.sample.name.data(),source_exact ? "EXACT_ACTION" : "DEFAULT_MATCH");
}
void NoopMigration(WorldRuntime& owner,const WorldMigrationSource& source,const WorldMigrationExecutionOptions& options) {
    WorldMigrationPlanDocument plan;
    fixture::Plan(source,*source.Checkpoint(),&plan);
    std::vector<u8> bytes;
    Require(WorldMigrationPlanCodec::Encode(plan,&bytes)==ErrorCode::SUCCESS,"同状态完整Plan1规范编码");
    auto inputs=execution::Inputs(plan);
    inputs.historical.clear();
    inputs.defaults={{11,WorldMigrationCapturedRuleSelection{{"ex2-rich-rule",1,701}}},
        {12,WorldMigrationCapturedRuleSelection{{"probe-relation",1,203}}}};
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(owner,source,bytes,inputs,&prepared,nullptr,options)==ErrorCode::SUCCESS &&
        WorldMigrationExecution::Adopt(owner,prepared).Applied(),"正式同状态迁移交付所选目录额度并保留共享定义");
}
void CapacityControls() {
    rich::Scenario s(rich::samples[0]);
    u64 copies=0,executions=0;
    auto installation=rich::SourceInstall(*s.source.Checkpoint(),s.rules);
    for (auto& [id,rule]:installation.rules) {(void)id;InstrumentRule(&rule,&copies,&executions);}
    Require(WorldRuntime::CreateFromCheckpoint(*s.source.Checkpoint(),installation,&s.owner)==ErrorCode::SUCCESS,
        "额度控制从真实非空DEFAULT来源建立共享安装");
    WorldMigrationExecutionOptions base;
    base.max_rule_entries=100;base.max_rule_callbacks=100;base.max_rule_source_bytes=4096;
    NoopMigration(*s.owner,s.source,base);
    auto reference=Clone(*s.owner,*s.source.Checkpoint());
    WorldMigrationCapture expected;
    Capture(*reference,expected);
    Require(reference->GetCatalogLimits()==std::optional<WorldRuntimeCatalogLimits>{{100,100,4096}},
        "正式首次迁移交付三项确切共同额度");
    stage="catalog-default-positive";Guard(*reference,expected,true,copies,executions);
    for (unsigned field=0;field<3;++field) {
        auto owner=Clone(*reference,*s.source.Checkpoint());
        auto selected=base;
        if (field==0) --selected.max_rule_entries;
        else if (field==1) --selected.max_rule_callbacks;
        else --selected.max_rule_source_bytes;
        NoopMigration(*owner,s.source,selected);
        auto candidate=Clone(*owner,*s.source.Checkpoint());
        WorldMigrationCapture control;
        Capture(*candidate,control);SharedIdentity(expected,control);
        const WorldRuntimeCatalogLimits wanted{selected.max_rule_entries,selected.max_rule_callbacks,selected.max_rule_source_bytes};
        Require(candidate->ExportCheckpoint()==*expected.Checkpoint() && candidate->GetCatalogLimits()==wanted &&
            candidate->GetDispatchPolicy()==reference->GetDispatchPolicy() &&
            candidate->CaptureAdoptionBoundary().binding_generation==reference->CaptureAdoptionBoundary().binding_generation,
            "单项额度独立控制保持完整CP、共享安装、dispatch和固定代数");
        const char* names[]={"catalog-entry-limit","catalog-callback-limit","catalog-source-byte-limit"};
        stage=names[field];Guard(*candidate,expected,false,copies,executions);
    }
    WorldPreparedMigration dispatch_prepared;
    Require(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&dispatch_prepared,nullptr,base)==
        ErrorCode::SUCCESS && WorldMigrationExecution::Adopt(*s.owner,dispatch_prepared).Applied(),
        "正式Plan2将相同非空来源共同升级为EXACT目标");
    auto target=Clone(*s.owner,s.target);
    WorldMigrationCapture target_expected;
    Capture(*target,target_expected);
    Require(target->CaptureAdoptionBoundary().binding_generation==reference->CaptureAdoptionBoundary().binding_generation &&
        target->GetDispatchPolicy().value==WorldActionDispatchPolicy::EXACT_ACTION &&
        reference->GetDispatchPolicy().value==WorldActionDispatchPolicy::DEFAULT_MATCH &&
        *target_expected.Checkpoint()!=*expected.Checkpoint(),"真实分派失配控制保持相同代数，完整目标差异另行核对");
    stage="dispatch-and-target";Guard(*reference,target_expected,false,copies,executions);
}
void GrowthControls() {
    stage="ordinary-generation-boundary";
    const auto maximum=std::numeric_limits<u64>::max();
    Require(detail::NextWorldMigrationBindingGeneration(0)==std::optional<u64>{1} &&
        detail::NextWorldMigrationBindingGeneration(maximum-1)==std::optional<u64>{maximum} &&
        !detail::NextWorldMigrationBindingGeneration(maximum),"共享普通u64增长判定覆盖零、max-1和max且拒绝回绕");
    std::printf("ordinary_growth values=0,max-1,max runtime_generation_written=0 status=passed\n");
}
}
int main() {
    for (const auto value:{Case::Applied,Case::Stale,Case::Empty}) {
        stage=Name(value);
        for (const bool continual:{false,true}) {
            persistent=continual;mode=continual ? "persistent" : "single";
            Run(value,kMeasure);Run(value,kMeasure);Run(value,0);
            std::printf("adoption_group=%s mode=%s measured_points=0 fault_points=0 status=passed\n",stage,mode);
        }
    }
    std::printf("schema2_adoption_allocation groups=6 checks=%zu status=passed\n",checks);
    for (const auto& sample:rich::samples) if (!sample.removed) {
        rich::Scenario scenario(sample);RichGuardControls(scenario,false);
    }
    for (const auto& sample:exact::samples) if (!sample.removed) {
        exact::Scenario scenario(sample);RichGuardControls(scenario,true);
    }
    CapacityControls();GrowthControls();
    std::printf("schema2_shared_adoption_guards rich_samples=12 capacity_controls=3 checks=%zu status=passed\n",checks);
    return 0;
}
