#pragma once

#include <worldloom/kernel/world_migration_execution.hpp>
#include "world_migration_execution_schema2_fixtures.hpp"
#include "world_migration_execution_schema2_strong_exact_expected.hpp"
#include "world_migration_execution_schema2_strong_exact_fixed_bytes.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::tests::migration_execution_schema2_strong_exact {
using Code=ErrorCode;
namespace ex2=worldloom::tests::migration_execution_schema2;
namespace fixture=worldloom::tests::migration;
namespace execution=worldloom::tests::migration_execution;
inline void Must(bool ok,const char* reason) {if (!ok) throw std::runtime_error(reason);}
inline void Good(Code code,const char* reason) {
    if (code!=Code::SUCCESS) throw std::runtime_error(std::string(reason)+" code="+std::to_string(static_cast<u32>(code)));
}
inline std::vector<u8> Read(std::string_view relative) {
    const auto found=std::find_if(std::begin(artifacts),std::end(artifacts),[&](const auto& item){return item.relative==relative;});
    Must(found!=std::end(artifacts),"原件存在于固定样本索引");
    const auto fixed=std::find_if(std::begin(fixed_artifacts),std::end(fixed_artifacts),[&](const auto& item){return item.relative==relative;});
    Must(fixed!=std::end(fixed_artifacts),"固定完整原字节存在于编译期样本");
    std::vector<u8> bytes(fixed->bytes.begin(),fixed->bytes.end());
    Must(bytes.size()==found->bytes,"固定原字节长度符合样本结构");
    return bytes;
}
inline WorldCheckpoint Decode(std::span<const u8> bytes) {
    WorldCheckpoint cp;
    Good(WorldCheckpointCodec::Decode(bytes,&cp),"完整固定CP解码");
    Good(WorldRuntime::CheckCheckpoint(cp),"完整固定CP语义合法");
    std::vector<u8> encoded;
    Good(WorldCheckpointCodec::Encode(cp,&encoded),"完整固定CP规范编码");
    Must(ex2::EqualBytes(bytes,encoded),"完整CP与独立原件逐字节相等");
    return cp;
}

#include "world_migration_execution_schema2_strong_exact_rules.inc"

struct Scenario {
    Calls rules;
    ex2::Calls host;
    u64 probe_calls=0;
    Sample sample;
    WorldMigrationSource source,target_segment;
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    WorldMigrationDecisionDocument decision;
    std::vector<u8> source_raw,target_raw,raw_plan,plan_bytes,decision_bytes;
    WorldMigrationExecutionInputs inputs;
    std::unique_ptr<WorldRuntime> owner;

    explicit Scenario(const Sample& selected):sample(selected) {
        const auto prefix=std::string(sample.name)+"/";
        source_raw=Read(prefix+"source.wlc");
        target_raw=Read(prefix+"target-first.wlc");
        raw_plan=Read(prefix+"plan2.raw");
        Good(WorldMigrationSourceCapture::CaptureCheckpoint(source_raw,&source),"捕获实际完整源原件");
        target=Decode(target_raw);
        Good(WorldMigrationSourceCapture::CaptureJournal(Read(prefix+"target-first.wlj"),&target_segment),"捕获独立目标首日志");
        Must(*target_segment.Checkpoint()==target && ex2::EqualBytes(target_segment.CheckpointBytes(),target_raw),"目标原CP与真实首日志一致");
        WorldMigrationPlan decoded;
        Good(WorldMigrationPlanCodec::Decode(raw_plan,&decoded),"独立完整Plan2解码");
        plan=*decoded.Describe();
        Good(WorldMigrationPlanCodec::Encode(plan,&plan_bytes),"原Plan2规范编码");
        Must(plan_bytes==raw_plan && plan.manual_items.empty(),"加入决定前保留指定原Plan块和原manual空集合");
        Must(plan.declaration_evolution && plan.declaration_evolution->source_dispatch.value==WorldActionDispatchPolicy::EXACT_ACTION,
            "计划采用EXACT_ACTION来源分派");
        const auto& cp=*source.Checkpoint();
        Must(cp.address.branch_id==sample.current_branch && cp.active_actions.at(1).start_origin.address.branch_id==sample.issued_branch &&
            cp.active_actions.at(1).state==sample.state && Value(cp,0)==14,"当前边界、发行地址、状态及预约字段符合独立事实");
        Must(target.entities.at({41}).fields.contains(1)!=sample.removed,"目标字段1保留或移除符合样本分类");
        WorldMigrationLink original_link;
        Good(WorldMigrationLinkBuilder::Build(source,target_segment,plan,&original_link),"原Plan与实际两端完整绑定");
        for (const auto& query:plan.queries) if (const auto* active=std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
            Must(active->expected.base_checkpoint_bytes==target_raw.size() && active->expected.base_checkpoint_sha256==SHA256::Hash(target_raw),
                "三场景base仍绑定独立target原件");
            for (std::size_t index=0;index<active->expected.steps.size();++index) {
                const auto file=prefix+"scenario-"+std::to_string(static_cast<unsigned>(active->expected.scenario))+"-step-"+std::to_string(index+1)+".wlc";
                const auto bytes=Read(file);
                const auto after=Decode(bytes);
                const auto& step=active->expected.steps[index];
                Must(bytes.size()==step.after_checkpoint_bytes && SHA256::Hash(bytes)==step.after_checkpoint_sha256 &&
                    Receipt(after)==step.receipt,"固定完整after及receipt与指定Plan期望一致");
            }
        }
        BuildOwner();
        AddDecision();
        inputs.defaults.push_back({11,WorldMigrationCapturedRuleSelection{{"ex2-rich-rule",2,702}}});
        inputs.defaults.push_back({12,WorldMigrationCapturedRuleSelection{{"probe-relation",1,203}}});
        BindExecutors();
    }
    Scenario(const Scenario&)=delete;
    Scenario& operator=(const Scenario&)=delete;

    void BuildOwner() {
        const auto initial=Decode(Read("exact-root-2-retained-old-dependency/source.wlc"));
        Good(WorldRuntime::CreateFromCheckpointWithCatalog(initial,TargetInstall(initial,rules),&owner),"正式旧安装从固定首边界恢复");
        const auto& expected=*source.Checkpoint();
        if (expected.address!=initial.address) {
            WorldForkSeed seed;Good(owner->CaptureForkSeed(&seed),"真实源捕获分叉种子");
            std::unique_ptr<WorldRuntime> child;
            Good(owner->CloneForBranch(expected.address,seed,&child),"真实源正式产生异发行地址分支");
            owner.swap(child);
        }
        if (sample.state==ActionState::RUNNING || sample.state==ActionState::WAITING)
            Good(owner->AdvanceLongAction(1,ActionState::RUNNING,std::nullopt,103).error_code,"真实源复现固定缓存RUNNING前缀");
        if (sample.state==ActionState::WAITING)
            Good(owner->AdvanceLongAction(1,ActionState::WAITING,std::nullopt,104).error_code,"真实源复现固定缓存WAITING前缀");
        Must(owner->ExportCheckpoint()==expected && owner->GetCatalogLimits().has_value() &&
            owner->GetDispatchPolicy().value==WorldActionDispatchPolicy::EXACT_ACTION,"实际目录安装、分叉和阶段前缀完整等于EXACT源原件");
        WorldMigrationCapture captured;
        Good(owner->CaptureMigrationBoundary(&captured),"捕获EXACT真实源安装");
        const auto next=captured.DefaultRule(11),seed=captured.DefaultRule(12),old=captured.FindRule(11,{"ex2-rich-rule",1,701});
        Must(captured.DefaultRuleCount()==2 && captured.RuleEntryCount()==3 && next && seed && old &&
            *next->source==RuleImplementationSource{"ex2-rich-rule",2,702} && *seed->source==RuleImplementationSource{"probe-relation",1,203} &&
            next->composition==RuleCompositionPolicy::STRICT && next->budget.max_reaction_rounds==2 && next->budget.max_derived_events==6 &&
            old->composition==RuleCompositionPolicy::MERGE_COMPATIBLE && old->budget.max_reaction_rounds==1 && old->budget.max_derived_events==3 &&
            next->companion_count==1 && next->reaction_count==1 && old->companion_count==1 && old->reaction_count==1,
            "EXACT源真默认v2、seed及旧历史v1的完整组合和预算不被调换");
        rules=Calls{};
    }
    void AddDecision() {
        const auto& cp=*source.Checkpoint();
        const IssuedEntityIdentity entity{cp.entities.at({41}).born.address,41};
        WorldMigrationManualItem item;
        item.key=fixture::Key("rich-fixed-approval");
        if (sample.removed) item.subject=WorldMigrationFieldSelector{entity,1};else item.subject=entity;
        item.reason_kind=WorldMigrationManualReason::MEANING_UNRESOLVED;
        item.reason=sample.removed ? "确认移除旧字段1及保留完整原档" : "确认新增字段及保留旧活动";
        item.responsible_role=fixture::Key("world-author");
        auto reference=fixture::Ref("rich-wmd-approval");
        decision.schema_version=2;decision.plan_schema_version=2;decision.scope_policy_version=2;
        decision.key=reference.key;decision.version=reference.version;
        decision.plan_key=plan.key;decision.plan_version=plan.version;
        decision.source_context=plan.source_context;decision.target_context=plan.target_context;
        decision.item=item;decision.outcome=WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
        decision.conditions={WorldMigrationDecisionSourceField{{entity,0},cp.entities.at({41}).fields.at(0)},
            WorldMigrationDecisionSourceField{{entity,1},cp.entities.at({41}).fields.at(1)},WorldMigrationDecisionDeclarationPreservedBoundary{}};
        item.decision=reference;plan.manual_items.push_back(item);
        Good(WorldMigrationDecisionCodec::ComputePlanScope(plan,&decision.plan_scope_sha256),"实际scope2涵盖完整最终计划");
        Good(WorldMigrationDecisionCodec::Encode(decision,&decision_bytes),"真实WMD2批准文档编码");
        plan.manual_items.front().decision->spec_sha256=SHA256::Hash(decision_bytes);
        Good(WorldMigrationPlanCodec::Encode(plan,&plan_bytes),"完整Plan2绑定实际WMD原字节");
        Good(WorldMigrationDecisionCodec::CheckBinding(decision_bytes,plan,plan.manual_items.front(),cp,target),"WMD2条件及实际两端适用成功");
        WorldMigrationLink bound;
        Good(WorldMigrationLinkBuilder::Build(source,target_segment,plan,&bound),"新增manual后完整计划与固定两端仍绑定");
    }
    void BindExecutors() {
        const auto captured=*source.Checkpoint();
        const auto intended=target;
        const auto fixed=plan;
        inputs.registrations.push_back(ex2::Registration(plan.converter,WorldMigrationGlobalExecutor{[this,captured,intended,fixed](
            const WorldCheckpoint& actual,const WorldMigrationPlanDocument& document,std::optional<WorldCheckpoint>* out,std::string*) {
            ++host.global;
            if (actual!=captured || document!=fixed) return Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            out->emplace(intended);return Code::SUCCESS;
        }}));
        inputs.registrations.push_back(ex2::Registration(plan.recovery,WorldMigrationRecoveryExecutor{[this,captured](
            std::span<const u8> bytes,const WorldMigrationPlanDocument&,std::optional<WorldCheckpoint>* out,std::string* error) {
            ++host.recovery;
            WorldCheckpoint recovered;const auto code=WorldCheckpointCodec::Decode(bytes,&recovered,error);
            if (code!=Code::SUCCESS) return code;
            if (recovered!=captured) return Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            out->emplace(recovered);return Code::SUCCESS;
        }}));
        for (const auto& query:plan.queries) {
            if (std::holds_alternative<WorldMigrationFieldExpectation>(query.subject)) {
                const auto original=execution::QueryExecutor();
                inputs.registrations.push_back(ex2::Registration(query.reference,WorldMigrationQueryExecutor{[this,original](
                    const WorldCheckpoint& a,const WorldCheckpoint& b,const WorldMigrationQuery& q,
                    std::optional<WorldMigrationQueryValue>* out,std::string* error) {
                    ++host.legacy_query;return original.execute(a,b,q,out,error);
                }}));
                continue;
            }
            inputs.registrations.push_back(ex2::Registration(query.reference,WorldMigrationTypedQueryExecutor{[this,captured,intended,fixed_query=query](
                const WorldCheckpoint& a,const WorldCheckpoint& b,const WorldMigrationQuery& q,
                std::optional<WorldMigrationTypedQueryValue>* out,std::string*) {
                ++host.typed_query;
                if (a!=captured || b!=intended || q!=fixed_query) return Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                WorldMigrationTypedQueryValue result;
                if (const auto* definition=std::get_if<WorldMigrationDeclarationExpectation>(&q.subject)) {
                    const auto& cp=definition->boundary==WorldMigrationQueryBoundary::SOURCE_CAPTURE ? a : b;
                    const auto& types=cp.relations.Get()->options.types;const auto found=types.find(definition->type);
                    result.state=found==types.end() ? WorldMigrationQueryState::ABSENT : WorldMigrationQueryState::VALUE;
                    if (found!=types.end()) result.value=found->second;
                } else if (const auto* limits=std::get_if<WorldMigrationLimitsExpectation>(&q.subject)) {
                    const auto& cp=limits->boundary==WorldMigrationQueryBoundary::SOURCE_CAPTURE ? a : b;
                    result.state=WorldMigrationQueryState::VALUE;result.value=cp.relations.Get()->options.limits;
                } else if (std::holds_alternative<WorldMigrationDeclarationPreservedState>(q.subject)) {
                    result.state=WorldMigrationQueryState::PRESERVED;result.value=WorldMigrationPreservedMarker{};
                } else if (const auto* active=std::get_if<WorldMigrationActiveExpectation>(&q.subject)) {
                    ++probe_calls;result.state=WorldMigrationQueryState::VALUE;result.value=active->expected;
                } else return Code::ERR_WORLD_MIGRATION_INVALID;
                out->emplace(result);return Code::SUCCESS;
            }}));
        }
        inputs.decisions.push_back({*plan.manual_items.front().decision,decision_bytes});
    }
};

inline void FillOldPrepared(WorldPreparedMigration* output) {
    auto owner=fixture::Source(true,true);
    WorldMigrationSource source;fixture::Capture(owner->ExportCheckpoint(),&source,true,3,true);
    WorldCheckpoint target;WorldMigrationPlanDocument plan;std::vector<u8> bytes;
    execution::Plan(source,&target,&plan,&bytes);
    auto inputs=execution::Inputs(plan);
    execution::AddDecision(*source.Checkpoint(),target,&plan,&inputs,&bytes);
    Good(WorldMigrationExecution::Prepare(*owner,source,bytes,inputs,output),"建立真实非空旧Prepared");
    Must(output->HasValue() && !output->SourceCheckpoint()->entities.empty() && !output->SourceCheckpoint()->active_actions.empty(),
        "旧Prepared有实体、活动及完整原字节");
}
}
