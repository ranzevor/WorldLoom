#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace ex2 = worldloom::tests::migration_execution_schema2;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
u64 checks = 0, failures = 0;
const char* stage = "initial";
void Check(bool ok, const char* message) {
    ++checks;
    if (!ok) {++failures; std::fprintf(stderr,"FAIL stage=%s reason=%s\n",stage,message);}
}
void Result(ErrorCode actual,ErrorCode expected,const char* message) {
    ++checks;
    if (actual!=expected) {
        ++failures;
        std::fprintf(stderr,"FAIL stage=%s expected=%u actual=%u reason=%s\n",stage,
            static_cast<unsigned>(expected),static_cast<unsigned>(actual),message);
    }
}
static_assert(std::variant_size_v<WorldMigrationExecutor> == 6);
static_assert(std::is_same_v<std::variant_alternative_t<0,WorldMigrationExecutor>,WorldMigrationGlobalExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<1,WorldMigrationExecutor>,WorldMigrationFieldExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<2,WorldMigrationExecutor>,WorldMigrationInverseExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<3,WorldMigrationExecutor>,WorldMigrationQueryExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<4,WorldMigrationExecutor>,WorldMigrationRecoveryExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<5,WorldMigrationExecutor>,WorldMigrationTypedQueryExecutor>);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::TYPED_QUERY)==6);
static_assert(!std::is_copy_constructible_v<WorldPreparedMigration>);

void API() {
    stage="EX2-T01-api";
    WorldMigrationExecutionOptions options{{},4096,8ull*1024*1024,4096,16384,4ull*1024*1024,100000};
    Check(options.max_typed_result_bytes==16ull*1024*1024,"旧聚合实参保留，新typed字节额度采用默认值");
    WorldMigrationTypedQueryValue value;
    Check(value.state==WorldMigrationQueryState::UNKNOWN && std::holds_alternative<std::monostate>(value.value),
        "typed默认未知和空payload不是成功结果");
    value={WorldMigrationQueryState::PRESERVED,WorldMigrationPreservedMarker{}};
    Check(std::holds_alternative<WorldMigrationPreservedMarker>(value.value),"无数据marker作为闭合payload可拥有复制");
    const WorldMigrationTypedQueryValue copied(value);
    Check(copied==value,"typed拥有型值可完整复制比较");
    WorldMigrationExecutedTypedQuery row{{},WorldMigrationQueryRun::PREPARED,value};
    WorldMigrationExecutionReport report;
    report.typed_queries.push_back(row);
    Check(report.typed_queries.front().result==value,"报告末尾typed结果可实际保存");
}

void FillOldPrepared(WorldPreparedMigration* output) {
    auto owner=fixture::Source(true,true);
    WorldMigrationSource source;
    fixture::Capture(owner->ExportCheckpoint(),&source,true,3,true);
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    std::vector<u8> bytes;
    execution::Plan(source,&target,&plan,&bytes);
    auto inputs=execution::Inputs(plan);
    execution::AddDecision(*source.Checkpoint(),target,&plan,&inputs,&bytes);
    fixture::Must(WorldMigrationExecution::Prepare(*owner,source,bytes,inputs,output)==ErrorCode::SUCCESS);
    fixture::Must(output->HasValue() && !output->SourceCheckpoint()->entities.empty() &&
        !output->SourceCheckpoint()->relations.Get()->facts.empty() && !output->SourceCheckpoint()->receipts.empty() &&
        !output->SourceCheckpoint()->active_actions.empty() && !output->Report()->decisions.empty());
}

void QueryReport(const ex2::Scenario& s,const WorldMigrationExecutionReport& report) {
    Check(report.source_restored && report.target_restored,"源与目标独立恢复都完成");
    Check(report.replayed_source_requests==s.source.Checkpoint()->receipts.size() &&
        report.replayed_target_requests==s.target.receipts.size(),"两端旧cache逐条重放而未评估新请求");
    Check(report.reservation_actions_checked==s.source.Checkpoint()->active_actions.size(),"真实活动完整预约被核验");
    u64 typed_rounds=0, legacy_rounds=0, probes=0;
    for (const auto& query:s.plan.queries) {
        const auto kind=std::holds_alternative<WorldMigrationFieldExpectation>(query.subject) ? 1u :
            std::holds_alternative<WorldMigrationPreservedState>(query.subject) ? 2u :
            std::holds_alternative<WorldMigrationDeclarationExpectation>(query.subject) ? 3u :
            std::holds_alternative<WorldMigrationLimitsExpectation>(query.subject) ? 4u :
            std::holds_alternative<WorldMigrationDeclarationPreservedState>(query.subject) ? 5u : 6u;
        if (kind==1) legacy_rounds+=2;
        else if (kind==2) legacy_rounds+=3;
        else typed_rounds+=kind==5 ? 3 : kind==6 ? 1 : 2;
        if (const auto* probe=std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
            ++probes;
            const auto found=std::find_if(report.typed_queries.begin(),report.typed_queries.end(),[&](const auto& row){
                return row.reference==query.reference && row.run==WorldMigrationQueryRun::TARGET_RESTORED;
            });
            Check(found!=report.typed_queries.end(),"每个q6恰在目标恢复轮交付");
            if (found!=report.typed_queries.end()) Check(found->result.state==WorldMigrationQueryState::VALUE &&
                std::holds_alternative<WorldMigrationActiveProbeResult>(found->result.value) &&
                std::get<WorldMigrationActiveProbeResult>(found->result.value)==probe->expected,
                "完整实际q6回执及after原字节绑定等于独立固定期望");
        }
    }
    Check(probes==3 && report.typed_queries.size()==typed_rounds && report.queries.size()==legacy_rounds,
        "已声明查询按所需轮次交付，q6不提前运行");
    for (const auto& row:report.typed_queries) {
        const auto found=std::find_if(report.specifications.begin(),report.specifications.end(),[&](const auto& spec){
            return spec.reference==row.reference && spec.use==WorldMigrationExecutionUse::TYPED_QUERY;
        });
        Check(found!=report.specifications.end(),"typed用途6实际规范原字节已封存");
    }
}

template<class Sample>
void PrepareSuccess(const Sample& sample) {
    stage="EX2-T06-complete-input-prepare";
    ex2::Scenario s(sample);
    WorldPreparedMigration prepared;
    FillOldPrepared(&prepared);
    ex2::SavedPrepared old(prepared);
    ex2::SavedSource original(s.source);
    WorldMigrationCapture captured;
    fixture::Must(s.owner->CaptureMigrationBoundary(&captured)==ErrorCode::SUCCESS);
    const auto boundary=s.owner->CaptureAdoptionBoundary();
    Check(!s.source.Checkpoint()->entities.empty() && !s.source.Checkpoint()->relations.Get()->options.types.empty() &&
        !s.source.Checkpoint()->actions.empty() && !s.source.Checkpoint()->receipts.empty() &&
        !s.source.Checkpoint()->active_actions.at(1).reservations.empty(),"固定合法源有字段、完整声明、历史、cache与真实预约活动");
    if constexpr (requires {sample.after;}) {
        Check(s.source.Checkpoint()->relations.Get()->facts.size()==1 && s.target.relations.Get()->facts.size()==1 &&
            s.source.Checkpoint()->receipts.size()==2 && s.source.Checkpoint()->actions.size()==2,
            "完整源与目标首边界保留真实CREATE关系、两行动及两cache前缀");
    }
    std::string diagnostic;
    const auto code=WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&prepared,&diagnostic);
    Result(code,ErrorCode::SUCCESS,"完整Plan2/WMD2与所需真实执行输入须进入成功Prepare");
    Check(s.owner->MatchesMigrationBoundary(captured) && s.owner->MatchesAdoptionBoundary(boundary),
        "准备未采用，完整owner及安装代数保持");
    Check(original.Matches(s.source),"借用源完整描述、WLC及地址保持");
    if (code!=ErrorCode::SUCCESS) {
        Check(old.Matches(prepared),"失败保持非空旧Prepared所有视图、地址、内容及typed报告");
        std::fprintf(stderr,"prepare_diagnostic=%s sample=%.*s\n",diagnostic.c_str(),
            static_cast<int>(sample.name.size()),sample.name.data());
        return;
    }
    Check(prepared.HasValue() && *prepared.SourceCheckpoint()==*s.source.Checkpoint() &&
        *prepared.TargetCheckpoint()==s.target,"成功结果拥有完整两端且目标首帧未推进");
    Check(ex2::EqualBytes(prepared.PlanBytes(),s.plan_bytes) && ex2::EqualBytes(prepared.Link()->PlanBytes(),s.plan_bytes),
        "完整指定Plan原块同时保存在Prepared及WLM2关联");
    Check(s.calls.old_rule==4 && s.calls.new_rule==0,"三独立q6场景真实执行四次旧规则，新默认不误入探测");
    QueryReport(s,*prepared.Report());
    const auto adopted=WorldMigrationExecution::Adopt(*s.owner,prepared);
    Result(adopted.error_code,ErrorCode::SUCCESS,"Plan2真实共同采用成功");
    Check(adopted.Applied() && s.owner->ExportCheckpoint()==s.target &&
        s.owner->GetDispatchPolicy()==s.plan.declaration_evolution->target_dispatch,"采用同时交付完整CP、Options及确切target分派");
    const auto after=s.owner->CaptureAdoptionBoundary();
    Check(after.owner==boundary.owner && after.binding_generation==boundary.binding_generation+1,
        "采用保持owner且代数恰增一次");
    const auto repeated=WorldMigrationExecution::Adopt(*s.owner,prepared);
    Check(repeated.state==WorldMigrationAdoptionState::STALE_SOURCE &&
        repeated.error_code==ErrorCode::ERR_WORLD_STALE_REVISION && s.owner->MatchesAdoptionBoundary(after),
        "重复采用陈旧且不重新发布或改状态");
    const auto continued=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& q){
        const auto* probe=std::get_if<WorldMigrationActiveExpectation>(&q.subject);
        return probe && probe->expected.scenario==WorldMigrationProbeScenario::CONTINUE;
    });
    fixture::Must(continued!=s.plan.queries.end());
    const auto& expected=std::get<WorldMigrationActiveExpectation>(continued->subject).expected.steps.front();
    const auto old_receipt=s.owner->AdvanceLongAction(1,expected.requested_state,expected.requested_time,0);
    Result(old_receipt.error_code,ErrorCode::SUCCESS,"采用后真实KEEP旧v1继续成功");
    Check(old_receipt==expected.receipt,"采用后旧v1完整回执等于固定独立期望");
    const auto active_after=s.owner->ExportCheckpoint();
    std::vector<u8> active_bytes;
    fixture::Must(WorldCheckpointCodec::Encode(active_after,&active_bytes)==ErrorCode::SUCCESS);
    Check(active_bytes.size()==expected.after_checkpoint_bytes && SHA256::Hash(active_bytes)==expected.after_checkpoint_sha256,
        "采用后旧v1完整after原字节及SHA匹配独立期望");
    if constexpr (requires {sample.after;}) {
        WorldCheckpoint independent_after;
        fixture::Must(WorldCheckpointCodec::Decode(sample.after[0],&independent_after)==ErrorCode::SUCCESS);
        Check(active_after==independent_after && ex2::EqualBytes(active_bytes,sample.after[0]),
            "采用后非空关系完整after与独立固定WLC逐字节相等");
    }
    ActionRequest next;
    next.address=s.owner->GetAddress();next.actor=next.target={41};next.rule_id=11;
    const auto new_receipt=s.owner->StartLongAction(next);
    Result(new_receipt.error_code,ErrorCode::SUCCESS,"采用后新v2默认独立启动成功");
    const auto new_after=s.owner->ExportCheckpoint();
    Check(new_receipt.rule_source==RuleImplementationSource{"r",2,202} && s.calls.new_rule==1 &&
        new_after.entities.at({41}).fields.at(1)==PropertyValue(i64{16}) &&
        new_after.active_actions.at(1).rule_source==RuleImplementationSource{"r",1,201},
        "新默认v2实际加10，原KEEP活动仍保持确切v1来源");

}

void RefreshPlan(ex2::Scenario& s) {
    fixture::Must(WorldMigrationPlanCodec::Encode(s.plan,&s.plan_bytes)==ErrorCode::SUCCESS);
    s.inputs.registrations.clear();
    s.inputs.decisions.clear();
    s.BindExecutors();
}
void RefreshDecision(ex2::Scenario& s) {
    fixture::Must(WorldMigrationDecisionCodec::ComputePlanScope(s.plan,&s.decision.plan_scope_sha256)==ErrorCode::SUCCESS);
    fixture::Must(WorldMigrationDecisionCodec::Encode(s.decision,&s.decision_bytes)==ErrorCode::SUCCESS);
    s.plan.manual_items.front().decision->spec_sha256=SHA256::Hash(s.decision_bytes);
    RefreshPlan(s);
}
void Reject(ex2::Scenario& s,ErrorCode expected,const char* why) {
    WorldPreparedMigration p;
    FillOldPrepared(&p);
    ex2::SavedPrepared previous(p);
    ex2::SavedSource input(s.source);
    WorldMigrationCapture boundary;
    fixture::Must(s.owner->CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
    const auto raw_plan=s.plan_bytes;
    const auto raw_decision=s.decision_bytes;
    const auto plan=s.plan;
    const auto cp=*s.source.Checkpoint();
    const auto target=s.target;
    const auto code=WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p);
    Result(code,expected,why);
    Check(previous.Matches(p),"拒绝保护非空旧Prepared的所有内容和借用地址");
    Check(input.Matches(s.source) && s.plan_bytes==raw_plan && s.decision_bytes==raw_decision &&
        s.plan==plan && *s.source.Checkpoint()==cp && s.target==target,"失败不改完整来源、原计划和决定原字节");
    Check(s.owner->MatchesMigrationBoundary(boundary),"失败保持完整正式owner和实际安装");
}
template<class Mutation>
void BadTyped(unsigned subject_kind,Mutation mutation,ErrorCode expected,const char* why) {
    ex2::Scenario s(ex2::golden::samples[0]);
    const auto selected=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[&](const auto& q){
        if (subject_kind==3) return std::holds_alternative<WorldMigrationDeclarationExpectation>(q.subject) &&
            std::get<WorldMigrationDeclarationExpectation>(q.subject).expected.has_value();
        if (subject_kind==4) return std::holds_alternative<WorldMigrationLimitsExpectation>(q.subject);
        if (subject_kind==5) return std::holds_alternative<WorldMigrationDeclarationPreservedState>(q.subject);
        return std::holds_alternative<WorldMigrationActiveExpectation>(q.subject);
    });
    fixture::Must(selected!=s.plan.queries.end());
    auto registered=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& r){
        return r.reference==selected->reference && std::holds_alternative<WorldMigrationTypedQueryExecutor>(r.executor);
    });
    fixture::Must(registered!=s.inputs.registrations.end());
    const auto original=std::get<WorldMigrationTypedQueryExecutor>(registered->executor);
    registered->executor=WorldMigrationTypedQueryExecutor{[original,mutation](const WorldCheckpoint& a,const WorldCheckpoint& b,
        const WorldMigrationQuery& q,std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
        const auto code=original.execute(a,b,q,out,error);
        if (code==ErrorCode::SUCCESS && *out) mutation(*out);
        return code;
    }};
    Reject(s,expected,why);
}
void TypedRejections() {
    stage="EX2-T03-typed-actual-rejections";
    BadTyped(3,[](auto& out){out.reset();},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q3宿主SUCCESS但optional缺值拒绝");
    BadTyped(3,[](auto& out){out->state=WorldMigrationQueryState::UNKNOWN;},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q3实际未知state不能满足VALUE");
    BadTyped(3,[](auto& out){out->value=std::monostate{};},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q3成功VALUE必须有完整声明");
    BadTyped(3,[](auto& out){std::get<RelationTypeDefinition>(out->value).meaning+="错误含义";},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q3完整声明必须与实际CP和计划同时相同");
    BadTyped(4,[](auto& out){std::get<RelationLimits>(out->value).schema_version=2;},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q4完整业务Limits.schema2按安装不符拒绝");
    BadTyped(4,[](auto& out){out->value=WorldMigrationPreservedMarker{};},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q4错payload类型拒绝");
    BadTyped(5,[](auto& out){out->state=WorldMigrationQueryState::VALUE;},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q5必须PRESERVED及闭合marker");
    BadTyped(5,[](auto& out){out->value=std::monostate{};},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q5空payload不是marker");
    BadTyped(6,[](auto& out){std::get<WorldMigrationActiveProbeResult>(out->value).probe_schema=2;},ErrorCode::ERR_WORLD_MIGRATION_VERSION,"q6显式未知probe版本按版本错误拒绝");
    BadTyped(6,[](auto& out){std::get<WorldMigrationActiveProbeResult>(out->value).steps.front().receipt.reason+="错误回执";},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q6完整回执理由原字节必须匹配");
    BadTyped(6,[](auto& out){std::get<WorldMigrationActiveProbeResult>(out->value).steps.front().after_checkpoint_sha256.bytes.front()^=1;},ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"q6完整after绑定不能仅匹配部分回执");
}
void AbsentDeclarationAndLegacyOptions() {
    stage="EX2-T03-absent-complete-key";
    for (unsigned control=0;control<3;++control) {
        ex2::Scenario s(ex2::golden::samples[0]);
        const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& q){
            const auto* declaration=std::get_if<WorldMigrationDeclarationExpectation>(&q.subject);
            return declaration && declaration->boundary==WorldMigrationQueryBoundary::SOURCE_CAPTURE && !declaration->expected;
        });
        fixture::Must(query!=s.plan.queries.end());
        const auto reference=query->reference;
        const auto key=std::get<WorldMigrationDeclarationExpectation>(query->subject).type;
        const auto& types=s.source.Checkpoint()->relations.Get()->options.types;
        const auto old=std::find_if(types.begin(),types.end(),[&](const auto& row){return row.first.type_id==key.type_id;});
        Check(!types.contains(key) && old!=types.end() && old->first.version!=key.version,
            "absent完整键缺失，同稳定类型的旧版本真实存在");
        fixture::Must(old!=types.end());
        if (control!=0) {
            const auto registered=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& row){
                return row.reference==reference && std::holds_alternative<WorldMigrationTypedQueryExecutor>(row.executor);
            });
            fixture::Must(registered!=s.inputs.registrations.end());
            const auto original=std::get<WorldMigrationTypedQueryExecutor>(registered->executor);
            registered->executor=WorldMigrationTypedQueryExecutor{[original,control,wrong=old->second](
                const WorldCheckpoint& a,const WorldCheckpoint& b,const WorldMigrationQuery& q,
                std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
                const auto code=original.execute(a,b,q,out,error);
                if (code==ErrorCode::SUCCESS && *out) {
                    if (control==1) {(*out)->state=WorldMigrationQueryState::VALUE;(*out)->value=wrong;}
                    else (*out)->value=WorldMigrationPreservedMarker{};
                }
                return code;
            }};
            Reject(s,ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
                control==1 ? "同类型旧版本VALUE不能代替完整键ABSENT" : "ABSENT必须monostate而不能使用marker");
        } else {
            WorldPreparedMigration prepared;
            Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&prepared),ErrorCode::SUCCESS,
                "完整声明键真实缺失的两轮typed查询成功");
            fixture::Must(prepared.HasValue());
            unsigned rows=0;
            for (const auto& row:prepared.Report()->typed_queries) if (row.reference==reference) {
                ++rows;
                Check((row.run==WorldMigrationQueryRun::PREPARED || row.run==WorldMigrationQueryRun::SOURCE_RESTORED) &&
                    row.result.state==WorldMigrationQueryState::ABSENT && std::holds_alternative<std::monostate>(row.result.value),
                    "完整source及独立恢复source都返回确切ABSENT闭合值");
            }
            Check(rows==2,"absent完整键恰执行两个适用轮次");
        }
    }
    stage="EX2-T03-q2-options-evolution";
    ex2::Scenario s(ex2::golden::samples[0]);
    fixture::Must(s.plan.declaration_evolution->source_options!=s.plan.declaration_evolution->target_options);
    s.plan.queries.push_back({fixture::Ref("zz-legacy-options-preserved"),WorldMigrationPreservedState{}});
    std::sort(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& a,const auto& b){return migration_detail::KeyLess(a.reference.key,b.reference.key);});
    std::vector<u8> encoded{8,7,6};
    const auto saved_bytes=encoded;
    Result(WorldMigrationPlanCodec::Encode(s.plan,&encoded),ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "保留q5的声明演化计划追加q2仍按完整Options相等政策拒绝");
    Check(encoded==saved_bytes,"非法q2编码保护已有非空输出");
    std::vector<u8> payload;
    const WorldMigrationCodecOptions options;
    migration_detail::Writer writer(options,&payload);
    fixture::Must(migration_detail::Plan(writer,s.plan));
    WorldPreparedMigration prepared;FillOldPrepared(&prepared);const ex2::SavedPrepared previous(prepared);
    const ex2::SavedSource source(s.source);
    WorldMigrationCapture boundary;fixture::Must(s.owner->CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
    Result(WorldMigrationExecution::Prepare(*s.owner,s.source,payload,s.inputs,&prepared),ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "完整布局合法的q2演化Plan原块到达实际Prepare并按计划语义拒绝");
    Check(previous.Matches(prepared) && source.Matches(s.source) && s.owner->MatchesMigrationBoundary(boundary),
        "q2拒绝保护完整非空Prepared、原档及实际安装");
    Check(s.calls.global==0 && s.calls.recovery==0 && s.calls.legacy_query==0 && s.calls.typed_query==0,
        "非法q2在调用宿主前拒绝，不能以q5含义替代");
}
void DecisionRejections() {
    stage="EX2-T16-distinct-decision-errors";
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        s.plan.manual_items.front().decision.reset();
        fixture::Must(WorldMigrationPlanCodec::Encode(s.plan,&s.plan_bytes)==ErrorCode::SUCCESS);
        const auto converter=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& r){
            return r.reference==s.plan.converter && std::holds_alternative<WorldMigrationGlobalExecutor>(r.executor);
        });
        fixture::Must(converter!=s.inputs.registrations.end());
        const auto captured=*s.source.Checkpoint(), target=s.target;
        const auto plan=s.plan;
        converter->executor=WorldMigrationGlobalExecutor{[captured,target,plan](const WorldCheckpoint& actual,
            const WorldMigrationPlanDocument& document,std::optional<WorldCheckpoint>* out,std::string*){
            if (actual!=captured || document!=plan) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            out->emplace(target);return ErrorCode::SUCCESS;
        }};
        s.inputs.decisions.clear();
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_DECISION_UNRESOLVED,"缺manual item.decision按未解决拒绝");
    }
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        s.inputs.decisions.clear();
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND,"缺实际决定文档按执行引用缺失拒绝");
    }
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        s.decision.outcome=WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN;
        RefreshDecision(s);
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_INVALID,"合法REJECT固定计划按适用无效拒绝");
    }
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        std::get<WorldMigrationDecisionSourceField>(s.decision.conditions.front()).expected=PropertyValue(i64{13});
        RefreshDecision(s);
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"决定实际条件不符保留CheckBinding具体错误");
    }
}

struct CopyWitness {
    u64* copies;
    explicit CopyWitness(u64* value):copies(value) {}
    CopyWitness(const CopyWitness& other):copies(other.copies) {++*copies;}
};
void SourceInstallationBeforeCallbacks() {
    stage="EX2-T04-source-installation-before-copies";
    for (const bool dispatch : {false,true}) {
        ex2::Scenario s(ex2::golden::samples[0]);
        if (dispatch) s.plan.declaration_evolution->source_dispatch.value=WorldActionDispatchPolicy::EXACT_ACTION;
        else ++s.plan.declaration_evolution->source_options.limits.max_facts;
        RefreshDecision(s);
        u64 copies=0;
        auto& executor=std::get<WorldMigrationGlobalExecutor>(s.inputs.registrations.front().executor);
        const auto original=executor;
        executor.execute=[original,witness=CopyWitness(&copies)](const WorldCheckpoint& cp,
            const WorldMigrationPlanDocument& plan,std::optional<WorldCheckpoint>* output,std::string* error){
            (void)witness;return original.execute(cp,plan,output,error);
        };
        copies=0;
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
            dispatch ? "source实际dispatch不符须在输入复制与宿主前拒绝" : "完整source Options不符须在输入复制与宿主前拒绝");
        Check(copies==0 && s.calls.global==0 && s.calls.recovery==0 && s.calls.legacy_query==0 && s.calls.typed_query==0,
            "实际source安装错配不复制callable且不调用任何宿主");
    }
}
void RetryAndReentry() {
    stage="EX2-T14-failed-input-immediate-retry";
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& q){
            return std::holds_alternative<WorldMigrationLimitsExpectation>(q.subject);
        });
        fixture::Must(query!=s.plan.queries.end());
        auto registered=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& r){
            return r.reference==query->reference && std::holds_alternative<WorldMigrationTypedQueryExecutor>(r.executor);
        });
        fixture::Must(registered!=s.inputs.registrations.end());
        const auto original=std::get<WorldMigrationTypedQueryExecutor>(registered->executor);
        registered->executor=WorldMigrationTypedQueryExecutor{[original](const WorldCheckpoint& a,const WorldCheckpoint& b,
            const WorldMigrationQuery& q,std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
            const auto code=original.execute(a,b,q,out,error);
            if (code==ErrorCode::SUCCESS && *out) std::get<RelationLimits>((*out)->value).schema_version=2;
            return code;
        }};
        WorldPreparedMigration p;FillOldPrepared(&p);
        ex2::SavedPrepared previous(p);
        WorldMigrationCapture boundary;fixture::Must(s.owner->CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"实际typed错误后旧输出完整保留");
        Check(previous.Matches(p) && s.owner->MatchesMigrationBoundary(boundary),"重试前非空旧输出与正式owner保持");
        registered->executor=original;
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),ErrorCode::SUCCESS,
            "同对象修正结果立即重试，不继承前次额度或半成品");
        Check(p.HasValue() && *p.TargetCheckpoint()==s.target && s.owner->MatchesMigrationBoundary(boundary),
            "重试交付完整未推进候选且未采用正式owner");
    }
    stage="EX2-T15-authorized-owner-reentry";
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        WorldPreparedMigration p;FillOldPrepared(&p);ex2::SavedPrepared previous(p);
        WorldMigrationCapture original_capture,reentered_capture;
        fixture::Must(s.owner->CaptureMigrationBoundary(&original_capture)==ErrorCode::SUCCESS);
        const auto before=s.owner->CaptureAdoptionBoundary();
        const auto original=std::get<WorldMigrationGlobalExecutor>(s.inputs.registrations.front().executor);
        bool changed=false;
        s.inputs.registrations.front().executor=WorldMigrationGlobalExecutor{[&s,&changed,&reentered_capture,original](
            const WorldCheckpoint& cp,const WorldMigrationPlanDocument& plan,std::optional<WorldCheckpoint>* out,std::string* error){
            const auto code=s.owner->RegisterRuleSet(99,ex2::Rule(2,&s.calls));
            if (code!=ErrorCode::SUCCESS) return code;
            const auto capture=s.owner->CaptureMigrationBoundary(&reentered_capture,error);
            if (capture!=ErrorCode::SUCCESS) return capture;
            changed=true;
            return original.execute(cp,plan,out,error);
        }};
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),
            ErrorCode::ERR_WORLD_STALE_REVISION,"合法正式重入改安装在Prepare末核返回陈旧");
        const auto after=s.owner->CaptureAdoptionBoundary();
        Check(changed && after.checkpoint==before.checkpoint && after.binding_generation==before.binding_generation+1 &&
            !s.owner->MatchesMigrationBoundary(original_capture) && s.owner->MatchesMigrationBoundary(reentered_capture),
            "合法重入新安装保持而不回滚为原捕获");
        Check(previous.Matches(p),"陈旧准备仍保护完整非空旧Prepared");
    }
}

void ResultBudget(ex2::Scenario& s,const WorldMigrationExecutionOptions& options,bool success,const char* why) {
    WorldPreparedMigration p;FillOldPrepared(&p);ex2::SavedPrepared previous(p);
    WorldMigrationCapture boundary;fixture::Must(s.owner->CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
    ex2::SavedSource source(s.source);
    const auto code=WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p,nullptr,options);
    Result(code,success ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,why);
    Check(s.owner->MatchesMigrationBoundary(boundary) && source.Matches(s.source),"共同结果额度不改变正式owner或借用输入");
    if (code!=ErrorCode::SUCCESS) Check(previous.Matches(p),"共同额度拒绝保护完整非空旧Prepared");
    else Check(p.HasValue() && *p.TargetCheckpoint()==s.target && ex2::EqualBytes(p.PlanBytes(),s.plan_bytes),
        "恰限额度交付完整未推进候选和原计划");
}
void SharedResultBudgets() {
    stage="EX2-T10-all-rounds-and-scenes-shared-budget";
    // 独立Plan原字节payload模型：定义169B、Limits55B、marker2B、三probe416/736/424B。
    constexpr u64 entries[]{76,74}, bytes[]{2034,1700};
    for (unsigned sample=0;sample<2;++sample) {
        for (unsigned control=0;control<11;++control) {
            ex2::Scenario s(ex2::golden::samples[sample]);
            WorldMigrationExecutionOptions options;
            bool success=true;
            if (control<=2) {options.max_result_entries=entries[sample]+control-1;success=control!=0;}
            else if (control<=5) {options.max_typed_result_bytes=bytes[sample]+control-4;success=control!=3;}
            else {
                options.max_result_entries=entries[sample];options.max_typed_result_bytes=bytes[sample];
                if (control==7) {--options.max_result_entries;success=false;}
                else if (control==8) {--options.max_typed_result_bytes;success=false;}
                else if (control==9) {options.max_result_entries=0;success=false;}
                else if (control==10) {options.max_typed_result_bytes=0;success=false;}
            }
            ResultBudget(s,options,success,"全部实际查询轮次及三场景共享条目/字节恰限和一不足");
        }
    }
    for (const bool text : {false,true}) {
        ex2::Scenario s(ex2::golden::samples[0]);
        const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& q){
            const auto* definition=std::get_if<WorldMigrationDeclarationExpectation>(&q.subject);
            return definition && definition->expected.has_value();
        });
        fixture::Must(query!=s.plan.queries.end());
        auto registered=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& r){
            return r.reference==query->reference && std::holds_alternative<WorldMigrationTypedQueryExecutor>(r.executor);
        });
        fixture::Must(registered!=s.inputs.registrations.end());
        const auto original=std::get<WorldMigrationTypedQueryExecutor>(registered->executor);
        registered->executor=WorldMigrationTypedQueryExecutor{[original,text](const WorldCheckpoint& a,const WorldCheckpoint& b,
            const WorldMigrationQuery& q,std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
            const auto code=original.execute(a,b,q,out,error);
            if (code==ErrorCode::SUCCESS && *out) {
                auto& definition=std::get<RelationTypeDefinition>((*out)->value);
                if (text) definition.meaning.append(3000,'x');
                else {
                    const auto role=definition.roles.front();
                    for (unsigned i=0;i<200;++i) {
                        auto extra=role;extra.role_id=100+i;definition.roles.push_back(extra);
                    }
                }
            }
            return code;
        }};
        WorldMigrationExecutionOptions options;
        if (text) options.max_typed_result_bytes=2034;else options.max_result_entries=76;
        ResultBudget(s,options,false,"宿主实际大于计划期望，先拒绝共同容量再比较或深复制报告");
    }
}


void BindSixUses(ex2::Scenario& s,bool typed_alias) {
    auto field=std::find_if(s.plan.fields.begin(),s.plan.fields.end(),[](const auto& item){
        return item.source && item.source->field_id==0;
    });
    fixture::Must(field!=s.plan.fields.end() && field->source_value==field->target_value);
    field->operation=WorldMigrationFieldOperation::CONVERT;
    field->conversion_policy=WorldMigrationConversionPolicy::REVERSIBLE;
    field->converter=s.plan.converter;field->inverse_converter=s.plan.converter;
    s.plan.recovery=s.plan.converter;
    auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[typed_alias](const auto& item){
        if (!typed_alias) return std::holds_alternative<WorldMigrationFieldExpectation>(item.subject);
        const auto* declaration=std::get_if<WorldMigrationDeclarationExpectation>(&item.subject);
        return declaration && declaration->expected.has_value();
    });
    fixture::Must(query!=s.plan.queries.end());
    query->reference=s.plan.converter;
    std::sort(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& a,const auto& b){
        return migration_detail::KeyLess(a.reference.key,b.reference.key);
    });
    RefreshDecision(s);
    WorldMigrationFieldExecutor forward{[](const std::optional<PropertyValue>& value,
        const WorldMigrationFieldMapping& field,std::optional<WorldMigrationFieldValue>* output,std::string*){
        if (!value || value!=field.source_value || field.source_value!=field.target_value)
            return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
        output->emplace(WorldMigrationFieldValue{value});
        return ErrorCode::SUCCESS;
    }};
    WorldMigrationInverseExecutor inverse{[](const PropertyValue& value,const WorldMigrationFieldMapping& field,
        std::optional<PropertyValue>* output,std::string*){
        if (!field.target_value || value!=*field.target_value || field.source_value!=field.target_value)
            return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
        output->emplace(value);
        return ErrorCode::SUCCESS;
    }};
    s.inputs.registrations.push_back(ex2::Registration(s.plan.converter,forward));
    s.inputs.registrations.push_back(ex2::Registration(s.plan.converter,inverse));
    const auto unused=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[typed_alias](const auto& item){
        return typed_alias ? std::holds_alternative<WorldMigrationQueryExecutor>(item.executor) :
            std::holds_alternative<WorldMigrationTypedQueryExecutor>(item.executor);
    });
    fixture::Must(unused!=s.inputs.registrations.end());
    const auto other=unused->executor;
    s.inputs.registrations.push_back(ex2::Registration(s.plan.converter,other));
    u64 common=0;
    for (const auto& item:s.inputs.registrations)
        if (item.reference==s.plan.converter) {
            ++common;
            fixture::Must(item.specification==s.inputs.registrations.front().specification &&
                SHA256::Hash(item.specification)==s.plan.converter.spec_sha256);
        }
    fixture::Must(common==6);
    fixture::Must(WorldMigrationDecisionCodec::CheckBinding(s.decision_bytes,s.plan,s.plan.manual_items.front(),
        *s.source.Checkpoint(),s.target)==ErrorCode::SUCCESS);
}

WorldMigrationExecutionUse ExpectedUse(const WorldMigrationExecutor& executor) {
    fixture::Must(!executor.valueless_by_exception());
    if (std::holds_alternative<WorldMigrationGlobalExecutor>(executor)) return WorldMigrationExecutionUse::GLOBAL;
    if (std::holds_alternative<WorldMigrationFieldExecutor>(executor)) return WorldMigrationExecutionUse::FIELD;
    if (std::holds_alternative<WorldMigrationInverseExecutor>(executor)) return WorldMigrationExecutionUse::INVERSE;
    if (std::holds_alternative<WorldMigrationQueryExecutor>(executor)) return WorldMigrationExecutionUse::QUERY;
    if (std::holds_alternative<WorldMigrationRecoveryExecutor>(executor)) return WorldMigrationExecutionUse::RECOVERY;
    fixture::Must(std::holds_alternative<WorldMigrationTypedQueryExecutor>(executor));
    return WorldMigrationExecutionUse::TYPED_QUERY;
}
void CountCommonUses(ex2::Scenario& s,std::array<u64,6>* calls) {
    for (auto& registration:s.inputs.registrations) {
        if (registration.reference!=s.plan.converter) continue;
        const auto use=ExpectedUse(registration.executor);
        std::visit([calls,use](auto& executor){
            const auto original=executor;
            executor.execute=[calls,use,original](auto&&... arguments){
                ++(*calls)[static_cast<unsigned>(use)-1];
                return original.execute(std::forward<decltype(arguments)>(arguments)...);
            };
        },registration.executor);
    }
}

struct ThrowingCallableCopy {
    bool* armed;
    explicit ThrowingCallableCopy(bool* value):armed(value) {}
    ThrowingCallableCopy(const ThrowingCallableCopy& other):armed(other.armed) {
        if (*armed) throw std::runtime_error("真实callable复制故障");
    }
};
void SixUseRegistrations() {
    stage="EX2-T02-six-uses-actual-execution-and-sealing";
    bool executed[6]{}, sealed[6]{};
    for (const bool typed_alias:{false,true}) {
        ex2::Scenario s(ex2::golden::samples[0]);
        BindSixUses(s,typed_alias);
        std::array<u64,6> actual_calls{};
        CountCommonUses(s,&actual_calls);
        WorldPreparedMigration p;FillOldPrepared(&p);ex2::SavedPrepared previous(p);
        ex2::SavedSource source(s.source);
        WorldMigrationCapture captured;
        fixture::Must(s.owner->CaptureMigrationBoundary(&captured)==ErrorCode::SUCCESS);
        const auto code=WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p);
        Result(code,ErrorCode::SUCCESS,"六用途同逻辑同原文登记在合法query唯一键计划中真实执行");
        Check(source.Matches(s.source) && s.owner->MatchesMigrationBoundary(captured),"六用途准备保护完整正式owner和借用源");
        if (code!=ErrorCode::SUCCESS) {Check(previous.Matches(p),"六用途失败保护完整非空旧输出");continue;}
        Check(*p.TargetCheckpoint()==s.target && s.calls.old_rule==4 && s.calls.new_rule==0 &&
            ex2::EqualBytes(p.TargetSegment()->CheckpointBytes(),ex2::golden::samples[0].target),
            "六用途真实转换与三场景保持完整固定目标原字节和旧v1实际推进");
        const std::array<u64,6> expected_calls{1,1,1,typed_alias ? 0u : 2u,1,typed_alias ? 2u : 0u};
        Check(actual_calls==expected_calls,"六个共同用途真实调用次数与各自契约轮次一致");
        std::array<u64,6> reported_calls{};
        for (const auto& row:p.Report()->executions) if (row.reference==s.plan.converter) {
            const auto use=static_cast<unsigned>(row.use);
            Check(use>=1 && use<=6,"执行记录含显式合法use");
            if (use>=1 && use<=6) {executed[use-1]=true;++reported_calls[use-1];}
        }
        Check(reported_calls==actual_calls,"每个显式use报告行对应一次真实宿主调用");
        std::array<u64,6> sealed_counts{};
        for (const auto& row:p.Report()->specifications) if (row.reference==s.plan.converter) {
            const auto use=static_cast<unsigned>(row.use);
            Check(use>=1 && use<=6 && row.bytes==s.inputs.registrations.front().specification,
                "执行封存use与完整共同规范原字节一致");
            if (use>=1 && use<=6) {sealed[use-1]=true;++sealed_counts[use-1];}
        }
        for (unsigned use=0;use<6;++use) Check(sealed_counts[use]==(actual_calls[use] ? 1u : 0u),
            "每计划只封存实际执行用途一次，未执行query用途不产生规范行");
    }
    for (unsigned use=0;use<6;++use) Check(executed[use] && sealed[use],"六用途各自真实执行与完整规范封存均被覆盖");
    for (unsigned control=0;control<3;++control) {
        ex2::Scenario s(ex2::golden::samples[0]);BindSixUses(s,false);
        if (control==0) s.inputs.registrations.push_back(s.inputs.registrations.front());
        else if (control==1) {
            auto& item=s.inputs.registrations.back();
            item.specification.push_back('x');item.reference.spec_sha256=SHA256::Hash(item.specification);
        } else {
            bool armed=false;
            WorldMigrationTypedQueryExecutor throwing{[witness=ThrowingCallableCopy(&armed)](const WorldCheckpoint&,
                const WorldCheckpoint&,const WorldMigrationQuery&,std::optional<WorldMigrationTypedQueryValue>*,std::string*){
                (void)witness;return ErrorCode::ERR_WORLD_MIGRATION_EXECUTION_FAILED;
            }};
            WorldMigrationExecutor valueless=WorldMigrationGlobalExecutor{};
            bool threw=false;armed=true;
            try {valueless.emplace<WorldMigrationTypedQueryExecutor>(throwing);}
            catch (const std::runtime_error&) {threw=true;}
            armed=false;
            fixture::Must(threw && valueless.valueless_by_exception());
            s.inputs.registrations.back().executor=std::move(valueless);
            fixture::Must(s.inputs.registrations.back().executor.valueless_by_exception());
        }
        Reject(s,ErrorCode::ERR_WORLD_MIGRATION_INVALID,
            control==0 ? "同用途重复登记拒绝" : control==1 ? "同键同版本不同完整reference及原文拒绝" :
                "真实抛copy形成valueless执行variant须在visit前拒绝");
        Check(s.calls.global==0 && s.calls.recovery==0 && s.calls.legacy_query==0 && s.calls.typed_query==0,
            "非法共同登记拒绝全部宿主执行");
    }
}


void BorrowedPreparedInputsAndDestroyedSources() {
    stage="EX2-T14-old-output-borrowed-inputs";
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        WorldPreparedMigration p;
        fixture::Must(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p)==ErrorCode::SUCCESS);
        ex2::SavedPrepared previous(p);
        auto registration=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[](const auto& item){
            return std::holds_alternative<WorldMigrationTypedQueryExecutor>(item.executor);
        });
        fixture::Must(registration!=s.inputs.registrations.end());
        const auto original=std::get<WorldMigrationTypedQueryExecutor>(registration->executor);
        registration->executor=WorldMigrationTypedQueryExecutor{[original](const WorldCheckpoint& a,const WorldCheckpoint& b,
            const WorldMigrationQuery& query,std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
            const auto code=original.execute(a,b,query,out,error);
            if (code==ErrorCode::SUCCESS && *out) (*out)->state=WorldMigrationQueryState::UNKNOWN;
            return code;
        }};
        const auto borrowed_bytes=p.PlanBytes();
        const auto* borrowed_source=p.Source();
        const auto saved_plan=std::vector<u8>(borrowed_bytes.begin(),borrowed_bytes.end());
        const auto boundary=s.owner->CaptureAdoptionBoundary();
        Result(WorldMigrationExecution::Prepare(*s.owner,*borrowed_source,borrowed_bytes,s.inputs,&p),
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,"输入借用旧Prepared时实际typed错误仍完整保护旧输出");
        Check(previous.Matches(p) && s.owner->MatchesAdoptionBoundary(boundary),
            "别名输入失败保持旧Prepared所有视图地址及完整owner");
        registration->executor=original;
        Result(WorldMigrationExecution::Prepare(*s.owner,*borrowed_source,borrowed_bytes,s.inputs,&p),
            ErrorCode::SUCCESS,"同对象修正typed输入后允许借用旧输出成功替换");
        Check(p.HasValue() && *p.SourceCheckpoint()==previous.source && *p.TargetCheckpoint()==previous.target &&
            ex2::EqualBytes(p.PlanBytes(),saved_plan) && s.owner->MatchesAdoptionBoundary(boundary),
            "成功替换交付独占完整两端及指定Plan，正式owner未采用");
    }
    stage="EX2-T14-destroyed-owning-input-values";
    {
        ex2::Scenario s(ex2::golden::samples[0]);
        WorldPreparedMigration p;
        fixture::Must(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p)==ErrorCode::SUCCESS);
        const ex2::SavedPrepared independent(p);
        const auto checkpoint=s.target;
        const auto continue_query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& query){
            const auto* probe=std::get_if<WorldMigrationActiveExpectation>(&query.subject);
            return probe && probe->expected.scenario==WorldMigrationProbeScenario::CONTINUE;
        });
        fixture::Must(continue_query!=s.plan.queries.end());
        const auto expected=std::get<WorldMigrationActiveExpectation>(continue_query->subject).expected.steps.front();
        {
            WorldMigrationSource discarded;
            s.source.Swap(discarded);
        }
        s.inputs=WorldMigrationExecutionInputs{};
        s.plan=WorldMigrationPlanDocument{};
        s.decision=WorldMigrationDecisionDocument{};
        s.target=WorldCheckpoint{};
        std::vector<u8>().swap(s.plan_bytes);
        std::vector<u8>().swap(s.decision_bytes);
        Check(independent.Matches(p),"来源、目标、计划、决定、规范及宿主执行输入销毁后Prepared完整拥有数据");
        const auto before=s.owner->CaptureAdoptionBoundary();
        const auto receipt=WorldMigrationExecution::Adopt(*s.owner,p);
        Result(receipt.error_code,ErrorCode::SUCCESS,"输入销毁后共同采用仍成功");
        Check(receipt.Applied() && s.owner->ExportCheckpoint()==checkpoint &&
            s.owner->CaptureAdoptionBoundary().binding_generation==before.binding_generation+1,
            "输入销毁后完整目标和安装共同交付");
        const auto continued=s.owner->AdvanceLongAction(1,expected.requested_state,expected.requested_time,0);
        Check(continued==expected.receipt,"输入销毁后的安装仍执行真实KEEP旧v1完整回执");
        std::vector<u8> bytes;
        fixture::Must(WorldCheckpointCodec::Encode(s.owner->ExportCheckpoint(),&bytes)==ErrorCode::SUCCESS);
        Check(bytes.size()==expected.after_checkpoint_bytes && SHA256::Hash(bytes)==expected.after_checkpoint_sha256,
            "输入销毁后旧v1完整after仍匹配独立原字节绑定");
    }
}

void ActualNestedResultBudgetBeforeComparison() {
    stage="EX2-T10-actual-nested-budget-before-comparison";
    ex2::Scenario s(ex2::golden::samples[0]);
    const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[](const auto& item){
        const auto* active=std::get_if<WorldMigrationActiveExpectation>(&item.subject);
        return active && active->expected.scenario==WorldMigrationProbeScenario::CANCEL;
    });
    fixture::Must(query!=s.plan.queries.end() && query==s.plan.queries.end()-1);
    const auto expected=std::get<WorldMigrationActiveExpectation>(query->subject).expected;
    const auto target_limits=s.target.relations.Get()->options.limits;
    fixture::Must(migration_detail::ProbeShape(s.plan,expected,s.plan.pending.front(),
        s.plan.declaration_evolution->exact_active_policies.front()));
    fixture::Must(target_limits.max_effects_per_settlement==4 && expected.steps.size()==1);
    const auto& fixed_receipt=expected.steps.front().receipt;
    fixture::Must(fixed_receipt.relation_effect_count==1 && fixed_receipt.relation_changes.size()==1 &&
        fixed_receipt.relation_changes.front()==RelationChange{RelationEffectKind::CREATE,{1}} &&
        fixed_receipt.relation_contributions==std::vector<RelationContribution>{{RelationEvaluatorRole::PRIMARY,0,0,0,1}});
    auto registered=std::find_if(s.inputs.registrations.begin(),s.inputs.registrations.end(),[&](const auto& item){
        return item.reference==query->reference && std::holds_alternative<WorldMigrationTypedQueryExecutor>(item.executor);
    });
    fixture::Must(registered!=s.inputs.registrations.end());
    const auto original=std::get<WorldMigrationTypedQueryExecutor>(registered->executor);
    u64 larger_result_calls=0;
    registered->executor=WorldMigrationTypedQueryExecutor{[original,&larger_result_calls,target_limits,shape_plan=s.plan,shape_pending=s.plan.pending.front(),
        shape_exact=s.plan.declaration_evolution->exact_active_policies.front()](
        const WorldCheckpoint& a,const WorldCheckpoint& b,const WorldMigrationQuery& item,
        std::optional<WorldMigrationTypedQueryValue>* out,std::string* error){
        const auto code=original.execute(a,b,item,out,error);
        if (code!=ErrorCode::SUCCESS) return code;
        fixture::Must(*out && (*out)->state==WorldMigrationQueryState::VALUE &&
            std::holds_alternative<WorldMigrationActiveProbeResult>((*out)->value));
        auto& probe=std::get<WorldMigrationActiveProbeResult>((*out)->value);
        fixture::Must(probe.scenario==WorldMigrationProbeScenario::CANCEL && probe.steps.size()==1);
        auto& receipt=probe.steps.front().receipt;
        receipt.relation_changes.push_back({RelationEffectKind::CREATE,{2}});
        receipt.relation_contributions.push_back({RelationEvaluatorRole::COMPANION,0,0,1,1});
        receipt.relation_effect_count=2;
        fixture::Must(receipt.relation_changes.size()==2 && receipt.relation_contributions.size()==2 &&
            receipt.relation_effect_count<=target_limits.max_effects_per_settlement &&
            receipt.relation_contributions.back().effect_begin==1 && receipt.relation_contributions.back().effect_count==1);
        fixture::Must(migration_detail::ProbeReceiptShape(receipt,target_limits) &&
            migration_detail::ProbeShape(shape_plan,probe,shape_pending,shape_exact));
        ++larger_result_calls;
        return code;
    }};
    WorldPreparedMigration prepared;FillOldPrepared(&prepared);ex2::SavedPrepared previous(prepared);
    ex2::SavedSource source(s.source);
    WorldMigrationCapture owner;fixture::Must(s.owner->CaptureMigrationBoundary(&owner)==ErrorCode::SUCCESS);
    const auto plan=s.plan;
    const auto target=s.target;
    const auto plan_bytes=s.plan_bytes;
    const auto decision_bytes=s.decision_bytes;
    // 基础50条，前序typed嵌套22条；末CANCEL原值4条，宿主实际值6条。
    for (const u64 max_entries:{76u,78u}) {
        WorldMigrationExecutionOptions options;
        options.max_result_entries=max_entries;
        fixture::Must(options.max_typed_result_bytes==16ull*1024*1024);
        const auto calls_before=larger_result_calls;
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&prepared,nullptr,options),
            max_entries==76 ? ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED :
                ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
            max_entries==76 ? "合法嵌套实际6条大于最后共同余额4，容量拒绝先于期望比较" :
                "共同余额升至6后相同合法实际值按完整期望不符拒绝");
        Check(larger_result_calls==calls_before+1,"容量与比较控制均实际到达最后CANCEL宿主返回");
        Check(previous.Matches(prepared) && source.Matches(s.source) && s.owner->MatchesMigrationBoundary(owner),
            "共同容量或期望拒绝保护完整非空旧Prepared、来源及正式owner");
        Check(s.plan==plan && s.target==target && s.plan_bytes==plan_bytes && s.decision_bytes==decision_bytes &&
            std::get<WorldMigrationActiveExpectation>(query->subject).expected==expected,
            "宿主实际副本扰动不改变固定计划、目标、probe期望或决定原字节");
    }
}

void LegacyRequire(bool result, const char* reason) {
    Check(result, reason);
    if (!result) std::exit(2);
}

std::unique_ptr<WorldRuntime> LegacyEmptyInstalled(const WorldCheckpoint& checkpoint, ex2::Calls* calls) {
    auto runtime = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
        checkpoint.definition_version, checkpoint.time_domain_version, checkpoint.relations.Get()->options);
    LegacyRequire(runtime->RegisterRuleSet(11, ex2::Rule(1, calls)) == ErrorCode::SUCCESS,
        "真实旧v1安装到明确完整配置的独立实例");
    LegacyRequire(runtime->RegisterRuleSet(12, ex2::SeedRule()) == ErrorCode::SUCCESS,
        "实际关系事实的rule12历史定义完整安装");
    return runtime;
}

void LegacyConfigurationGuards() {
    stage = "EX2-T15-complete-options-legacy-guards";
    for (unsigned axis = 0; axis != 2; ++axis) {
        ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
        const auto source = scenario.owner->ExportCheckpoint();
        LegacyRequire(source.entities.size() == 1 && source.actions.size() == 2 && source.receipts.size() == 2 &&
            source.active_actions.size() == 1 && source.relations.Get()->facts.size() == 1 && source.events.size() == 3,
            "独立非空固定样本恰有一实体、两行动/缓存、一活动、一事实及三事件");
        auto changed = source;
        if (axis == 0) ++changed.relations.Get()->options.limits.source.content_fingerprint;
        else ++changed.relations.Get()->options.limits.max_facts;
        LegacyRequire(WorldRuntime::CheckCheckpoint(source) == ErrorCode::SUCCESS &&
            WorldRuntime::CheckCheckpoint(changed) == ErrorCode::SUCCESS &&
            source.definition_version == changed.definition_version &&
            source.time_domain_version == changed.time_domain_version,
            "两个完整边界各自结构合法且安装版本相同，仅完整配置一字段不同");
        const auto owner_before = scenario.owner->CaptureAdoptionBoundary();
        WorldMigrationCapture owner_capture;
        LegacyRequire(scenario.owner->CaptureMigrationBoundary(&owner_capture) == ErrorCode::SUCCESS,
            "捕获实际默认、历史目录、额度及完整配置边界");
        Check(WorldRuntime::CheckCheckpointHistory(source, changed) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            WorldRuntime::CheckCheckpointHistory(changed, source) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "公开纯历史比较双向保持完整配置相等守卫");
        Check(scenario.owner->RestoreCheckpoint(changed) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            scenario.owner->MatchesAdoptionBoundary(owner_before) && scenario.owner->MatchesMigrationBoundary(owner_capture) && source == owner_before.checkpoint,
            "已安装普通恢复不能以相同数字版本改变配置，保护完整非空owner");
        auto cold = LegacyEmptyInstalled(source, &scenario.calls);
        const auto cold_before = cold->CaptureAdoptionBoundary();
        WorldMigrationCapture cold_capture;
        LegacyRequire(cold->CaptureMigrationBoundary(&cold_capture) == ErrorCode::SUCCESS,
            "捕获实际默认、历史目录、额度及完整配置边界");
        Check(cold->RestoreCheckpoint(changed) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
            cold->MatchesAdoptionBoundary(cold_before) && cold->MatchesMigrationBoundary(cold_capture),
            "未恢复的实际旧安装仍拒绝异配置来源，保护旧安装边界");
        auto candidate = LegacyEmptyInstalled(changed, &scenario.calls);
        LegacyRequire(candidate->RestoreCheckpoint(changed) == ErrorCode::SUCCESS,
            "独立新配置候选实际恢复完整非空状态");
        const auto candidate_before = candidate->CaptureAdoptionBoundary();
        WorldMigrationCapture candidate_capture;
        LegacyRequire(candidate->CaptureMigrationBoundary(&candidate_capture) == ErrorCode::SUCCESS,
            "捕获实际默认、历史目录、额度及完整配置边界");
        Check(scenario.owner->CommitCandidateIfUnchanged(owner_before, *candidate, nullptr, &changed) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && scenario.owner->MatchesAdoptionBoundary(owner_before) && scenario.owner->MatchesMigrationBoundary(owner_capture) &&
            candidate->MatchesAdoptionBoundary(candidate_before) && candidate->MatchesMigrationBoundary(candidate_capture),
            "低层Commit拒绝同版本异配置候选并保护双方完整状态和代数");
        bool called = false;
        Check(candidate->RestoreCheckpointWithMigration(source,
            [&](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
                called = true;
                *output = input;
                return ErrorCode::SUCCESS;
            }) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && !called &&
            candidate->MatchesAdoptionBoundary(candidate_before) && candidate->MatchesMigrationBoundary(candidate_capture),
            "旧proof生成入口在调用真实转换前拒绝异配置来源");
        auto upgraded = source;
        ++upgraded.definition_version;
        ++upgraded.time_domain_version;
        auto proof_candidate = LegacyEmptyInstalled(upgraded, &scenario.calls);
        bool converted = false;
        LegacyRequire(proof_candidate->RestoreCheckpointWithMigration(source,
            [&](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
                converted = true;
                *output = input;
                output->definition_version = upgraded.definition_version;
                output->time_domain_version = upgraded.time_domain_version;
                return ErrorCode::SUCCESS;
            }) == ErrorCode::SUCCESS && converted && proof_candidate->ExportCheckpoint() == upgraded,
            "相同完整配置的真实版本转换生成可采用旧proof");
        auto bad_proof_target = upgraded;
        bad_proof_target.relations.Get()->options = changed.relations.Get()->options;
        const auto proof_before = proof_candidate->CaptureAdoptionBoundary();
        WorldMigrationCapture proof_capture;
        LegacyRequire(proof_candidate->CaptureMigrationBoundary(&proof_capture) == ErrorCode::SUCCESS,
            "捕获实际默认、历史目录、额度及完整配置边界");
        Check(proof_candidate->RestoreCheckpoint(bad_proof_target) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            proof_candidate->MatchesAdoptionBoundary(proof_before) && proof_candidate->MatchesMigrationBoundary(proof_capture),
            "实际已持有proof的候选仍拒绝跨配置恢复，完整状态及proof保留");
        LegacyRequire(scenario.owner->CommitCandidateIfUnchanged(owner_before, *proof_candidate, nullptr, &upgraded) ==
            ErrorCode::SUCCESS && scenario.owner->ExportCheckpoint() == upgraded &&
            proof_candidate->MatchesAdoptionBoundary(proof_before) && proof_candidate->MatchesMigrationBoundary(proof_capture),
            "配置拒绝后原真实proof仍可采用，未降低旧合法迁移能力");
        std::printf("legacy_configuration_guard axis=%u status=passed\n", axis);
    }
}

}
int main() {
    try {
        API();
        PrepareSuccess(ex2::golden::samples[0]);
        PrepareSuccess(ex2::golden::samples[1]);
        PrepareSuccess(worldloom::tests::ex2_nonempty_fixed::samples[0]);
        PrepareSuccess(worldloom::tests::ex2_nonempty_fixed::samples[1]);
        TypedRejections();
        AbsentDeclarationAndLegacyOptions();
        DecisionRejections();
        SourceInstallationBeforeCallbacks();
        RetryAndReentry();
        SharedResultBudgets();
        ActualNestedResultBudgetBeforeComparison();
        SixUseRegistrations();
        BorrowedPreparedInputsAndDestroyedSources();
        LegacyConfigurationGuards();
    } catch (const std::exception& error) {
        ++failures; std::fprintf(stderr,"FAIL stage=%s exception=%s\n",stage,error.what());
    }
    std::printf("world_migration_execution_schema2 checks=%llu failures=%llu status=%s\n",
        static_cast<unsigned long long>(checks),static_cast<unsigned long long>(failures),failures ? "failed" : "passed");
    return failures ? 1 : 0;
}
