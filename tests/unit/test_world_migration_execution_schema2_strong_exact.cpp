#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_strong_exact_fixtures.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace rich=worldloom::tests::migration_execution_schema2_strong_exact;
namespace ex2=worldloom::tests::migration_execution_schema2;
using Code=ErrorCode;
u64 checks=0;
std::string stage;
void Require(bool ok,const char* reason) {++checks;if (!ok) throw std::runtime_error(reason);}
void Result(Code actual,Code expected,const char* reason) {
    ++checks;
    if (actual!=expected) throw std::runtime_error(std::string(reason)+" expected="+std::to_string(static_cast<u32>(expected))+" actual="+std::to_string(static_cast<u32>(actual)));
}
void PreparedReport(rich::Scenario& s,const WorldPreparedMigration& p) {
    Require(p.HasValue() && *p.SourceCheckpoint()==*s.source.Checkpoint() && *p.TargetCheckpoint()==s.target &&
        ex2::EqualBytes(p.TargetSegment()->CheckpointBytes(),s.target_raw) && ex2::EqualBytes(p.PlanBytes(),s.plan_bytes),
        "Prepare交付独占完整两端、target原字节及实际WMD绑定计划");
    const auto& report=*p.Report();
    Require(report.rules.size()==3,"完整报告含真旧v1、新v2及seed三条安装来源");
    for (const auto& rule:report.rules) {
        if (rule.selector==WorldMigrationRuleSelector{11,{"ex2-rich-rule",1,701}})
            Require(rule.origin==WorldMigrationRuleOrigin::CAPTURED_CATALOG && !rule.is_target_default,"EXACT旧v1由真旧目录保留历史");
        else if (rule.selector==WorldMigrationRuleSelector{11,{"ex2-rich-rule",2,702}})
            Require(rule.origin==WorldMigrationRuleOrigin::LIVE_DEFAULT && rule.is_target_default,"EXACT新v2由源实际默认进入目标默认");
        else Require(rule.selector==WorldMigrationRuleSelector{12,{"probe-relation",1,203}} &&
            rule.origin==WorldMigrationRuleOrigin::LIVE_DEFAULT && rule.is_target_default,"seed实际默认来源跨迁移保持");
    }
    Require(report.decisions.size()==1 && report.decisions.front().bytes==s.decision_bytes &&
        report.decisions.front().reference==*s.plan.manual_items.front().decision && report.approved_items.size()==1,
        "实际成功WMD原文、引用和批准对象进入报告");
    Require(report.source_restored && report.target_restored &&
        report.replayed_source_requests==s.source.Checkpoint()->receipts.size() &&
        report.replayed_target_requests==s.target.receipts.size() && report.reservation_actions_checked==1,
        "源和目标完整安装恢复、所有旧cache重放和实际预约核验");
    u64 probes=0;
    for (const auto& query:s.plan.queries) if (const auto* active=std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
        ++probes;
        const auto row=std::find_if(report.typed_queries.begin(),report.typed_queries.end(),[&](const auto& item){
            return item.reference==query.reference && item.run==WorldMigrationQueryRun::TARGET_RESTORED;
        });
        Require(row!=report.typed_queries.end() && row->result.state==WorldMigrationQueryState::VALUE &&
            std::holds_alternative<WorldMigrationActiveProbeResult>(row->result.value) &&
            std::get<WorldMigrationActiveProbeResult>(row->result.value)==active->expected,
            "三独立q6实际完整回执、来源及after绑定等于固定独立期望");
    }
    Require(probes==3 && s.probe_calls==3 && s.rules.old_primary==s.sample.probe_steps &&
        s.rules.old_companion==s.sample.probe_steps && s.rules.old_reaction==2*s.sample.probe_steps &&
        s.rules.new_primary==0 && s.rules.new_companion==0 && s.rules.new_reaction==0,
        "真实旧v1主/伴随/稳定反应轮次完整，新v2未进入旧探测");
}
void Adopt(rich::Scenario& s,WorldPreparedMigration& p) {
    const auto before=s.owner->CaptureAdoptionBoundary();
    const ex2::SavedPrepared fixed(p);
    const auto receipt=WorldMigrationExecution::Adopt(*s.owner,p);
    Result(receipt.error_code,Code::SUCCESS,"强样本真实共同采用");
    const auto after=s.owner->CaptureAdoptionBoundary();
    Require(receipt.Applied() && after.owner==before.owner && after.binding_generation==before.binding_generation+1 &&
        after.checkpoint==s.target && s.owner->GetDispatchPolicy()==s.plan.declaration_evolution->target_dispatch && fixed.Matches(p),
        "共同交付完整target、dispatch及generation，Prepared原文保持");
    WorldMigrationCapture captured;rich::Good(s.owner->CaptureMigrationBoundary(&captured),"捕获实际采用后的完整安装");
    const auto next=captured.DefaultRule(11),old=captured.FindRule(11,{"ex2-rich-rule",1,701});
    Require(captured.DefaultRuleCount()==2 && captured.RuleEntryCount()==3 && next && old && *next->source==RuleImplementationSource{"ex2-rich-rule",2,702} &&
        next->composition==RuleCompositionPolicy::STRICT && next->budget.max_reaction_rounds==2 && next->budget.max_derived_events==6 &&
        old->composition==RuleCompositionPolicy::MERGE_COMPATIBLE && old->budget.max_reaction_rounds==1 && old->budget.max_derived_events==3 &&
        next->companion_count==1 && next->reaction_count==1 && old->companion_count==1 && old->reaction_count==1,
        "实际新默认与确切旧v1完整组合及预算分别保留");
    const auto repeated=WorldMigrationExecution::Adopt(*s.owner,p);
    Require(repeated.state==WorldMigrationAdoptionState::STALE_SOURCE && repeated.error_code==Code::ERR_WORLD_STALE_REVISION &&
        s.owner->MatchesAdoptionBoundary(after) && fixed.Matches(p),"强样本重复采用不推进或重发");
}
void NewOnlyFields(WorldRuntime& owner,rich::Calls& calls,const WorldCheckpoint& target) {
    const auto previous=calls;
    ActionRequest request;request.address=target.address;request.actor=request.target={41};request.rule_id=11;
    const auto receipt=owner.SubmitAction(request);
    Result(receipt.error_code,Code::SUCCESS,"新v2只依赖新增字段的真实行动成功");
    const auto after=owner.ExportCheckpoint();
    rich::Good(WorldRuntime::CheckCheckpoint(after),"新v2实际完整after语义合法");
    Require(receipt.state==ActionState::COMPLETED && receipt.rule_source==RuleImplementationSource{"ex2-rich-rule",2,702} &&
        receipt.reaction_rounds==2 && receipt.derived_event_count==6 && receipt.relation_effect_count==4 &&
        calls.new_primary==previous.new_primary+1 && calls.new_companion==previous.new_companion+1 &&
        calls.new_reaction==previous.new_reaction+3 && calls.old_primary==previous.old_primary &&
        calls.old_companion==previous.old_companion && calls.old_reaction==previous.old_reaction,
        "新v2主/伴随/两轮反应和派生预算与旧v1真实不同");
    Require(rich::Value(after,2)==150 && rich::Value(after,4)==20 && rich::Value(after,5)==2 &&
        after.active_actions==target.active_actions && after.receipts==target.receipts,
        "新v2新增字段净效果正确且不改旧活动、预约和旧cache");
    for (const auto& [field,value]:target.entities.at({41}).fields) if (field!=2 && field!=4 && field!=5)
        Require(after.entities.at({41}).fields.at(field)==value,"新v2不改旧字段及预约资源");
    if (!target.entities.at({41}).fields.contains(1)) Require(!after.entities.at({41}).fields.contains(1),"新v2不补造已移除的旧依赖");
    Require(receipt.relation_contributions==std::vector<RelationContribution>{{RelationEvaluatorRole::PRIMARY,0,0,0,1},
        {RelationEvaluatorRole::COMPANION,0,0,1,1},{RelationEvaluatorRole::REACTION,0,1,2,1},{RelationEvaluatorRole::REACTION,0,2,3,1}},
        "新v2四个完整关系贡献连续覆盖真实effects");
}
void Positive(const rich::Sample& sample) {
    for (const auto scene:{WorldMigrationProbeScenario::CONTINUE,WorldMigrationProbeScenario::COMPLETE,WorldMigrationProbeScenario::CANCEL}) {
        rich::Scenario s(sample);
        WorldPreparedMigration p;rich::FillOldPrepared(&p);const ex2::SavedSource source(s.source);
        WorldMigrationCapture captured;rich::Good(s.owner->CaptureMigrationBoundary(&captured),"保存完整正式owner");
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),Code::SUCCESS,"合法强样本Prepare2");
        Require(source.Matches(s.source) && s.owner->MatchesMigrationBoundary(captured),"准备保护完整source与正式owner");
        PreparedReport(s,p);Adopt(s,p);
        const auto query=std::find_if(s.plan.queries.begin(),s.plan.queries.end(),[&](const auto& item){
            const auto* active=std::get_if<WorldMigrationActiveExpectation>(&item.subject);return active && active->expected.scenario==scene;
        });
        Require(query!=s.plan.queries.end(),"指定三场景存在");
        const auto& expected=std::get<WorldMigrationActiveExpectation>(query->subject).expected;
        const auto before=s.rules;
        for (std::size_t index=0;index<expected.steps.size();++index) {
            const auto& step=expected.steps[index];
            const auto receipt=s.owner->AdvanceLongAction(1,step.requested_state,step.requested_time,0);
            Result(receipt.error_code,Code::SUCCESS,"采用后KEEP旧v1真实阶段执行");
            const auto relative=std::string(sample.name)+"/scenario-"+std::to_string(static_cast<unsigned>(scene))+"-step-"+std::to_string(index+1)+".wlc";
            const auto bytes=rich::Read(relative);const auto fixed=rich::Decode(bytes);
            std::vector<u8> actual_bytes;rich::Good(WorldCheckpointCodec::Encode(s.owner->ExportCheckpoint(),&actual_bytes),"实际采用后完整CP编码");
            Require(receipt==step.receipt && receipt==rich::Receipt(fixed) && s.owner->ExportCheckpoint()==fixed && actual_bytes==bytes,
                "采用后旧v1完整receipt/CP/原字节等于独立固定after");
        }
        Require(s.rules.old_primary==before.old_primary+expected.steps.size() &&
            s.rules.old_companion==before.old_companion+expected.steps.size() && s.rules.old_reaction==before.old_reaction+2*expected.steps.size() &&
            s.rules.new_primary==0 && s.rules.new_companion==0 && s.rules.new_reaction==0,
            "采用后三场景每步真实旧组合，request0不误缓存或复用实例");
    }
    rich::Scenario s(sample);WorldPreparedMigration p;
    Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),Code::SUCCESS,"新v2测试独立完整Prepare");
    PreparedReport(s,p);Adopt(s,p);NewOnlyFields(*s.owner,s.rules,s.target);
}
void Negative(const rich::Sample& sample) {
    rich::Scenario s(sample);
    Require(s.plan.losses.size()==1 && s.plan.losses.front().source.field_id==1 &&
        s.plan.manual_items.size()==1 && std::holds_alternative<WorldMigrationFieldSelector>(s.plan.manual_items.front().subject),
        "REMOVE固定损失与明确field1人工决定同时存在");
    WorldPreparedMigration p;rich::FillOldPrepared(&p);const ex2::SavedPrepared old(p);const ex2::SavedSource source(s.source);
    WorldMigrationCapture captured;rich::Good(s.owner->CaptureMigrationBoundary(&captured),"保存拒绝前正式owner");
    const auto raw=s.raw_plan,plan=s.plan_bytes,decision=s.decision_bytes;const auto target=s.target;
    Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),Code::ERR_WORLD_ACTION_INVALID,
        "合法REMOVE实际进入KEEP旧v1依赖后返回行动错误");
    Require(s.host.global==1 && s.host.recovery==1 && s.probe_calls==1 && s.rules.old_primary==1 &&
        s.rules.old_companion==0 && s.rules.old_reaction==0 && s.rules.new_primary==0 && s.rules.new_companion==0 && s.rules.new_reaction==0,
        "完整WMD/转换/恢复后实际首q6触发v1缺字段，未走早SHA拒绝或新默认");
    Require(old.Matches(p) && source.Matches(s.source) && s.owner->MatchesMigrationBoundary(captured) && s.raw_plan==raw &&
        s.plan_bytes==plan && s.decision_bytes==decision && s.target==target,"真实旧依赖拒绝保护完整旧输出、owner及固定原文");
    rich::Calls calls;std::unique_ptr<WorldRuntime> cold;
    rich::Good(WorldRuntime::CreateFromCheckpointWithCatalog(s.target,rich::TargetInstall(s.target,calls),&cold),"REMOVE目标独立冷安装新默认");
    NewOnlyFields(*cold,calls,s.target);
    Require(s.owner->MatchesMigrationBoundary(captured) && old.Matches(p),"独立新v2成功不采用被拒绝的迁移或改变正式owner");
}
void InstallationControls() {
    const auto selected=std::find_if(std::begin(rich::samples),std::end(rich::samples),[](const auto& sample){return !sample.removed;});
    Require(selected!=std::end(rich::samples),"真实安装控制使用保留依赖样例");
    for (unsigned mode=0;mode<2;++mode) {
        rich::Scenario s(*selected);WorldPreparedMigration p;rich::FillOldPrepared(&p);const ex2::SavedPrepared prior(p);
        WorldMigrationCapture captured;rich::Good(s.owner->CaptureMigrationBoundary(&captured),"记录错误安装控制正式owner");
        if (mode==0) s.inputs.defaults.front().selection=WorldMigrationNewRuleSelection{rich::New(s.rules)};
        else s.inputs.historical.push_back({11,rich::Old(s.rules)});
        Result(WorldMigrationExecution::Prepare(*s.owner,s.source,s.plan_bytes,s.inputs,&p),Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
            "EXACT捕获来源不接受再次供应相同新v2或旧历史v1");
        Require(prior.Matches(p) && s.owner->MatchesMigrationBoundary(captured) && s.rules.old_primary==0 && s.rules.new_primary==0,
            "错误安装控制保护完整旧输出和权威owner且不执行规则");
    }
    const auto target=rich::Decode(rich::Read(std::string(selected->name)+"/target-first.wlc"));
    for (unsigned mode=0;mode<3;++mode) {
        rich::Calls calls;auto installed=rich::TargetInstall(target,calls);
        if (mode==0) installed.historical.front().definition.composition=RuleCompositionPolicy::STRICT;
        if (mode==1) installed.installation.rules.at(11).budget={1,6};
        if (mode==2) installed.installation.rules.at(11).budget={2,3};
        std::unique_ptr<WorldRuntime> owner;
        rich::Good(WorldRuntime::CreateFromCheckpointWithCatalog(target,installed,&owner),"合法错误组合及预算真实冷安装");
        ActionReceipt receipt;
        if (mode==0) receipt=owner->AdvanceLongAction(1,ActionState::RUNNING,std::nullopt,0);
        else {ActionRequest request;request.address=target.address;request.actor=request.target={41};request.rule_id=11;receipt=owner->SubmitAction(request);}
        Result(receipt.error_code,mode==0 ? Code::ERR_WORLD_RULE_CONFLICT : Code::ERR_WORLD_REACTION_BUDGET_EXCEEDED,
            "真旧组合与新预算差异有可区分错误控制");
        Require(owner->ExportCheckpoint()==target && (mode==0 ?
            (calls.old_primary==1 && calls.old_companion==1 && calls.old_reaction==0 && calls.new_primary==0) :
            (calls.new_primary==1 && calls.new_companion==1 && calls.new_reaction==2 && calls.old_primary==0)),
            "完整目标保护且在对应真实评估阶段拒绝错误控制");
    }
}
}
int main() {
    try {
        for (const auto& sample:rich::samples) {
            stage=std::string(sample.name);
            if (sample.removed) Negative(sample);else Positive(sample);
            std::printf("strong_case=%s prepare=%s status=passed\n",stage.c_str(),sample.removed ? "actual_old_v1_rejected" : "adopted_and_executed");
        }
        InstallationControls();
        std::printf("schema2_strong_exact_execution cases=12 checks=%llu status=passed\n",static_cast<unsigned long long>(checks));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"FAIL strong_case=%s checks=%llu reason=%s\n",stage.c_str(),static_cast<unsigned long long>(checks),error.what());
        return 1;
    }
}
