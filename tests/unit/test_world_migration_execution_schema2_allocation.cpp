#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"

#include <algorithm>
#include <array>
#include <charconv>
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
#include <type_traits>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0, result_copy_remaining = 0;
thread_local bool evaluator_body = false, first_fault_caught_by_evaluate_rule = false;
std::size_t evaluation_copy_points = 0;
const char* stage = "initial";
const char* mode = "single";
std::size_t offset = 0, checks = 0;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Observe() {
    if (!armed) return;
    ++calls;
    const bool caught_region = evaluator_body || result_copy_remaining != 0;
    if (!evaluator_body && result_copy_remaining != 0) --result_copy_remaining;
    if (remaining == 0) {
        if (!injected) first_fault_caught_by_evaluate_rule = caught_region;
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
void Arm(std::size_t point) noexcept {
    remaining = point; calls = 0; injected = false; result_copy_remaining = 0;
    evaluator_body = false; first_fault_caught_by_evaluate_rule = false; armed = true;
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
namespace fixed=worldloom::tests::ex2_nonempty_fixed;
void Require(bool value,const char* reason) {
    ++checks;
    if (!value) {
        armed=false;
        std::fprintf(stderr,"FAIL stage=%s mode=%s offset=%zu injected=%d calls=%zu reason=%s\n",
            stage,mode,offset,injected,calls,reason);
        std::exit(1);
    }
}
struct EvaluatorRegion {
    const bool previous=evaluator_body;
    const int exceptions=std::uncaught_exceptions();
    EvaluatorRegion() noexcept {evaluator_body=true;result_copy_remaining=0;}
    ~EvaluatorRegion() {
        evaluator_body=previous;
        result_copy_remaining=std::uncaught_exceptions()==exceptions ? evaluation_copy_points : 0;
    }
};
void WrapEvaluator(RuleDefinition* definition) {
    const auto original=definition->evaluator;
    definition->evaluator=[original](const ActionSnapshot& view){
        const EvaluatorRegion region;
        return original(view);
    };
}
ActionEvaluation CopyModel() {
    ActionEvaluation result;
    result.state=ActionState::RUNNING;result.reason=std::string("r\0\xff",3);
    result.mutations={{{41},1,MutationOp::ADD,PropertyValue(i64{1})}};
    RelationFactSpec fact;
    fact.type={100,1};fact.endpoints={{2,{41}}};fact.attributes={{8,PropertyValue(i64{1})}};fact.begin=-17;
    result.relation_effects={{RelationEffectKind::CREATE,{},fact}};
    return result;
}
std::size_t MeasureResultCopy() {
    const auto model=CopyModel();
    Arm(kMeasure);
    const ActionEvaluation copy(model);
    armed=false;
    const auto points=calls;
    Require(!injected && points!=0 && copy.reason==model.reason && copy.mutations==model.mutations &&
        copy.relation_effects==model.relation_effects && copy.mutations.data()!=model.mutations.data() &&
        copy.relation_effects.data()!=model.relation_effects.data(),"独立完整非空ActionEvaluation真实深复制实测");
    return points;
}
void InstallPhaseRules(ex2::Scenario& s) {
    const auto& cp=*s.source.Checkpoint();
    auto old_rule=ex2::Rule(1,&s.calls),new_rule=ex2::Rule(2,&s.calls);
    WrapEvaluator(&old_rule);WrapEvaluator(&new_rule);
    WorldRuntimeCatalogInstallation installation;
    installation.installation.address=cp.address;installation.installation.time_domain=cp.time_domain;
    installation.installation.definition_version=cp.definition_version;
    installation.installation.time_domain_version=cp.time_domain_version;
    installation.installation.profile=cp.profile;installation.installation.relations=cp.relations.Get()->options;
    installation.dispatch=s.plan.declaration_evolution->source_dispatch;
    installation.installation.rules={{11,installation.dispatch.value==WorldActionDispatchPolicy::DEFAULT_MATCH ? old_rule : new_rule},
        {12,ex2::SeedRule()}};
    if (installation.dispatch.value==WorldActionDispatchPolicy::DEFAULT_MATCH) {
        Require(WorldRuntime::CreateFromCheckpoint(cp,installation.installation,&s.owner)==ErrorCode::SUCCESS,
            "正式DEFAULT冷安装建立实际规则故障阶段");
        std::get<WorldMigrationNewRuleSelection>(s.inputs.defaults.front().selection).definition=new_rule;
    } else {
        installation.historical={{11,old_rule}};
        Require(WorldRuntime::CreateFromCheckpointWithCatalog(cp,installation,&s.owner)==ErrorCode::SUCCESS,
            "正式EXACT冷目录建立实际旧规则故障阶段");
    }
    Require(s.owner->ExportCheckpoint()==cp && s.owner->GetDispatchPolicy()==installation.dispatch,
        "阶段记录不改变完整source或实际安装政策");
}
bool DefinitionMetadataEqual(const RuleDefinition& a,const RuleDefinition& b) {
    const auto same=[](const auto& x,const auto& y){return bool(x)==bool(y) && x.target_type()==y.target_type();};
    return a.source==b.source && a.composition==b.composition && a.budget.max_reaction_rounds==b.budget.max_reaction_rounds &&
        a.budget.max_derived_events==b.budget.max_derived_events && same(a.evaluator,b.evaluator) &&
        std::equal(a.companions.begin(),a.companions.end(),b.companions.begin(),b.companions.end(),same) &&
        std::equal(a.reactions.begin(),a.reactions.end(),b.reactions.begin(),b.reactions.end(),same);
}
WorldMigrationExecutionUse Use(const WorldMigrationExecutor& executor) {
    Require(!executor.valueless_by_exception(),"输入执行器类型保持");
    if (std::holds_alternative<WorldMigrationGlobalExecutor>(executor)) return WorldMigrationExecutionUse::GLOBAL;
    if (std::holds_alternative<WorldMigrationFieldExecutor>(executor)) return WorldMigrationExecutionUse::FIELD;
    if (std::holds_alternative<WorldMigrationInverseExecutor>(executor)) return WorldMigrationExecutionUse::INVERSE;
    if (std::holds_alternative<WorldMigrationQueryExecutor>(executor)) return WorldMigrationExecutionUse::QUERY;
    if (std::holds_alternative<WorldMigrationRecoveryExecutor>(executor)) return WorldMigrationExecutionUse::RECOVERY;
    Require(std::holds_alternative<WorldMigrationTypedQueryExecutor>(executor),"输入明确typed用途");
    return WorldMigrationExecutionUse::TYPED_QUERY;
}
bool InputsEqual(const WorldMigrationExecutionInputs& a,const WorldMigrationExecutionInputs& b) {
    return std::equal(a.registrations.begin(),a.registrations.end(),b.registrations.begin(),b.registrations.end(),[](const auto& x,const auto& y){
        if (x.reference!=y.reference || x.specification!=y.specification || Use(x.executor)!=Use(y.executor)) return false;
        return std::visit([&](const auto& actual){const auto& expected=std::get<std::decay_t<decltype(actual)>>(y.executor);
            return bool(actual.execute)==bool(expected.execute) && actual.execute.target_type()==expected.execute.target_type();},x.executor);
    }) && std::equal(a.decisions.begin(),a.decisions.end(),b.decisions.begin(),b.decisions.end(),[](const auto& x,const auto& y){
        return x.reference==y.reference && x.document==y.document;
    }) && std::equal(a.defaults.begin(),a.defaults.end(),b.defaults.begin(),b.defaults.end(),[](const auto& x,const auto& y){
        if (x.rule_id!=y.rule_id || x.selection.index()!=y.selection.index()) return false;
        if (const auto* actual=std::get_if<WorldMigrationCapturedRuleSelection>(&x.selection))
            return actual->source==std::get<WorldMigrationCapturedRuleSelection>(y.selection).source;
        return DefinitionMetadataEqual(std::get<WorldMigrationNewRuleSelection>(x.selection).definition,
            std::get<WorldMigrationNewRuleSelection>(y.selection).definition);
    }) && std::equal(a.historical.begin(),a.historical.end(),b.historical.begin(),b.historical.end(),[](const auto& x,const auto& y){
        return x.rule_id==y.rule_id && DefinitionMetadataEqual(x.definition,y.definition);
    });
}
enum class Outcome {Success,TypedMismatch,Reentry};
struct Case {const char* name;unsigned sample;bool alias,diagnostic;Outcome outcome;};
const Case cases[]{
    {"default_owned",0,false,false,Outcome::Success},{"default_owned_diagnostic",0,false,true,Outcome::Success},
    {"default_alias",0,true,false,Outcome::Success},{"default_alias_diagnostic",0,true,true,Outcome::Success},
    {"exact_owned",1,false,false,Outcome::Success},{"exact_owned_diagnostic",1,false,true,Outcome::Success},
    {"exact_alias",1,true,false,Outcome::Success},{"exact_alias_diagnostic",1,true,true,Outcome::Success},
    {"default_late_typed",0,false,false,Outcome::TypedMismatch},{"default_late_typed_diagnostic",0,false,true,Outcome::TypedMismatch},
    {"exact_late_typed",1,false,false,Outcome::TypedMismatch},{"exact_late_typed_diagnostic",1,false,true,Outcome::TypedMismatch},
    {"default_reentry",0,false,false,Outcome::Reentry},{"default_reentry_diagnostic",0,false,true,Outcome::Reentry}
};
ErrorCode Expected(const Case& test) noexcept {
    if (test.outcome==Outcome::TypedMismatch) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
    if (test.outcome==Outcome::Reentry) return ErrorCode::ERR_WORLD_STALE_REVISION;
    return ErrorCode::SUCCESS;
}
void Change(const Case& test,ex2::Scenario& s,bool* changed) {
    if (test.outcome==Outcome::TypedMismatch) {
        const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& item){
            const auto* probe=std::get_if<WorldMigrationActiveExpectation>(&item.subject);
            return probe && probe->expected.scenario==WorldMigrationProbeScenario::CANCEL;
        });
        Require(query!=s.plan.queries.end(),"最后CANCEL typed错配前置");
        auto item=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& r){return r.reference==query->reference;});
        Require(item!=s.inputs.registrations.end(),"最后CANCEL实际typed执行器存在");
        const auto original=std::get<WorldMigrationTypedQueryExecutor>(item->executor);
        item->executor=WorldMigrationTypedQueryExecutor{[original](const WorldCheckpoint& a,const WorldCheckpoint& b,
            const WorldMigrationQuery& query,std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
            const auto code=original.execute(a,b,query,out,error);
            if (code==ErrorCode::SUCCESS && *out)
                std::get<WorldMigrationActiveProbeResult>((*out)->value).steps.front().receipt.reason.push_back('x');
            return code;
        }};
    }
    if (test.outcome==Outcome::Reentry) {
        const auto original=std::get<WorldMigrationGlobalExecutor>(s.inputs.registrations.front().executor);
        s.inputs.registrations.front().executor=WorldMigrationGlobalExecutor{[original,&s,changed](const WorldCheckpoint& before,
            const WorldMigrationPlanDocument& plan,std::optional<WorldCheckpoint>* out,std::string* error){
            const auto code=s.owner->RegisterRuleSet(99,ex2::Rule(2,&s.calls));
            if (code!=ErrorCode::SUCCESS) return code;
            *changed=true;
            return original.execute(before,plan,out,error);
        }};
    }
}
struct SavedRuleView {
    std::optional<WorldRuleDefinitionView> view;
    std::optional<RuleImplementationSource> source;
    SavedRuleView() = default;
    explicit SavedRuleView(const std::optional<WorldRuleDefinitionView>& value) : view(value) {
        Require(!view || view->source,"捕获的规则视图有实际const来源");
        if (view) source=*view->source;
    }
    bool Matches(const std::optional<WorldRuleDefinitionView>& current) const noexcept {
        if (bool(view)!=bool(current)) return false;
        if (!view) return true;
        return current->source==view->source && current->source && *current->source==*source &&
            current->composition==view->composition &&
            current->budget.max_reaction_rounds==view->budget.max_reaction_rounds &&
            current->budget.max_derived_events==view->budget.max_derived_events &&
            current->companion_count==view->companion_count && current->reaction_count==view->reaction_count;
    }
};
struct SavedInstallation {
    WorldMigrationCapture captured;
    WorldRuntimeDispatchPolicy dispatch;
    std::optional<WorldRuntimeCatalogLimits> limits;
    std::array<SavedRuleView,2> defaults;
    std::array<SavedRuleView,3> entries;
    const std::array<RuleId,3> ids{{11,11,12}};
    const std::array<RuleImplementationSource,3> sources{{{"r",1,201},{"r",2,202},{"probe-relation",1,203}}};
    explicit SavedInstallation(WorldRuntime& owner) {
        Require(owner.CaptureMigrationBoundary(&captured)==ErrorCode::SUCCESS && captured.HasValue(),
            "正式捕获完整source安装及不可变定义寿命");
        dispatch=owner.GetDispatchPolicy();limits=owner.GetCatalogLimits();
        Require(captured.DispatchPolicy()==dispatch && captured.DefaultRuleCount()==2 &&
            captured.RuleEntryCount()==(dispatch.value==WorldActionDispatchPolicy::DEFAULT_MATCH ? 2u : 3u),
            "已知selector全集与完整default和历史条目数一致");
        defaults[0]=SavedRuleView(captured.DefaultRule(11));defaults[1]=SavedRuleView(captured.DefaultRule(12));
        for (std::size_t i=0;i<entries.size();++i) entries[i]=SavedRuleView(captured.FindRule(ids[i],sources[i]));
        Require(defaults[0].view && defaults[1].view && entries[0].view && entries[2].view &&
            bool(entries[1].view)==(dispatch.value==WorldActionDispatchPolicy::EXACT_ACTION) &&
            !captured.DefaultRule(99) && !captured.FindRule(99,sources[1]) && !owner.HasRule(99),
            "两个default及全部旧新历史selector确切存在且无99");
    }
    bool Matches(WorldRuntime& owner,const WorldMigrationCapture& current,bool added99) const {
        if (!current.HasValue() || !current.Checkpoint() || *current.Checkpoint()!=*captured.Checkpoint() ||
            current.DispatchPolicy()!=dispatch || owner.GetDispatchPolicy()!=dispatch || owner.GetCatalogLimits()!=limits ||
            current.DefaultRuleCount()!=captured.DefaultRuleCount()+(added99 ? 1u : 0u) ||
            current.RuleEntryCount()!=captured.RuleEntryCount()+(added99 ? 1u : 0u)) return false;
        if (!defaults[0].Matches(current.DefaultRule(11)) || !defaults[1].Matches(current.DefaultRule(12))) return false;
        for (std::size_t i=0;i<entries.size();++i)
            if (!entries[i].Matches(current.FindRule(ids[i],sources[i]))) return false;
        const auto new_default=current.DefaultRule(99),new_entry=current.FindRule(99,sources[1]);
        if (!added99) return !new_default && !new_entry;
        if (!new_default || !new_entry || !new_default->source || new_default->source!=new_entry->source ||
            *new_default->source!=sources[1] || new_default->composition!=RuleCompositionPolicy::STRICT ||
            new_default->budget.max_reaction_rounds!=32 || new_default->budget.max_derived_events!=256 ||
            new_default->companion_count!=0 || new_default->reaction_count!=0) return false;
        for (const auto& old:entries) if (old.view && old.view->source==new_default->source) return false;
        return SavedRuleView(new_default).Matches(new_entry);
    }
};
bool DiagnosticPropagationAllowed(bool fault,bool sustained,bool requested,
    const std::string* passed,const std::string* independent_local) noexcept {
    return fault && sustained && requested && independent_local && passed==independent_local;
}
void GuardControls() {
    std::size_t controls=0;
    for (unsigned sample=0;sample<2;++sample) {
        ex2::Scenario s(fixed::samples[sample]);InstallPhaseRules(s);
        const SavedInstallation saved(*s.owner);
        WorldMigrationCapture current;
        Require(s.owner->CaptureMigrationBoundary(&current)==ErrorCode::SUCCESS,"控制捕获完整安装");
        Require(saved.Matches(*s.owner,current,false),"未改变完整安装控制通过");++controls;
        Require(s.owner->RegisterRuleSet(99,ex2::Rule(2,&s.calls))==ErrorCode::SUCCESS,"真实99授权新增控制");
        Require(s.owner->CaptureMigrationBoundary(&current)==ErrorCode::SUCCESS &&
            saved.Matches(*s.owner,current,true) && !saved.Matches(*s.owner,current,false),
            "99只新增一条且全部原default及历史身份保持");++controls;
    }
    for (unsigned sample=0;sample<2;++sample) {
        ex2::Scenario s(fixed::samples[sample]);InstallPhaseRules(s);
        const SavedInstallation saved(*s.owner);
        Require(s.owner->RegisterRuleSet(100,ex2::Rule(2,&s.calls))==ErrorCode::SUCCESS,"真实非99新增控制");
        WorldMigrationCapture current;
        Require(s.owner->CaptureMigrationBoundary(&current)==ErrorCode::SUCCESS &&
            !saved.Matches(*s.owner,current,false) && !saved.Matches(*s.owner,current,true),
            "非99新增不能伪装为授权99变化");++controls;
    }
    for (unsigned change=0;change<3;++change) {
        ex2::Scenario s(fixed::samples[0]);InstallPhaseRules(s);
        const SavedInstallation saved(*s.owner);
        ErrorCode code;
        if (change==0) code=s.owner->RegisterRuleSet(12,ex2::SeedRule());
        else if (change==1) code=s.owner->AddRuleCompanion(12,ex2::SeedRule().evaluator);
        else code=s.owner->AddRuleReaction(12,ex2::SeedRule().evaluator);
        Require(code==ErrorCode::SUCCESS,"真实非活动原default替换或组合变化控制");
        WorldMigrationCapture current;
        Require(s.owner->CaptureMigrationBoundary(&current)==ErrorCode::SUCCESS &&
            *current.Checkpoint()==*saved.captured.Checkpoint() &&
            current.DefaultRuleCount()==saved.captured.DefaultRuleCount() &&
            current.RuleEntryCount()==saved.captured.RuleEntryCount() &&
            !saved.defaults[1].Matches(current.DefaultRule(12)) && !saved.Matches(*s.owner,current,false),
            "完整CP及条目数量不变仍拒绝原定义身份或组合元信息变化");++controls;
    }
    {
        ex2::Scenario s(fixed::samples[1]);InstallPhaseRules(s);
        const SavedInstallation saved(*s.owner);
        Require(s.owner->RegisterRuleSet(12,ex2::SeedRule())==ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "EXACT已封闭selector重复注册真实拒绝");
        WorldMigrationCapture current;
        Require(s.owner->CaptureMigrationBoundary(&current)==ErrorCode::SUCCESS && saved.Matches(*s.owner,current,false),
            "拒绝的EXACT修改保持全部原定义身份和完整安装");++controls;
    }
    std::string independent,other;
    Require(DiagnosticPropagationAllowed(true,true,true,&independent,&independent) &&
        !DiagnosticPropagationAllowed(false,true,true,&independent,&independent) &&
        !DiagnosticPropagationAllowed(true,false,true,&independent,&independent) &&
        !DiagnosticPropagationAllowed(true,true,false,nullptr,&independent) &&
        !DiagnosticPropagationAllowed(true,true,true,&other,&independent),
        "传播只允许真实持续故障及实际传入的独立本地诊断");++controls;
    std::printf("schema2_prepare_allocation_guard_controls controls=%zu checks=%zu status=passed\n",controls,checks);
}
struct RunResult {std::size_t points;bool fault,threw,runtime_invalid;};
RunResult Run(const Case& test,std::size_t point) {
    ex2::Scenario s(fixed::samples[test.sample]);
    InstallPhaseRules(s);
    WorldPreparedMigration output;
    Require(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&output)==ErrorCode::SUCCESS && output.HasValue(),
        "真实非空Plan2旧Prepared前置");
    const ex2::SavedPrepared previous(output);
    bool changed=false;
    Change(test,s,&changed);
    const ex2::SavedSource source(s.source);
    const auto source_cp=*s.source.Checkpoint(),target=s.target;
    const auto owner=s.owner->CaptureAdoptionBoundary();
    const SavedInstallation installation(*s.owner);
    const auto plan=s.plan;
    const auto decision=s.decision;
    const auto plan_bytes=s.plan_bytes,decision_bytes=s.decision_bytes;
    const auto inputs=s.inputs;
    std::string diagnostic;
    std::string* const diagnostic_argument=test.diagnostic ? &diagnostic : nullptr;
    ErrorCode code=ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    bool threw=false;
    Arm(point);
    try {code=WorldMigrationExecution::Prepare(*s.owner,test.alias ? *output.Source() : s.source,
        test.alias ? output.PlanBytes() : std::span<const u8>(s.plan_bytes),s.inputs,&output,diagnostic_argument);}
    catch (const std::bad_alloc&) {threw=true;}
    catch (...) {armed=false;Require(false,"只允许独立诊断bad_alloc传播");}
    armed=false;
    const auto points=calls;
    const auto fault=injected;
    const auto caught=first_fault_caught_by_evaluate_rule;
    Require(source.Matches(s.source) && s.plan==plan && s.decision==decision && s.plan_bytes==plan_bytes &&
        s.decision_bytes==decision_bytes && s.target==target && InputsEqual(s.inputs,inputs),"全部借用输入、原字节、安装元信息及来源保持");
    const auto after=s.owner->CaptureAdoptionBoundary();
    WorldMigrationCapture after_installation;
    Require(s.owner->CaptureMigrationBoundary(&after_installation)==ErrorCode::SUCCESS &&
        installation.Matches(*s.owner,after_installation,changed) &&
        s.owner->MatchesMigrationBoundary(installation.captured)==!changed,
        "故障保护完整dispatch、目录额度、default与历史const来源身份及元信息");
    Require(after.owner==owner.owner && after.checkpoint==owner.checkpoint &&
        after.binding_generation==owner.binding_generation+(changed ? 1u : 0u) &&
        s.owner->MatchesAdoptionBoundary(owner)==!changed && s.owner->HasRule(99)==changed,
        "只保留实际成功的授权owner重入，不回滚或引入其他正式变化");
    if (!fault) Require(!threw && code==Expected(test),"无故障控制保留确切正常或真实拒绝分类");
    else if (threw) Require(DiagnosticPropagationAllowed(fault,persistent,test.diagnostic,diagnostic_argument,&diagnostic),
        "仅真实持续分配失败且传入独立本地诊断允许bad_alloc传播");
    else Require(code==ErrorCode::ERR_WORLD_ALLOCATION_FAILED ||
        (code==ErrorCode::ERR_WORLD_ACTION_INVALID && caught),"分配故障只接受迁移ALLOCATION或first fault实际EvaluateRule捕获的ACTION_INVALID");
    if (threw || code!=ErrorCode::SUCCESS) Require(previous.Matches(output),"失败保护完整非空旧Prepared全部视图地址及typed结果");
    else {
        Require(!fault && *output.SourceCheckpoint()==source_cp && *output.TargetCheckpoint()==target &&
            ex2::EqualBytes(output.PlanBytes(),plan_bytes) && ex2::EqualBytes(output.Link()->PlanBytes(),plan_bytes) &&
            output.Report()->source_restored && output.Report()->target_restored && output.Report()->typed_queries.size()>0 &&
            ex2::EqualBytes(output.TargetSegment()->CheckpointBytes(),fixed::samples[test.sample].target),
            "成功交付完整独占两端、typed报告及独立固定目标原字节");
    }
    return {points,fault,threw,code==ErrorCode::ERR_WORLD_ACTION_INVALID};
}
}
int main(int argc,char** argv) {
    const auto first=MeasureResultCopy(),second=MeasureResultCopy();
    Require(first==second,"双独立结果深复制实测点数稳定");evaluation_copy_points=first;
    bool measure_only=false,guard_controls=false;
    std::string_view filter,selected_mode;
    std::optional<std::string_view> selected_case;
    std::optional<std::size_t> selected_point;
    for (int i=1;i<argc;++i) {
        const std::string_view arg(argv[i]);
        if (arg=="--measure") measure_only=true;
        else if (arg=="--guard-controls") guard_controls=true;
        else if (arg.starts_with("--filter=")) filter=arg.substr(9);
        else if (arg.starts_with("--case=")) selected_case=arg.substr(7);
        else if (arg.starts_with("--mode=")) selected_mode=arg.substr(7);
        else if (arg.starts_with("--point=")) {
            std::size_t point;const auto raw=arg.substr(8);
            const auto result=std::from_chars(raw.data(),raw.data()+raw.size(),point);
            if (result.ec!=std::errc{} || result.ptr!=raw.data()+raw.size()) return 2;
            selected_point=point;
        } else return 2;
    }
    if (!selected_mode.empty() && selected_mode!="single" && selected_mode!="persistent") return 2;
    if (guard_controls) {
        if (measure_only || !filter.empty() || selected_case || !selected_mode.empty() || selected_point) return 2;
        GuardControls();return 0;
    }
    std::size_t groups=0,total_points=0,total_faults=0,total_thrown=0,total_runtime_invalid=0;
    for (const auto& test:cases) {
        if (selected_case && *selected_case!=test.name) continue;
        if (!filter.empty() && std::string_view(test.name).find(filter)==std::string_view::npos) continue;
        stage=test.name;
        for (const char* choice:{"single","persistent"}) {
            if (!selected_mode.empty() && selected_mode!=choice) continue;
            mode=choice;persistent=choice[0]=='p';
            const auto a=Run(test,kMeasure),b=Run(test,kMeasure);
            Require(a.points==b.points && a.points!=0,"双无故障完整Prepare实测分配点稳定且非零");
            std::size_t faults=0,thrown=0,runtime_invalid=0;
            if (!measure_only) {
                if (selected_point && *selected_point>a.points) return 2;
                const auto begin=selected_point.value_or(0),end=selected_point.value_or(a.points);
                for (offset=begin;offset<=end;++offset) {
                    const auto actual=Run(test,offset);
                    Require(actual.fault==(offset<a.points),"每个实测点真实注入，末尾哨兵不注入");
                    faults+=actual.fault;thrown+=actual.threw;runtime_invalid+=actual.runtime_invalid;
                }
                if (!selected_point && persistent && test.diagnostic) Require(thrown!=0,"持续诊断分配失败实际传播bad_alloc");
            }
            ++groups;total_points+=a.points;total_faults+=faults;total_thrown+=thrown;total_runtime_invalid+=runtime_invalid;
            std::printf("prepare_allocation_group=%s mode=%s points=%zu fault_points=%zu propagated=%zu runtime_invalid=%zu status=%s\n",
                stage,mode,a.points,faults,thrown,runtime_invalid,measure_only ? "measured" : "passed");
            std::fflush(stdout);
        }
    }
    if (groups==0) return 2;
    std::printf("schema2_prepare_allocation groups=%zu evaluation_copy_points=%zu measured_points=%zu fault_points=%zu propagated=%zu runtime_invalid=%zu checks=%zu status=%s\n",
        groups,evaluation_copy_points,total_points,total_faults,total_thrown,total_runtime_invalid,checks,measure_only ? "measured" : "passed");
    return 0;
}
