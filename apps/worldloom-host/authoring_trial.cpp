#include "../worldloom-runtime/presentation_assets.hpp"
#include "trial_measurements.hpp"
#include "event_causes.hpp"
#include "canvas_window.hpp"
#include "world_reads.hpp"
#include "../worldloom-runtime/relation_routes.hpp"
#include <worldloom/core/operation_progress.hpp>
#include "authoring_trial.hpp"
#include "authoring_schema.hpp"
#include <worldloom/core/service_operations.hpp>
#include "studio_support.hpp"
#include "../worldloom-runtime/runtime_support.hpp"
#include "authoring_package.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_source.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <limits>
#include <map>
#include <variant>

namespace worldloom::apps {
namespace authoring {
namespace {

using namespace core;
using namespace kernel;
using sub_detail::DecI64;
using sub_detail::DecU64;
using sub_detail::ReadU64Json;
using common_detail::ReadString;
using common_detail::ReadBool;

TrialResult Fail(int status, std::string message, std::string code = "invalid_edit", Value details = {}) {
    return {status, std::move(details), std::move(message), std::move(code)};
}

TrialResult Rejected(const std::string& error) {
    constexpr std::string_view conflict = "conflict: ";
    if (error.starts_with(conflict)) return Fail(409, error.substr(conflict.size()), "edit_conflict");
    return Fail(400, error.empty() ? "世界未接受这项编辑" : error);
}

// A revision of the running world advances continuously. Bind edits to the
// definition and compare only the actual objects they touch during adoption.
Value DefinitionIdentity(const HostedWorldSession& source) {
    Value::Object lock;
    if (source.dependency_lock)
        for (const auto& [package, digest] : *source.dependency_lock) lock.emplace_back(package, Value(digest));
    std::string schema;
    if (source.runtime) {
        Value::Array fields, rules;
        for (const auto& [_, field] : source.field_defs) fields.push_back(field.ToValue());
        for (const auto& rule : source.rules) rules.push_back(rule.ToValue());
        if (source.gameplay) rules.push_back(source.gameplay->source);
        if (!source.views.empty()) rules.emplace_back(source.views);
        if (std::holds_alternative<Value::Object>(source.application.data)) rules.push_back(source.application);
        std::string json;
        if (SerializeCanonicalJson(Value(Value::Array{Value(std::move(fields)), Value(std::move(rules))}), json) ==
            JsonError::NONE) schema = Sha256::HashPrefixedHex(json);
    }
    return common_detail::MakeObject({
        {"schema", Value(schema)},
        {"world", Value(source.world_key)}, {"template", Value(source.template_id)},
        {"version", Value(FormatRevisionU64(source.ActiveRuntime()->GetDefinitionVersion()))},
        {"package", Value(source.package_id)}, {"content", Value(source.package_content_id)},
        {"parameters", source.package_params}, {"dependencies", common_detail::MakeObject(std::move(lock))},
        {"release",source.ActiveRelease() ? source.ActiveRelease()->ToValue() : Value{}}});
}

std::unique_ptr<HostedWorldSession> CopyBindings(const HostedWorldSession& source) {
    auto copy = std::make_unique<HostedWorldSession>();
    copy->title=source.title;
    copy->summary=source.summary;
    copy->domain=source.domain;
    copy->domain_label=source.domain_label;
    copy->template_id=source.template_id;
    copy->categories=source.categories;
    copy->play_seats=source.play_seats;
    if (source.subsystems) {
        copy->subsystems=std::make_unique<HostWorldDomainSubsystems>();
        copy->subsystems->CopyCognition(*source.subsystems);
    }
    copy->role_signals=source.role_signals;
    copy->presentation_events=source.presentation_events;
    copy->role_activity=source.role_activity;
    copy->last_turn=source.last_turn;
    copy->next_action_req_seq=source.next_action_req_seq;
    copy->world_key = source.world_key;
    copy->world_id = source.world_id;
    copy->branch_id = source.branch_id;
    copy->numeric_world_id = source.numeric_world_id;
    copy->numeric_branch_id = source.numeric_branch_id;
    copy->package_id = source.package_id;
    copy->package_content_id = source.package_content_id;
    copy->package_params = source.package_params;
    copy->dependency_lock = source.dependency_lock;
    copy->authored_opening=source.authored_opening;
    copy->workbench_release_ref=source.workbench_release_ref;
    copy->adopted_release=source.adopted_release;
    copy->field_defs = source.field_defs;
    copy->rules = source.rules;
    copy->action_terms=source.action_terms;
    copy->gameplay = source.gameplay;
    copy->views = source.views;
    copy->native_extensions=source.native_extensions;
    copy->application = source.application;
    copy->relation_types = source.relation_types;
    copy->entity_labels = source.entity_labels;
    copy->rule_bridge = source.rule_bridge ? source.rule_bridge->Clone() : std::make_shared<HostRuleRuntimeBridge>();
    return copy;
}

struct Draft {
    bool active{};
    bool original_opening{};
    Value definition;
    Value::Array batches,receipts,deliveries;
    std::size_t cursor{};

    bool Read(const package::CommonDraftRecord& record) {
        const auto* doc = Member(record.content.value, "instance_edits");
        if (!doc || !ReadBool(*doc, "active", active)) return false;
        (void)ReadBool(*doc, "original_opening", original_opening);
        if (const auto* history=Member(*doc,"receipts")) {
            const auto* items=std::get_if<Value::Array>(&history->data);
            if (!items || items->size()>256) return false;
            receipts=*items;
        }
        if (const auto* inbox=Member(*doc,"deliveries")) {
            const auto* records=std::get_if<Value::Array>(&inbox->data);
            if (!records) return false;
            for (const auto& item:*records) {
                u64 batch{};
                if (authoring_schema::Str(item,"offer_id").empty() || authoring_schema::Str(item,"plan_id").empty() ||
                    !ReadU64Json(item,"batch",batch) || !batch || (!active && Pending(item))) return false;
            }
            deliveries=*records;
        }
        if (!active) return true;
        const auto* binding = Member(*doc, "definition");
        const auto* history = Member(*doc, "batches");
        const auto* rows = history ? std::get_if<Value::Array>(&history->data) : nullptr;
        std::uint64_t count = 0;
        if (!binding || !rows || !ReadU64Json(*doc, "cursor", count) || count > rows->size()) return false;
        for (const auto& row : *rows) {
            const auto* batch = std::get_if<Value::Array>(&row.data);
            if (!batch || batch->empty()) return false;
            for (const auto& edit : *batch)
                if (!Member(edit, "edit") || !Member(edit, "before")) return false;
        }
        definition = *binding;
        batches = *rows;
        cursor = static_cast<std::size_t>(count);
        return true;
    }

    static bool Pending(const Value& record) {
        const auto state=authoring_schema::Str(record,"state");
        return state=="staged" || state=="undone";
    }

    const Value* Delivery(std::string_view id) const {
        for (auto it=deliveries.rbegin();it!=deliveries.rend();++it)
            if (authoring_schema::Str(*it,"offer_id")==id) return &*it;
        return nullptr;
    }

    void AdvanceDeliveries(std::string_view operation,const std::string& updated,
                           const HostedWorldSession& scene) {
        for (auto& record:deliveries) {
            if (!Pending(record)) continue;
            u64 number{};
            if (!ReadU64Json(record,"batch",number)) continue;
            const auto previous=authoring_schema::Str(record,"state");
            auto state=previous;
            if (operation=="discard") state="discarded";
            else if (operation=="apply") state=number<=cursor?"applied":"excluded";
            else if (operation=="edit" && previous=="undone") state="superseded";
            else state=number<=cursor?"staged":"undone";
            if (state==previous) continue;
            auto& fields=std::get<Value::Object>(record.data);
            studio_detail::UpsertField(fields,"state",Value(state));
            studio_detail::UpsertField(fields,"revision",Value(updated));
            studio_detail::UpsertField(fields,"updated_at",Value(CurrentIso8601Utc()));
            if (state=="applied") {
                const auto* runtime=scene.ActiveRuntime();
                fields.emplace_back("runtime_revision",DecU64(runtime->GetRevision()));
                fields.emplace_back("world_time",DecI64(runtime->GetWorldTime()));
            }
        }
    }

    bool Place(const Value& source,const std::string& revision) {
        const auto id=authoring_schema::Str(source,"offer_id");
        const auto* prior=Delivery(id);
        if (prior && (Pending(*prior) || authoring_schema::Str(*prior,"state")=="applied")) return false;
        if (prior) std::erase_if(deliveries,[&](const auto& item){return authoring_schema::Str(item,"offer_id")==id;});
        auto record=std::get<Value::Object>(source.data);
        record.emplace_back("state",Value("staged"));
        record.emplace_back("batch",DecU64(cursor));
        record.emplace_back("staged_revision",Value(revision));
        record.emplace_back("revision",Value(revision));
        record.emplace_back("updated_at",Value(CurrentIso8601Utc()));
        deliveries.emplace_back(std::move(record));
        return true;
    }

    Value Save(bool with_receipts=true) const {
        Value::Object result{{"active",Value(active)}};
        if (with_receipts && !receipts.empty()) result.emplace_back("receipts",Value(receipts));
        if (with_receipts && !deliveries.empty()) result.emplace_back("deliveries",Value(deliveries));
        if (original_opening) result.emplace_back("original_opening",Value(true));
        if (active) {
            result.emplace_back("definition",definition);
            result.emplace_back("cursor",DecU64(cursor));
            result.emplace_back("batches",Value(batches));
        }
        return Value(std::move(result));
    }

    std::string ConfirmationId() const {
        if (!active) return {};
        std::string json;
        if (SerializeCanonicalJson(Save(false),json,nullptr,runtime_detail::HostJsonLimits()) != JsonError::NONE) return {};
        return Sha256::HashPrefixedHex(json);
    }

    bool ChangesStructure() const {
        for (std::size_t i=0;i<cursor;++i) for (const auto& row:std::get<Value::Array>(batches[i].data)) {
            std::string kind;
            if (ReadString(*Member(row,"edit"),"kind",kind) && kind=="definition") return true;
        }
        return false;
    }

    Value DefinitionSummaries() const {
        Value::Array items;
        for (std::size_t i=0;i<cursor;++i) for (const auto& row:std::get<Value::Array>(batches[i].data)) {
            const auto* summary=Member(*Member(row,"before"),"summary");
            items.emplace_back(summary ? *summary : Value{});
        }
        return Value(std::move(items));
    }

    Value Changes() const {
        Value::Array changes;
        for (std::size_t i = 0; i < cursor; ++i)
            for (const auto& row : std::get<Value::Array>(batches[i].data))
                changes.push_back(*Member(row, "edit"));
        return Value(std::move(changes));
    }
};

} // namespace

Value ExactValue(const PropertyValue& value) {
    if (const auto* real = std::get_if<f64>(&value.StorageValue()))
        return Value(Value::Object{{"real_bits", Value(std::to_string(std::bit_cast<u64>(*real)))}});
    return sub_detail::PropToJson(value);
}

bool MatchOrCapture(Value& before, Value current, std::string& error) {
    if (std::holds_alternative<std::monostate>(before.data)) before = std::move(current);
    else if (before != current && (DefinitionId(before).empty() || DefinitionId(before)!=DefinitionId(current))) {
        error = "conflict: 原世界的对应属性已改变，请核对当前值后重新编辑";
        return false;
    }
    return true;
}

namespace {
bool ApplyField(HostedWorldSession& scene, const Value& edit, Value& before, std::string& error) {
    u64 id{}, fid{};
    const auto* value = Member(edit, "value");
    if (!scene.runtime || !value || !ReadU64Json(edit, "entity_id", id) || !ReadU64Json(edit, "field_id", fid) ||
        !id || !fid || fid > (std::numeric_limits<u32>::max)()) {
        error = "请选择可编辑的对象和属性";
        return false;
    }
    const auto scope=reading::Text(edit,"scope");
    if (Member(edit,"scope") && scope!="instance" && scope!="opening") {
        error="属性改动的范围应为 instance 或 opening";
        return false;
    }
    if (id>=population::first_identity || Member(edit,"birth_id")) {
        const auto state=scene.runtime->Snapshot();
        const auto found=state.entities.find(PersistentIdentity{id});
        const auto birth=reading::Text(edit,"birth_id");
        if (scope!="instance" || birth.empty() || found==state.entities.end() ||
            population::Retired(found->second) || population::BirthId(found->second)!=birth) {
            error="conflict: 请从原世界选择同一出生记录的在场对象，独立试运行产生的对象只能通过出生法则调整";
            return false;
        }
    }
    const auto spec = scene.field_defs.find(static_cast<u32>(fid));
    const auto old = scene.runtime->ReadField({id}, static_cast<u32>(fid));
    const auto label = scene.entity_labels.find({id});
    if (spec == scene.field_defs.end() || !old || (label != scene.entity_labels.end() && label->second.retired)) {
        error = "conflict: 对象或字段已不存在";
        return false;
    }
    Value::Array prior{ExactValue(*old)};
    if (scope=="instance") {
        prior.emplace_back(scene.world_key);
        if (Member(edit,"birth_id")) prior.push_back(*Member(edit,"birth_id"));
    }
    if (!MatchOrCapture(before,Value(std::move(prior)),error)) return false;
    const auto& descriptor = spec->second;
    const auto& kind = descriptor.kind;
    std::string raw;
    if (kind == "text") {
        if (!ReadString(edit, "value", raw)) { error = "该属性需要文本"; return false; }
    } else if (kind == "bool") {
        bool enabled = false;
        if (!ReadBool(edit, "value", enabled)) { error = "该属性需要布尔值"; return false; }
        raw = enabled ? "true" : "false";
    } else {
        const auto* decimal = std::get_if<Decimal>(&value->data);
        double n{};
        i64 integer{};
        if ((kind == "real" && !decimal) || !sub_detail::ReadF64Json(edit, "value", n) ||
            (kind == "int" && !sub_detail::ReadI64Json(edit, "value", integer)) ||
            (kind != "int" && kind != "real") ||
            (descriptor.min_val && n < *descriptor.min_val) || (descriptor.max_val && n > *descriptor.max_val)) {
            error = "数值不符合该属性的类型或范围";
            return false;
        }
        raw = kind == "int" ? std::to_string(integer) : decimal->text;
    }
    ActionRequest req;
    req.address = scene.runtime->GetAddress();
    req.actor = {id};
    req.rule_id = AuthorMutationRule;
    req.parameters = "set:" + std::to_string(fid) + ":" + kind + ":" + sub_detail::HexEncode(raw);
    const auto opening=scene.runtime->Snapshot();
    const auto receipt = scene.runtime->SubmitAction(req);
    if (!receipt.Succeeded() || receipt.state != ActionState::COMPLETED) {
        error = receipt.reason;
        return false;
    }
    PlayerRuntime::RecordSnapshotTransitionLocked(scene,opening,scene.runtime->Snapshot(),receipt.action_id,
        req.rule_id,req.actor,{},"author",false);
    if (const auto log=scene.event_audits.find(receipt.revision);log!=scene.event_audits.end()) {
        auto& item=log->second;
        item.rule_title=scope=="instance"?"实例属性编辑":"开局属性编辑";
        item.summary=item.rule_title+" · "+descriptor.name+" · r"+std::to_string(receipt.revision);
    }
    return true;
}

bool RuleAmount(std::string_view text, i64& n) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, n);
    return result.ec == std::errc{} && result.ptr == end;
}

bool ApplyRuleAmount(HostedWorldSession& scene, const Value& edit, Value& before, std::string& error) {
    u64 rule_id{}, index{};
    i64 amount{};
    if (!scene.runtime || !ReadU64Json(edit, "rule_id", rule_id) || !ReadU64Json(edit, "op_index", index) ||
        !sub_detail::ReadI64Json(edit, "amount", amount)) {
        error = "请选择一条法则和要修改的整数常量";
        return false;
    }
    auto rule = std::find_if(scene.rules.begin(), scene.rules.end(), [&](const auto& r) { return r.rule_id == rule_id; });
    if (rule == scene.rules.end() || rule_id == AuthorMutationRule || (rule->mode != "immediate" && !rule->Timed()) ||
        rule->engine_kind != "declarative" || index >= rule->ops.size()) {
        error = "这条法则或操作无法在这里修改";
        return false;
    }
    auto& operation = rule->ops[static_cast<std::size_t>(index)];
    i64 previous{};
    if ((operation.op != "add" && operation.op != "set" && operation.op != "cycle" && operation.op != "when") ||
        !RuleAmount(operation.amount_expr, previous)) {
        error = "这里仅支持修改声明式法则中的整数常量";
        return false;
    }
    if (operation.op == "cycle" && (operation.threshold <= 0 || amount % operation.threshold == 0)) {
        error = "周期法则需要非零相位变化";
        return false;
    }
    if (!MatchOrCapture(before, rule->ToValue(), error)) return false;
    bool pinned=false;
    std::shared_ptr<const HostRuleSpec> terms;
    if (rule->Timed()) for (const auto& item:scene.runtime->ActiveActions()) {
        if (item.request.rule_id!=rule_id) continue;
        pinned=true;
        if (scene.action_terms.contains(item.action_id)) continue;
        if (!terms) terms=std::make_shared<const HostRuleSpec>(*rule);
        scene.action_terms.emplace(item.action_id,terms);
    }
    operation.amount_expr = std::to_string(amount);
    if (pinned) {
        auto next=studio_detail::PrepareUpdatedRuntime(scene,false,&error);
        if (!next) return false;
        scene.runtime=std::move(next);
        return true;
    }
    const auto def = BuildExecutableRuleDefinition(*rule, scene.rule_bridge);
    if (scene.runtime->RegisterRuleSet(rule_id, def) != ErrorCode::SUCCESS) {
        error = "该法则正在使用或无法重新绑定";
        return false;
    }
    return true;
}

bool CanBind(const HostedWorldSession& scene) {
    if (!scene.runtime) return false;
    const auto it=std::find_if(scene.rules.begin(),scene.rules.end(),[](const auto& r){return r.IsAdvance();});
    return it==scene.rules.end() ? scene.domain=="custom" :
        it->mode=="immediate" && it->engine_kind=="declarative";
}

bool ApplyStepEdit(HostedWorldSession& scene,const Value& edit,bool clock,Value& before,std::string& error) {
    const auto* value=Member(edit,"value");
    auto rule=std::find_if(scene.rules.begin(),scene.rules.end(),[](const auto& r){return r.IsAdvance();});
    const bool create=rule==scene.rules.end();
    if (!CanBind(scene) || !value || (create && clock)) {
        error="请先在普通蓝图中定义每步计算，再设置时钟";
        return false;
    }
    if (!MatchOrCapture(before,create ? Value(false) : rule->ToValue(),error)) return false;
    auto candidate=create ? HostRuleSpec::Advance(HostRuleSpec::Allocate(scene.rules),"advance","推进一步") : *rule;
    const package::native::Scope native_scope(scene.native_extensions);
    if (clock ? !candidate.SetInterval(*value,error) : !candidate.BindComputation(*value,error)) return false;
    std::set<u64> entities;
    for (const auto& [id,label] : scene.entity_labels) if (!label.retired) entities.insert(id.value);
    if (!candidate.CheckComputation(scene.field_defs,entities,error)) return false;
    if (candidate.calculation) {
        ActionSnapshot boundary;
        static_cast<WorldSnapshot&>(boundary)=scene.runtime->Snapshot();
        ActionEvaluation effects;
        if (!computation::Evaluate(*candidate.calculation->program,boundary,effects,error,nullptr,candidate.timeline.get())) return false;
    }
    const auto def=BuildExecutableRuleDefinition(candidate,scene.rule_bridge);
    if (scene.runtime->RegisterRuleSet(candidate.rule_id,def)!=ErrorCode::SUCCESS) {
        error="该法则正在使用或无法重新绑定计算模型";
        return false;
    }
    if (create) scene.rules.insert(scene.rules.begin(),std::move(candidate));
    else *rule=std::move(candidate);
    return true;
}

bool ApplyEdit(HostedWorldSession& scene, const package::LoadedWorldPackage* pkg, const WorldCheckpoint* base, const Value& edit,
               Value& before, std::string& error) {
    std::string kind;
    if (ReadString(edit, "kind", kind)) {
        if (pkg && scene.definition_session) return authoring_package::ApplyEdit(scene, pkg, base, edit, before, error);
        if (kind=="definition") return ApplyDefinition(scene,edit,before,error);
        if (kind == "field") {
            if (base && Member(edit,"birth_id")) {
                u64 number{};
                if (!ReadU64Json(edit,"entity_id",number)) {error="缺少对象编号";return false;}
                const auto prior=base->entities.find(PersistentIdentity{number});
                if (prior==base->entities.end() || population::BirthId(prior->second)!=reading::Text(edit,"birth_id")) {
                    error="conflict: 该对象不属于试运行开始时的原世界，请编辑产生它的法则";
                    return false;
                }
            }
            return ApplyField(scene,edit,before,error);
        }
        if (kind == "rule_amount") return ApplyRuleAmount(scene, edit, before, error);
        if (kind=="computation" || kind=="clock") return ApplyStepEdit(scene,edit,kind=="clock",before,error);
    }
    error = "请选择当前作品支持的编辑类型";
    return false;
}

bool Replay(Trial& trial, const Draft& draft, const package::LoadedWorldPackage* pkg, std::string& error,
            bool track_opening) {
    for (std::size_t i = 0; i < draft.cursor; ++i) {
        Value::Array patches;
        for (const auto& row : std::get<Value::Array>(draft.batches[i].data)) {
            auto before = *Member(row, "before");
            const auto& edit=*Member(row,"edit");
            if (!ApplyEdit(*trial.scene,pkg,trial.base.get(),edit,before,error)) return false;
            std::string kind;
            if (track_opening && ReadString(edit,"kind",kind) && kind!="definition") patches.push_back(edit);
        }
        if (!patches.empty() && !authoring_source::ApplyEdits(trial.scene->authored_opening,patches,error)) return false;
        if (trial.scene->runtime && trial.scene->rule_bridge &&
            !trial.scene->rule_bridge->AcceptState(*trial.scene->runtime,error)) return false;
    }
    return true;
}

bool MatchesProposal(const HostedWorldSession& scene, const package::LoadedWorldPackage* pkg, const Value& edit) {
    const auto* expected = Member(edit, "expected");
    if (!expected) return true;
    std::string kind;
    if (!ReadString(edit, "kind", kind)) return false;
    if (pkg && scene.definition_session) return authoring_package::MatchesProposal(scene, pkg, edit);
    if (kind=="definition") return scene.runtime && std::holds_alternative<std::string>(expected->data);
    if (kind=="clock" && scene.runtime) {
        u64 ms{};
        if (!ReadU64Json(edit,"expected",ms)) return false;
        for (const auto& rule : scene.rules) if (rule.IsAdvance()) return rule.interval_ms==ms;
        return ms==0;
    }
    if (kind=="computation" && scene.runtime) {
        for (const auto& rule : scene.rules) if (rule.IsAdvance()) {
            if (!rule.calculation) return std::holds_alternative<std::monostate>(expected->data);
            std::string current,requested;
            return SerializeCanonicalJson(rule.calculation->graph,current)==JsonError::NONE &&
                SerializeCanonicalJson(*expected,requested)==JsonError::NONE && current==requested;
        }
        return CanBind(scene) && std::holds_alternative<std::monostate>(expected->data);
    }
    u64 id{}, fid{};
    if (kind == "field" && scene.runtime && ReadU64Json(edit, "entity_id", id) &&
        ReadU64Json(edit, "field_id", fid) && fid <= (std::numeric_limits<u32>::max)()) {
        const auto current = scene.runtime->ReadField({id}, static_cast<u32>(fid));
        return current && authoring_pipeline::EditorValue(*current) == *expected;
    }
    if (kind == "rule_amount" && scene.runtime && ReadU64Json(edit, "rule_id", id)) {
        for (const auto& rule : scene.rules) {
            if (rule.rule_id != id) continue;
            std::string json;
            return SerializeCanonicalJson(authoring_pipeline::EditorRule(rule), json) == JsonError::NONE &&
                   *expected == Value(std::move(json));
        }
    }
    return false;
}

bool Append(Trial& trial, Draft& draft, const Value& input, const package::LoadedWorldPackage* pkg, std::string& error) {
    const auto* edits = Member(input, "edits");
    const auto* list = edits ? std::get_if<Value::Array>(&edits->data) : nullptr;
    if (!list || list->empty()) { error = "请先选择要修改的内容"; return false; }
    // Proposals read a single state, even when several edits touch the same rule.
    for (const auto& edit : *list) {
        std::string kind;
        if (ReadString(edit,"kind",kind) && kind=="definition" && list->size()!=1)
        {
            error="请将完整定义作为一批单独的编辑提交";
            return false;
        }
        if (!MatchesProposal(*trial.scene, pkg, edit)) {
            error = "conflict: 提案依据的原值已改变，请核对当前内容后重新生成";
            return false;
        }
    }
    Value::Array batch;
    for (const auto& edit : *list) {
        Value before;
        if (!ApplyEdit(*trial.scene, pkg, trial.base.get(), edit, before, error)) return false;
        batch.emplace_back(Value::Object{{"edit", edit}, {"before", std::move(before)}});
    }
    if (trial.scene->runtime && trial.scene->rule_bridge &&
        !trial.scene->rule_bridge->AcceptState(*trial.scene->runtime,error)) return false;
    draft.batches.resize(draft.cursor);
    draft.batches.emplace_back(std::move(batch));
    ++draft.cursor;
    return true;
}

// Fixed outputs feed trend curves. Other state uses sparse writes, membership
// deltas and the exact creation and closure boundaries of relation facts.
struct BlueprintTrace {
    std::map<std::pair<u64, u32>, Value::Array> tracks;
    Value::Array steps;

    Value::Array frames;
    std::map<std::pair<u64,u32>,PropertyValue> previous;
    std::set<u64> alive,dormant;
    WorldTime beginning{};
    Revision first_revision{};
    std::map<std::string,std::string> role_rounds;

    void RecordFrame(const HostedWorldSession& session,u64 index) {
        const auto snapshot=session.ActiveRuntime()->Snapshot();
        Value::Object frame{{"time",DecI64(snapshot.time)},{"revision",Value(std::to_string(snapshot.revision))}};
        if (session.Timeline()) frame.emplace_back("local_times",session.LocalTimes(snapshot.time));
        Value::Array intents;
        if (session.gameplay) for (const auto& [role,activity]:session.role_activity) {
            const auto* spec=session.gameplay->Find(role);
            std::string round;
            if (!spec || !common_detail::ReadString(activity,"round",round) || role_rounds[role]==round) continue;
            role_rounds[role]=round;
            if (!index) continue;
            const auto* raw=Member(activity,"considered");
            const auto* choices=raw?std::get_if<Value::Array>(&raw->data):nullptr;
            if (!choices || choices->empty()) continue;
            const auto& decision=choices->back();
            if (!Member(decision,"action")) continue;
            Value::Object turn{{"role",Value(spec->title)},{"round",Value(round)}};
            for (const auto* key:{"state","from_revision","settled_from","world_time","position"})
                if (const auto* value=Member(activity,key)) turn.emplace_back(key,*value);
            for (const auto* key:{"action_title","title","message","action_id"})
                if (const auto* value=Member(decision,key)) turn.emplace_back(key,*value);
            intents.emplace_back(std::move(turn));
        }
        if (!intents.empty()) frame.emplace_back("intents",Value(std::move(intents)));
        if (!index) {
            beginning=snapshot.time;
            first_revision=snapshot.revision;
        }
        Value::Array changed,removed,resumed,suspended;
        std::set<u64> born,active,folded;
        std::map<std::pair<u64,u32>,PropertyValue> current;
        for (const auto& [identity,item]:snapshot.entities) {
            if (population::Dormant(item)) {
                folded.insert(identity.value);
                if (alive.contains(identity.value)) suspended.push_back(DecU64(identity.value));
                continue;
            }
            if (population::Retired(item)) continue;
            const auto meta=session.entity_labels.find(identity);
            if (meta!=session.entity_labels.end() && meta->second.retired) continue;
            const auto id=identity.value;
            active.insert(id);
            if (index && !alive.contains(id)) {
                born.insert(id);
                if (dormant.contains(id)) resumed.push_back(DecU64(id));
            }
            for (const auto& [field,value]:item.fields) {
                if (population::Internal(field)) continue;
                const auto slot=std::make_pair(id,field);
                if (tracks.contains(slot)) continue;
                current.emplace(slot,value);
                if (!index || born.contains(id)) continue;
                const auto prior=previous.find(slot);
                if (prior==previous.end() || prior->second!=value)
                    changed.emplace_back(Value::Array{DecU64(id),DecU64(field),authoring_pipeline::EditorValue(value)});
            }
        }
        if (!born.empty()) {
            auto data=authoring_pipeline::Entities(session,snapshot,&born);
            frame.emplace_back("created",std::move(data));
        }
        for (const auto id:alive) if (!active.contains(id)) removed.push_back(DecU64(id));
        for (const auto& [slot,_]:previous)
            if (active.contains(slot.first) && !current.contains(slot))
                changed.emplace_back(Value::Array{DecU64(slot.first),DecU64(slot.second)});
        previous.swap(current);
        alive.swap(active);
        dormant.swap(folded);
        if (!resumed.empty()) frame.emplace_back("resumed",Value(std::move(resumed)));
        if (!suspended.empty()) frame.emplace_back("suspended",Value(std::move(suspended)));
        if (!removed.empty()) frame.emplace_back("retired",Value(std::move(removed)));
        if (!changed.empty()) frame.emplace_back("writes",Value(std::move(changed)));
        frames.emplace_back(std::move(frame));
    }

    Value RelationHistory(const HostedWorldSession& session) const {
        Value::Array intervals;
        const auto state=session.ActiveRuntime()->Snapshot();
        if (const auto* graph=state.relations.Get()) for (const auto& [id,fact]:graph->facts) {
            if (fact.created.revision<=first_revision && ((fact.closed && fact.closed->revision<=first_revision) ||
                (fact.spec.planned_end && *fact.spec.planned_end<=beginning))) continue;
            u64 from{},to{};
            for (const auto& endpoint:fact.spec.endpoints) {
                if (endpoint.role_id==1) from=endpoint.entity.value;
                if (endpoint.role_id==2) to=endpoint.entity.value;
            }
            if (!from || !to) continue;
            Value::Object link{{"relation_id",Value(std::to_string(id.value))},
                {"from",DecU64(from)},{"to",DecU64(to)},{"label",Value(blueprint_play::RelationLabel(session,fact))},
                {"created_revision",Value(std::to_string(fact.created.revision))},{"created_at",DecI64(fact.created.time)}};
            if (fact.closed) link.emplace_back("closed_revision",Value(std::to_string(fact.closed->revision)));
            RelationTerm::Describe(link,fact,state.time,state.relations.Get());
            intervals.emplace_back(std::move(link));
        }
        return Value(std::move(intervals));
    }

    void Start(const HostedWorldSession& session) {
        for (const auto& rule : session.rules) {
            if (!rule.IsAdvance()) continue;
            if (rule.calculation) {
                const auto* bindings=Member(rule.calculation->graph,"bindings");
                for (const auto& binding : std::get<Value::Array>(bindings->data)) {
                    u64 entity{},field{};
                    if (ReadU64Json(binding,"entity",entity) && ReadU64Json(binding,"field",field))
                        tracks.try_emplace(std::make_pair(entity,static_cast<u32>(field)));
                }
            }
            for (const auto& op : rule.ops) {
                i64 id{};
                const auto selector = std::string_view(op.selector);
                if (selector.starts_with("entity:") && sub_detail::ParseI64Text(selector.substr(7),id) && id > 0)
                    tracks.try_emplace(std::make_pair(static_cast<u64>(id),op.field_id));
            }
        }
        Sample(session, 0);
    }

    void Sample(const HostedWorldSession& session, u64 index) {
        RecordFrame(session,index);
        steps.emplace_back(DecU64(index));
        for (auto& [target, values] : tracks) {
            const auto value = session.ActiveRuntime()->ReadField({target.first}, target.second);
            values.push_back(value ? authoring_pipeline::EditorValue(*value) : Value{});
        }
    }

    Value Finish(const HostedWorldSession& session) {
        Value::Array rows;
        for (auto& [target, values] : tracks)
            rows.emplace_back(Value::Object{{"entity_id",DecU64(target.first)}, {"field_id",DecU64(target.second)},
                                            {"values",Value(std::move(values))}});
        return Value(Value::Object{{"steps",Value(std::move(steps))}, {"tracks",Value(std::move(rows))},
            {"frames",Value(std::move(frames))},{"intervals",RelationHistory(session)}});
    }
};

bool Simulate(HostedWorldSession& session, const CommonSnapshotRef&, const Value& request,
              bool act, std::string& error, BlueprintTrace* trace = nullptr,
              const std::atomic_bool* cancelled = nullptr,u64* advanced = nullptr,Measurements* measurements=nullptr,
              Value::Array* outcomes=nullptr) {
    u64 steps = 1;
    if (!act && Member(request, "steps") &&
        (!ReadU64Json(request, "steps", steps) || steps < 1 || steps > 1000)) {
        error = "单次可以推进 1 到 1000 步";
        return false;
    }
    if (session.definition_session && !session.generic_shared) {
        error="世界包未绑定行动环境";
        return false;
    }
    if (const auto* turns=Member(request,"trial_inputs")) {
        const auto* commands=std::get_if<Value::Array>(&turns->data);
        if (!commands || commands->empty() || commands->size()>1000) {
            error="请提供 1 至 1000 项行动或时间推进";
            return false;
        }
        return authoring_pipeline::ReplayInputs(session,*commands,runtime_detail::SubmitSessionAction,error,
            outcomes,[&](const HostedWorldSession&,u64 completed){
                core::OperationProgress::Report("独立行动序列",completed,commands->size());
                if (advanced) ++*advanced;
            },cancelled);
    }
    Value::Object input;
    if (act && Member(request,"cancel_action")) {
        if (Member(request,"rule_id") || Member(request,"actor") || Member(request,"target") || Member(request,"parameters")) {
            error="请单独指定要取消的行动编号";
            return false;
        }
        input={{"op",Value("cancel")},{"action_id",*Member(request,"cancel_action")}};
    } else if (act) {
        for (const auto* k : {"rule_id", "actor", "target", "parameters"})
            if (const auto* v = Member(request, k)) input.emplace_back(k, *v);
    } else {
        input={{"op",Value("step")}};
    }
    if (trace) trace->Start(session);
    u64 index{};
    return authoring_pipeline::ReplayInputs(session,Value::Array(static_cast<std::size_t>(steps),Value(std::move(input))),
        [&](HostedWorldSession& trial,const ActionRequest& action) {
            if (cancelled && cancelled->load()) return ActionReceipt{};
            return runtime_detail::SubmitSessionAction(trial,action);
        },error,outcomes,[&](const HostedWorldSession& trial,u64 completed) {
            index=completed;
            core::OperationProgress::Report("试运行步数",completed,steps);
            if (advanced) ++*advanced;
            if (measurements) measurements->OnStep(trial,index);
            if (trace && index * 64 / steps != (index - 1) * 64 / steps) trace->Sample(trial,index);
        },cancelled);
}

Value Describe(const HostedWorldSession& session, const Draft& draft, const CommonSnapshotRef& head,
               Revision source_revision, const Value& request, bool can_apply, const package::LoadedWorldPackage* pkg) {
    const auto* runtime = session.ActiveRuntime();
    Value::Object result{
        {"ok", Value(true)}, {"world_key", Value(session.world_key)},
        {"draft_id", Value(head.revision == "0" ? "" : head.resource.id)}, {"revision", Value(head.revision)},
        {"source_revision", DecU64(source_revision)}, {"world_time", DecI64(runtime->GetWorldTime())},
        {"runtime_revision", DecU64(runtime->GetRevision())}, {"mode", Value(draft.active ? "trial" : "source")},
        {"confirmation_id", Value(draft.ConfirmationId())},
        {"can_apply", Value(can_apply)}, {"can_undo", Value(draft.cursor > 0)},
        {"can_redo", Value(draft.cursor < draft.batches.size())}};
    if (reading::Text(request,"detail")=="summary") {
        result.emplace_back("batches",DecU64(draft.cursor));
        return Value(std::move(result));
    }
    result.emplace_back("changes",draft.Changes());
    Value::Array fields, rules;
    if (session.definition_session) {
        authoring_package::Describe(session, pkg, request, result);
        if (session.ObjectPackage()) {
            for (const auto& [_,field]:session.field_defs) fields.push_back(field.ToValue());
            for (const auto& action:session.rules) {
                auto spec=authoring_pipeline::EditorRule(action);
                std::get<Value::Object>(spec.data).emplace_back("uses_target",Value(action.require_target));
                rules.push_back(std::move(spec));
            }
            if (session.gameplay) result.emplace_back("gameplay",session.gameplay->source);
            if (session.native_extensions) session.native_extensions->Write(result);
    if (!session.views.empty()) {
        result.emplace_back("views",Value(session.views));
        result.emplace_back("surfaces",presentation::Surfaces(session.native_extensions));
    }
            if (std::holds_alternative<Value::Object>(session.application.data)) result.emplace_back("application",session.application);
            result.emplace_back("agents",blueprint_play::RoleActivity(session));
        }
        if (!session.clock_error.empty()) result.emplace_back("clock_error",Value(session.clock_error));
    } else {
        result.emplace_back("pending",runtime_detail::PendingActions(session));
        result.emplace_back("agents",blueprint_play::RoleActivity(session));
        result.emplace_back("can_bind_computation",Value(CanBind(session)));
        if (const auto timeline=session.Timeline()) {
            result.emplace_back("time_domains",timeline->Definition());
            result.emplace_back("local_times",session.LocalTimes(runtime->GetWorldTime()));
        }
        if (const auto program=session.LayerProgram()) result.emplace_back("layers",computation::Layers(*program));
        if (session.rule_bridge) session.rule_bridge->SaveSemantics(result);
        if (draft.ChangesStructure()) result.emplace_back("definition_changes",draft.DefinitionSummaries());
        if (!session.clock_error.empty()) result.emplace_back("clock_error",Value(session.clock_error));
        for (const auto& [_, field] : session.field_defs) fields.push_back(field.ToValue());
        for (const auto& rule : session.rules)
            if (rule.rule_id != AuthorMutationRule && rule.engine_kind == "declarative" && (rule.mode == "immediate" || rule.Timed()))
            {
                auto item=authoring_pipeline::EditorRule(rule);
                auto& row=std::get<Value::Object>(item.data);
                row.emplace_back("uses_target",Value(blueprint_play::UsesTarget(rule)));
                row.emplace_back("uses_parameter",Value(blueprint_play::NeedsParameter(rule)));
                rules.push_back(std::move(item));
            }
        const auto snapshot=runtime->Snapshot();
        CanvasWindow window;
        (void)window.Read(request);
        window.Select(session,snapshot);
        result.emplace_back("entities",authoring_pipeline::Entities(session,snapshot,window.Enabled()?&window.selected:nullptr));
        Value::Array links,scheduled_links;
        if (const auto* relations=snapshot.relations.Get()) {
            for (const auto& [rid,fact] : relations->facts) {
                if (!RelationTerm::Open(fact,snapshot.time)) continue;
                u64 from{},to{};
                for (const auto& ep : fact.spec.endpoints) {
                    if (ep.role_id==1) from=ep.entity.value;
                    if (ep.role_id==2) to=ep.entity.value;
                }
                const auto note=fact.spec.attributes.find(1);
                if (!from || !to || note==fact.spec.attributes.end()) continue;
                if (!window.IncludeLink(session,snapshot,from,to,blueprint_play::RelationLabel(session,fact))) continue;
                Value::Object edge{{"relation_id",Value(std::to_string(rid.value))},{"from",DecU64(from)},{"to",DecU64(to)},
                    {"label",authoring_pipeline::EditorValue(note->second)}};
                RelationTerm::Describe(edge,fact,snapshot.time,snapshot.relations.Get());
                (fact.spec.begin>snapshot.time?scheduled_links:links).emplace_back(std::move(edge));
            }
        }
        if (session.relation_types.contains(1))
            result.emplace_back("relation_fields",RelationField::Write(session.relation_types.at(1).attributes));
        if (window.Enabled()) result.emplace_back("canvas_window",window.Describe());
        result.emplace_back("links",Value(std::move(links)));
        result.emplace_back("scheduled_links",Value(std::move(scheduled_links)));
        if (session.gameplay) result.emplace_back("gameplay",session.gameplay->source);
        if (session.native_extensions) session.native_extensions->Write(result);
    if (!session.views.empty()) {
        result.emplace_back("views",Value(session.views));
        result.emplace_back("surfaces",presentation::Surfaces(session.native_extensions));
    }
        if (std::holds_alternative<Value::Object>(session.application.data)) result.emplace_back("application",session.application);
        result.emplace_back("spatial", Value{});
        result.emplace_back("policy", Value(Value::Object{}));
    }
    if (draft.active && !session.event_audits.empty()) {
        const auto& terminal=session.event_audits.rbegin()->second;
        Value::Array computations,pairings,pools,laws;
        for (const auto& entry:terminal.computations)
            (core::Member(entry,"law")?laws:core::Member(entry,"pairing")?pairings:
                core::Member(entry,"materialization")?pools:computations).push_back(entry);
        if (!computations.empty()) result.emplace_back("model_trace",Value(std::move(computations)));
        if (!laws.empty()) result.emplace_back("law_trace",Value(std::move(laws)));
        if (!terminal.population_changes.empty()) result.emplace_back("births",Value(terminal.population_changes));
        if (!pairings.empty()) result.emplace_back("pairings",Value(std::move(pairings)));
        if (!pools.empty()) result.emplace_back("pools",Value(std::move(pools)));
    }
    result.emplace_back("fields", Value(std::move(fields)));
    result.emplace_back("rules", Value(std::move(rules)));
    return common_detail::MakeObject(std::move(result));
}

} // namespace

std::unique_ptr<HostedWorldSession> Isolate(const HostedWorldSession& session) {
    return CopyBindings(session);
}

std::unique_ptr<HostedWorldSession> EvaluationBoundary::Prepare(
    const package::WorldPackageLoader& loader,const Value& requested,
    const std::string& base,Value* batch,std::string& error) const {
    if (!state.scene || !state.base || !current) {
        error="当前比较没有可用的实例边界";
        return {};
    }
    Trial next;
    next.base=state.base;
    next.scene=CopyBindings(*state.scene);
    if (!InstallRuntime(loader,*next.scene,*current,error)) return {};
    if (DefinitionId(requested)!=base) {
        Draft proposed;
        const Value edit(Value::Object{{"kind",Value("definition")},{"expected",Value(base)},{"value",requested}});
        if (!Append(next,proposed,Value(Value::Object{{"edits",Value(Value::Array{edit})}}),nullptr,error)) return {};
        if (batch) *batch=std::move(proposed.batches.back());
    } else if (batch) *batch=Value(Value::Array{});
    return std::move(next.scene);
}

Value DescribeOpening(const HostedWorldSession& session,const package::LoadedWorldPackage* pkg) {
    return Describe(session,Draft{},CommonSnapshotRef{{},"0"},session.ActiveRuntime()->GetRevision(),
                    Value(Value::Object{}),false,pkg);
}

bool RunPreview(HostedWorldSession& session, u64 steps, Value& initial, Value& preview, std::string& error,
                const package::LoadedWorldPackage* pkg, const std::atomic_bool* cancelled,u64* advanced,Measurements* measurements) {
    if (measurements && !measurements->Begin(session,steps,error)) return false;
    Draft transient;
    transient.active = true;
    const CommonSnapshotRef head{{}, "0"};
    const auto boundary = session.ActiveRuntime()->GetRevision();
    const Value request(Value::Object{{"steps", DecU64(steps)}});
    initial = Describe(session, transient, head, boundary, request, false, pkg);
    if (!session.definition_session && std::none_of(session.rules.begin(),session.rules.end(),
        [](const auto& rule){return rule.IsAdvance() && blueprint_play::IsImmediateAction(rule);})) {
        preview=initial;
        return true;
    }
    BlueprintTrace trace;
    if (!Simulate(session, head, request, false, error, session.UsesRoleActions()?&trace:nullptr,cancelled,advanced,measurements)) return false;
    preview = Describe(session, transient, head, boundary, request, false, pkg);
    if (trace.frames.size()>1) std::get<Value::Object>(preview.data).emplace_back("trace",trace.Finish(session));
    return true;
}

} // namespace authoring

authoring::TrialResult WorldLoomHostApp::HandleTrial(
        const core::CommonPrincipalRef& principal, const core::Value& request,bool preview_only,const std::atomic_bool* cancelled,
        const package::CommonWorldReleaseRecord* release,core::u64 evaluation_steps,core::u64* advanced,authoring::Measurements* measurements,
        authoring::EvaluationBoundary* evaluation_origin,authoring::TrialJudgement* judgement) {
    using namespace core;
    using namespace kernel;
    using namespace authoring;
    std::string key, op;
    if (!ReadString(request, "world_key", key) || !ReadString(request, "op", op))
        return Fail(400, "需要指定目标世界与操作");
    const bool read = op=="open" || op=="observe" || op=="sample" || op=="receipt", apply = op == "apply", discard = op == "discard";
    Value::Array turns;
    const bool simulate = op == "step" || op == "act" || op=="sequence";
    if ((op=="sequence")!=bool(Member(request,"trial_inputs")) ||
        (op=="sequence" && (Member(request,"steps") || Member(request,"rule_id") || Member(request,"cancel_action") ||
            Member(request,"actor") || Member(request,"parameters") || Member(request,"target"))))
        return Fail(400,"整组行动请用 sequence 和 trial_inputs 单独提交");
    if ((reading::Text(request,"detail")=="edits" && op!="open") ||
        (Member(request,"selection") && (op!="open" || reading::Text(request,"detail")!="edits")))
        return Fail(400,"选区引用需要用 open 和 detail=edits 读取","invalid_view");
    if (!CanvasWindow{}.Read(request)) return Fail(400,"画布范围需指定有效的筛选条件、1 至 1024 个对象、至多 32 个固定对象及 1 至 4 层关系","invalid_view");
    if (!read && !apply && !discard && !simulate && op != "reset" && op != "edit" && op != "undo" && op != "redo")
        return Fail(400, "未知的试运行操作");

    // Save/load and editor requests see a single draft head. Public simulation
    // keeps advancing while the isolated runtime runs the requested steps.
    std::unique_lock storage(storage_mutex_);
    std::unique_lock guard(worlds_mutex_);
    auto target = worlds_.find(key);
    if (target == worlds_.end() || !target->second.ActiveRuntime()) return Fail(404, "没有找到该世界", "not_found");
    auto& source = target->second;
    const auto* pkg = source.definition_session ? package_loader_.FindPackage(source.package_id, source.package_content_id) : nullptr;
    const auto allowed = [&](std::string_view capability) { return CanAccessHostedWorld(principal, source, capability); };
    const auto can_edit = [&] { return allowed("world:query") && allowed("draft:edit") && allowed("world:preview"); };
    const auto may_apply = [&] {
        return !wb_.Authorization().ProposalsOnly(principal) && allowed("policy:admin") && allowed("world:action") &&
            (!release || allowed("world:migrate"));
    };
    const bool can_apply = may_apply();
    if (!can_edit() || (apply && !can_apply))
        return Fail(403, "当前身份无权执行这项世界编辑操作", "forbidden");
    bool confirmed = false;
    if (apply && (!ReadBool(request, "confirm", confirmed) || !confirmed))
        return Fail(400, "请明确确认要应用到原世界的编辑", "confirmation_required");

    const CommonResourceRef ref{config_.authority, "world_draft",
        "instance-edits-" + std::to_string(source.numeric_world_id) + "-" + std::to_string(source.numeric_branch_id)};
    const auto stored = wb_.GetStoredDraft(ref);
    const auto head = stored ? stored->draft : CommonSnapshotRef{ref, "0"};
    const std::string draft_id = stored ? ref.id : "";
    Draft draft;
    if (stored && !draft.Read(*stored)) return Fail(409, "这份草稿无法读取", "draft_invalid");
    std::string request_id,request_key,input_id;
    if (op=="receipt" || (!read && !preview_only && Member(request,"request_id"))) {
        if (!ReadString(request,"request_id",request_id) || request_id.find_first_not_of(" \r\n\t")==request_id.npos ||
            !ValidUtf8(request_id,160)) return Fail(400,"请提供有效的请求编号");
        request_key=DefinitionId(Value(Value::Array{principal.ToValue(),ref.ToValue(),Value(request_id)}));
        input_id=DefinitionId(request);
        if (request_key.empty() || input_id.empty()) return Fail(400,"请求内容超出试运行容量");
        for (auto it=draft.receipts.rbegin();it!=draft.receipts.rend();++it) {
            std::string token,identity,number;
            if (!ReadString(*it,"key",token) || token!=request_key) continue;
            if (!ReadString(*it,"identity",identity) || !ReadString(*it,"revision",number))
                return Fail(409,"草稿回执内容不可用","draft_invalid");
            if (op!="receipt" && identity!=input_id)
                return Fail(409,"此请求编号对应另一项编辑","request_conflict");
            const auto current=trials_.find(key);
            const auto* active_scene=current!=trials_.end() && current->second && current->second->revision==head.revision
                ? current->second->scene.get():nullptr;
            const bool aligned=number==head.revision && (!draft.active || active_scene);
            Value result;
            if (op!="receipt" && aligned) {
                const auto& display=draft.active?*active_scene:source;
                result=Describe(display,draft,head,source.ActiveRuntime()->GetRevision(),request,can_apply,pkg);
            } else {
                result=Value(Value::Object{{"ok",Value(true)},{"world_key",Value(key)},{"draft_id",Value(ref.id)},
                    {"revision",Value(number)},{"current_revision",Value(head.revision)},{"receipt_only",Value(true)}});
            }
            auto& fields=std::get<Value::Object>(result.data);
            fields.emplace_back("request_id",Value(request_id));
            fields.emplace_back("replayed",Value(op!="receipt"));
            fields.emplace_back("receipt",*it);
            fields.emplace_back("current",Value(aligned));
            return {200,std::move(result),{},{}};
        }
        if (op=="receipt") return Fail(404,"当前草稿中没有此请求的回执","receipt_not_found");
    }
    const auto issue_receipt=[&](Draft& value,const HostedWorldSession& applied,Revision origin) {
        if (request_key.empty()) return;
        u64 n{};
        (void)ParseRevisionU64(head.revision,n);
        const auto* runtime=applied.ActiveRuntime();
        Value::Object record{{"key",Value(request_key)},{"identity",Value(input_id)},{"operation",Value(op)},
            {"revision",Value(FormatRevisionU64(n+1))},{"source_revision",DecU64(origin)},
            {"runtime_revision",DecU64(runtime->GetRevision())},{"world_time",DecI64(runtime->GetWorldTime())},
            {"mode",Value(value.active?"trial":"source")},{"batch",DecU64(value.cursor)}};
        if (value.active) record.emplace_back("confirmation_id",Value(value.ConfirmationId()));
        if (const auto* confirmed=Member(request,"confirmation_id")) record.emplace_back("confirmed",*confirmed);
        if (const auto* planning=Member(request,"agent_input")) record.emplace_back("agent_input",*planning);
        if (judgement && Member(judgement->delivery,"offer_id")) {
            const auto* location=value.Delivery(authoring_schema::Str(judgement->delivery,"offer_id"));
            if (location) record.emplace_back("delivery",*location);
        }
        if (value.receipts.size()>=256) value.receipts.erase(value.receipts.begin());
        value.receipts.emplace_back(std::move(record));
    };
    const auto deliver_receipt=[&](Value& body,const Draft& value) {
        if (request_key.empty() || value.receipts.empty()) return;
        auto& fields=std::get<Value::Object>(body.data);
        fields.emplace_back("request_id",Value(request_id));
        fields.emplace_back("receipt",value.receipts.back());
    };
    const auto conflict = [&](std::string message) {
        Draft saved;
        if (stored) saved.Read(*stored);
        return Fail(409, std::move(message), "edit_conflict", Value(Value::Object{
            {"world_key", Value(key)}, {"draft_id", Value(draft_id)}, {"revision", Value(head.revision)},
            {"can_undo", Value(saved.cursor != 0)}, {"changes", saved.Changes()}}));
    };
    if (!read) {
        std::string supplied_id, expected;
        if (!ReadString(request, "draft_id", supplied_id) || !ReadString(request, "expected_revision", expected))
            return Fail(400, "请先打开世界，获取当前的草稿修订");
        if (supplied_id != draft_id || expected != head.revision)
            return Fail(409, "草稿已由其他编辑者更新，请重新读取", "revision_conflict");
        if ((apply || discard) && Member(request, "confirmation_id")) {
            std::string confirmation;
            if (!ReadString(request, "confirmation_id", confirmation) || confirmation.empty() ||
                confirmation != draft.ConfirmationId())
                return Fail(409, "待确认的编辑已改变，请重新核对", "revision_conflict");
        }
        if (!draft.active && !simulate && op != "edit")
            return Fail(409, "当前没有可操作的试运行", "no_trial");
    }
    if (apply && !draft.cursor) return Fail(400, "没有明确编辑可供应用");
    Value manifest;
    const bool durable = !config_.data_dir.empty();
    if (apply && durable) {
        bool found = false;
        if (!ReadAdoptionTarget(config_.data_dir, source, manifest, found))
            return Fail(503, "原世界存档与当前实例不一致，编辑保留在草稿中", "persistence_failed");
        // A newly instantiated world may have a WAL but no saved host bindings yet.
        // Establish them once, before taking the latest live boundary for replay.
        guard.unlock();
        std::string save_error;
        const bool saved = found ? wb_.SaveToDirectory(config_.data_dir.string())
                                 : SaveWithStorageLock(config_.data_dir, &save_error);
        guard.lock();
        if (!saved || (!found && (!ReadAdoptionTarget(config_.data_dir, source, manifest, found) || !found)))
            return Fail(503, save_error.empty() ? "无法保存原世界与草稿" : save_error, "persistence_failed");
        if (!can_edit() || !may_apply())
            return Fail(403, "当前身份无权应用编辑", "forbidden");
    }
    const auto identity = DefinitionIdentity(source);
    const auto revision = source.ActiveRuntime()->GetRevision();
    const auto current = trials_.find(key);
    const Trial* active = current != trials_.end() && current->second && current->second->revision == head.revision
        ? current->second.get() : nullptr;
    if (draft.active && !discard && draft.definition != identity &&
        (DefinitionId(identity).empty() || DefinitionId(draft.definition)!=DefinitionId(identity)))
        return conflict("世界定义或依赖已更改，请先核对原世界");
    if (op=="open" && reading::Text(request,"detail")=="edits") {
        Value::Object body{{"ok",Value(true)},{"world_key",Value(key)},{"draft_id",Value(draft_id)},
            {"revision",Value(head.revision)},{"source_revision",DecU64(revision)},
            {"mode",Value(draft.active?"trial":"source")},{"changes",draft.Changes()},
            {"confirmation_id",Value(draft.ConfirmationId())},{"can_undo",Value(draft.cursor>0)},
            {"can_redo",Value(draft.cursor<draft.batches.size())},{"can_apply",Value(can_apply)}};
        if (const auto* raw=Member(request,"selection")) {
            const auto* items=std::get_if<Value::Array>(&raw->data);
            if (!items || items->empty() || items->size()>128) return Fail(400,"请选择 1 至 128 个对象","invalid_selection");
            const auto& scene=active && draft.active?*active->scene:source;
            const auto snapshot=scene.ActiveRuntime()->Snapshot();
            const auto read_name=[](const auto& entity,u32 key_id) {
                const auto at=entity.fields.find(key_id);
                if (at==entity.fields.end()) return std::string{};
                const auto* name=std::get_if<std::string>(&at->second.StorageValue());
                return name?*name:std::string{};
            };
            Value::Array focus;
            for (const auto& value:*items) {
                u64 id{};
                if (!ReadU64Json(Value(Value::Object{{"id",value}}),"id",id) || !id) return Fail(400,"选区需要对象编号","invalid_selection");
                const auto entry=snapshot.entities.find(PersistentIdentity{id});
                if (entry==snapshot.entities.end()) continue;
                const auto& entity=entry->second;
                const bool generated=!scene.definition_session && population::Generated(entity);
                if (!scene.definition_session && !generated) continue;
                if (generated && population::Retired(entity)) continue;
                const auto name=read_name(entity,generated?population::label_field:package::ObjectMetadata::Name);
                const auto category=read_name(entity,generated?population::category_field:package::ObjectMetadata::ClassTag);
                Value::Object selected{{"id",Value(std::to_string(id))},{"name",Value(name.empty()?"#"+std::to_string(id):name)},
                    {"category",Value(category)},{"observed",Value(true)},{"generated",Value(generated)},
                    {"boundary",Value(active && draft.active?"trial":"source")},{"runtime_revision",Value(std::to_string(snapshot.revision))},
                    {"world_time",DecI64(snapshot.time)}};
                if (generated) {
                    selected.emplace_back("birth_id",Value(population::BirthId(entity)));
                    const auto pool=population::Text(entity,population::cohort_field);
                    if (!pool.empty()) selected.emplace_back("pool",Value(pool));
                    if (const auto origin=entity.fields.find(population::origin_field);origin!=entity.fields.end())
                        selected.emplace_back("origin",sub_detail::PropToJson(origin->second));
                }
                focus.emplace_back(std::move(selected));
            }
            body.emplace_back("observed",Value(std::move(focus)));
        }
        return {200,Value(std::move(body)),{},{}};
    }
    const auto observe=[&](const HostedWorldSession& scene) -> TrialResult {
        if (!guard.owns_lock()) guard.lock();
        if (!can_edit()) return Fail(403,"当前身份无权读取试运行","forbidden");
        if (!draft.active || (Member(request,"intent_only") && *Member(request,"intent_only")==Value(true)))
            return Fail(409,"请先打开独立试运行，读取原世界请使用世界查询","trial_required");
        if (Member(request,"expected_revision") && reading::Text(request,"expected_revision")!=head.revision)
            return Fail(409,"试运行修订已变化","revision_conflict");
        if (Member(request,"draft_id") && reading::Text(request,"draft_id")!=draft_id)
            return Fail(409,"试运行草稿与所选世界不一致","revision_conflict");
        const auto* input=Member(request,"query");
        if (!input) return Fail(400,"请选择要读取的试运行内容");
        const auto root=reading::Text(*input,"op");
        const auto* runtime=scene.ActiveRuntime();
        WorldSnapshot state;
        if (reading::Text(*input,"cursor").starts_with("trial/")) {
            state.revision=runtime->GetRevision();
            state.time=runtime->GetWorldTime();
            state.profile=runtime->GetProfile();
        } else state=runtime->Snapshot();
        const blueprint_play::Perception sight(scene,state,nullptr);
        const auto read_one=[&](const Value& query,Value& result) -> TrialResult {
            const auto type=reading::Text(query,"op");
            Value::Object content{{"world_key",Value(key)},{"source",Value("trial")},
                {"revision",Value(FormatRevisionU64(state.revision))},{"world_time",Value(std::to_string(state.time))}};
            if (Member(query,"checkpoint_id") || Member(query,"at_time"))
                return Fail(400,"独立试运行只读取当前演化边界");
            if (type=="entities" || type=="relations" || type=="neighbors" || type=="aggregate") {
                Value::Object selection;
                for (const auto& [field,value]:std::get<Value::Object>(query.data))
                    if (field!="cursor" && field!="limit") selection.emplace_back(field,value);
                const auto signature=DefinitionId(Value(Value::Array{Value("trial"),principal.ToValue(),head.ToValue(),
                    Value(key),Value(std::move(selection))}));
                if (!query_pages_) query_pages_=std::make_shared<reading::Reads>();
                reading::Page page;
                if (!page.Read(*query_pages_,source,scene,state,query,type,signature,"trial",
                        FormatRevisionU64(state.revision),true,nullptr,sight,cancelled))
                    return Fail(page.conflict?409:400,page.reason,page.conflict?"revision_conflict":"invalid_query");
                content=std::move(page.rows);
                if (!page.cursor.empty()) content.emplace_back("next_cursor",Value(std::move(page.cursor)));
            } else if (type=="transitions") {
                std::string issue;
                if (!causal::Transitions(scene,state,query,content,issue)) return Fail(400,issue,"invalid_query");
            } else if (type=="events" || type=="event" || type=="causes" || type=="rehearsal") {
                const auto prefix=DefinitionId(Value(Value::Array{head.ToValue(),principal.ToValue(),Value(key),
                    Value(FormatRevisionU64(state.revision)),Value(type)}))+"/";
                u64 limit=64,after{},next{};
                if (Member(query,"limit") && !ReadU64Json(query,"limit",limit)) return Fail(400,"数量必须是正整数");
                if (Member(query,"cursor")) {
                    const auto cursor=reading::Text(query,"cursor");
                    if (type!="events" || !cursor.starts_with(prefix) ||
                        !core::ParseJsonInteger(cursor.substr(prefix.size()),after) || !after)
                        return Fail(409,"请从此试运行的最新记录开始读取","revision_conflict");
                }
                std::string issue;
                bool expired{};
                if (!causal::Browse(scene,query,type,after,limit,content,next,issue,expired))
                    return Fail(expired?409:400,issue,expired?"revision_conflict":"invalid_query");
                if (next) content.emplace_back("next_cursor",Value(prefix+std::to_string(next)));
            } else if (Member(query,"cursor")) {
                return Fail(400,"该类试运行查询不使用分页游标");
            } else if (type=="fields" || type=="status") {
                Value::Array columns;
                u64 total=0;
                for (const auto& [_,field]:scene.field_defs) columns.emplace_back(field.ToValue());
                for (const auto& [_,item]:state.entities) if (scene.definition_session || !population::Retired(item)) ++total;
                content.emplace_back("fields",Value(std::move(columns)));
                if (allowed("model_task:request")) reading::DescribeModels(scene,content);
                content.emplace_back("entity_count",DecU64(total));
                content.emplace_back("pending",runtime_detail::PendingActions(scene));
                content.emplace_back("agents",blueprint_play::RoleActivity(scene));
            } else if (type=="model") {
                if (!allowed("model_task:request")) return Fail(403,"没有此世界模型的读取权限","forbidden");
                std::string issue;
                if (!reading::ObserveModel(scene,state,query,content,issue)) return Fail(400,issue,"model_query_failed");
            } else if (type=="route") {
                relational::Request path;
                relational::Network network;
                relational::Route answer;
                std::string issue;
                if (!path.Read(query,issue) || !network.Build(scene,state,nullptr,cancelled,issue) ||
                    !network.Find(path,answer,issue,cancelled)) return Fail(400,issue,"invalid_query");
                content.emplace_back("route",answer.Describe(path));
            } else if (type=="types") {
                std::string issue;
                if (!reading::Types(scene,state,query,content,issue,cancelled)) return Fail(400,issue,"invalid_query");
            } else if (type=="resolution") {
                u64 entity{},change{};
                if ((Member(query,"entity_id") && (!ReadU64Json(query,"entity_id",entity) || !entity)) ||
                    (Member(query,"population") && (!ReadU64Json(query,"population",change) || !change)))
                    return Fail(400,"请使用有效的对象编号或演化项序号");
                Value::Array rows;
                std::string issue;
                if (!population::DescribeResolution(scene,state,entity,change,rows,issue,cancelled))
                    return Fail(400,issue,"invalid_query");
                content.emplace_back("resolutions",Value(std::move(rows)));
            } else return Fail(400,"未识别的试运行查询","invalid_query");
            result=Value(std::move(content));
            return {200,{},{},{}};
        };
        Value output;
        if (root=="group") {
            const auto* group=Member(*input,"items");
            const auto* items=group?std::get_if<Value::Array>(&group->data):nullptr;
            if (!items || items->empty() || items->size()>16) return Fail(400,"组合读取需要 1 至 16 项查询");
            Value::Object results;
            std::set<std::string> keys;
            bool complete=true;
            for (const auto& item:*items) {
                const auto label=reading::Text(item,"id");
                const auto* query=Member(item,"query");
                if (!query || label.empty() || !ValidUtf8(label,96) || !keys.insert(label).second ||
                    Member(*query,"cursor") || (Member(*query,"consistency") && reading::Text(*query,"consistency")!="pinned"))
                    return Fail(400,"组合项应有唯一名称，并从同一修订开始读取");
                Value answer;
                const auto result=read_one(*query,answer);
                if (result.status!=200) return result;
                Value::Object entry{{"query",*query}};
                if (const auto* cursor=Member(answer,"next_cursor")) {
                    entry.emplace_back("next_cursor",*cursor);
                    complete=false;
                }
                entry.emplace_back("answer",std::move(answer));
                results.emplace_back(label,Value(std::move(entry)));
                if (cancelled && cancelled->load()) return Fail(409,"读取已取消","cancelled");
                OperationProgress::Report("试运行组合读取",results.size(),items->size());
            }
            output=Value(Value::Object{{"world_key",Value(key)},{"revision",Value(FormatRevisionU64(state.revision))},
                {"source",Value("trial")},{"world_time",Value(std::to_string(state.time))},
                {"complete",Value(complete)},{"consistency",Value("common")},{"items",Value(std::move(results))}});
        } else {
            auto result=read_one(*input,output);
            if (result.status!=200) return result;
        }
        if (!can_edit()) return Fail(403,"试运行读取授权已变化","forbidden");
        auto& body=std::get<Value::Object>(output.data);
        body.emplace_back("ok",Value(true));
        body.emplace_back("draft_id",Value(draft_id));
        body.emplace_back("draft_revision",Value(head.revision));
        return {200,std::move(output),{},{}};
    };

    const auto sample=[&](const HostedWorldSession& scene) -> TrialResult {
        if (Member(request,"expected_revision")) {
            std::string prior;
            if (!ReadString(request,"expected_revision",prior) || prior!=head.revision)
                return Fail(409,"试运行修订已变化","revision_conflict");
        }
        const auto* query=Member(request,"query");
        const auto program=scene.LayerProgram();
        const auto timeline=scene.Timeline();
        if (!scene.runtime || !program || !query) return Fail(400,"请选择连续场图层和采样范围","invalid_layer");
        const auto state=scene.runtime->Snapshot();
        if (guard.owns_lock()) guard.unlock();
        storage.unlock();
        Value tile;
        std::string reason;
        if (!computation::SampleLayer(*program,state,*query,nullptr,tile,reason,cancelled,timeline.get()))
            return cancelled && cancelled->load() ? Fail(409,"已停止采样","cancelled") : Fail(400,reason,"invalid_layer");
        return {200,std::move(tile),{},{}};
    };
    bool intent = false;
    if (read) (void)ReadBool(request, "intent_only", intent);
    if (read && (!draft.active || (active && !intent))) {
        const auto& display = draft.active ? *active->scene : source;
        if (op=="sample") return sample(display);
        if (op=="observe") return observe(display);
        return {200, Describe(display, draft, head, revision, request, can_apply, pkg), {}, {}};
    }
    if (op == "undo" && !draft.cursor) return Fail(409, "没有可以撤销的编辑", "no_undo");
    if (op == "redo" && draft.cursor == draft.batches.size()) return Fail(409, "没有可以重做的编辑", "no_redo");

    auto next = std::make_unique<Trial>();
    std::string error;
    if (!discard) {
        if (!draft.active) {
            // Old saves predating authored openings only retain the most recent
            // trial record. Remember when there was no earlier edit history.
            if (!stored && std::holds_alternative<std::monostate>(source.authored_opening.data))
                draft.original_opening=true;
            draft.active = true;
            draft.definition = identity;
        }
        if (op == "undo") --draft.cursor;
        if (op == "redo") ++draft.cursor;
        // Adoption always starts at the current live boundary. It never uses
        // a checkpoint containing trial actions, elapsed time or generated events.
        const bool extend=op=="edit" && active && active->scene->definition_session && !active->simulated;
        next->simulated=simulate;
        const bool resume = (simulate && active) || extend;
        next->scene = CopyBindings(resume ? *active->scene : source);
        if (resume) next->scene->event_audits=active->scene->event_audits;
        bool track_opening=false;
        if (!resume && source.runtime) {
            const auto* list=Member(request,"edits");
            const auto* rows=list ? std::get_if<Value::Array>(&list->data) : nullptr;
            const auto full=[](const Value& edit) {
                std::string kind;
                return ReadString(edit,"kind",kind) && kind=="definition";
            };
            track_opening=draft.ChangesStructure() || (op=="edit" && rows && std::any_of(rows->begin(),rows->end(),full));
            if (track_opening) {
                if (!authoring_source::ResolveWorld(source,wb_,package_loader_,next->scene->authored_opening,error))
                    return conflict(error);
            }
        }
        const Value* requested=nullptr;
        Value previous;
        if (op=="edit") {
            const auto* edits=Member(request,"edits");
            const auto* list=edits?std::get_if<Value::Array>(&edits->data):nullptr;
            std::string edit_kind;
            if (list && list->size()==1 && ReadString(list->front(),"kind",edit_kind) && edit_kind=="definition") {
                requested=Member(list->front(),"value");
                if (!requested) return Fail(400,"缺少完整的作品提议");
                if (pkg) {
                    Value opening;
                    if (!authoring_source::ResolveWorld(source,wb_,package_loader_,opening,error)) return conflict(error);
                    const auto changes=draft.Changes();
                    if (!authoring_source::ApplyEdits(opening,std::get<Value::Array>(changes.data),error) ||
                        !authoring_source::ToProposal(opening,previous,error)) return conflict(error);
                    std::string expected;
                    if (!ReadString(list->front(),"expected",expected) || expected.empty() || DefinitionId(previous)!=expected)
                        return conflict("开局或试运行编辑已改变，请重新打开原世界");
                }
            }
        }
        const bool fresh = apply || !active;
        if (!fresh) next->base = active->base;
        else {
            next->base = std::make_shared<const WorldCheckpoint>(source.ActiveRuntime()->ExportCheckpoint());
            if (source.definition_session) next->scene->kinematics = source.kinematics;
        }
        if (!apply) guard.unlock();
        const auto install = [&](const WorldCheckpoint& cp) {
            return InstallRuntime(package_loader_, *next->scene, cp, error);
        };
        if (!(resume ? install(active->scene->ActiveRuntime()->ExportCheckpoint()) : install(*next->base)))
            return conflict(error.empty() ? "无法加载这份世界定义" : error);
        // The last authoritative pose may still be in the host's movement layer.
        // Flush a private copy so collision checks see it even between periodic writes.
        if (fresh && next->scene->definition_session) {
            auto& candidate = *next->scene;
            const auto now = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
            const auto flushed = candidate.kinematics.FlushAllDirtyPosesToRuntime(*candidate.ActiveRuntime(), now);
            if (candidate.kinematics.HasPendingPoses(*candidate.ActiveRuntime()))
                return conflict("无法同步玩家的当前位置，请重试");
            if (flushed && !apply)
                next->base = std::make_shared<const WorldCheckpoint>(candidate.ActiveRuntime()->ExportCheckpoint());
        }
        if (!resume && !Replay(*next,draft,pkg,error,track_opening)) {
            if (error.starts_with("conflict: ")) error.erase(0, 10);
            return conflict(error.empty() ? "编辑依赖的内容已经改变" : error);
        }
        bool no_changes=false;
        if (op=="edit") {
            Value expanded;
            const auto* input=&request;
            if (pkg && requested) {
                Value::Array changes;
                if (!authoring_package::ExpandProposal(*next->scene,*pkg,previous,*requested,changes,error)) return Rejected(error);
                no_changes=changes.empty();
                if (no_changes && !(preview_only && evaluation_steps)) return Rejected("没有新增的世界包编辑");
                expanded=Value(Value::Object{{"edits",Value(std::move(changes))}});
                input=&expanded;
            }
            if (!pkg && requested && preview_only && evaluation_steps) {
                const auto& edits=std::get<Value::Array>(Member(request,"edits")->data);
                std::string expected;
                if (!ReadString(edits.front(),"expected",expected) || expected.empty() ||
                    !authoring_source::ToProposal(next->scene->authored_opening,previous,error) ||
                    DefinitionId(previous)!=expected)
                    return conflict("开局或试运行编辑已改变，请重新打开原世界");
                no_changes=DefinitionId(*requested)==expected;
            }
            if (!no_changes && !Append(*next,draft,*input,pkg,error)) return Rejected(error);
            if (judgement && judgement->measure && !judgement->measure(*next->scene,error))
                return cancelled && cancelled->load()?Fail(409,"已停止推演","cancelled"):conflict(error);
            if (preview_only && evaluation_steps) {
                if (!requested) return Fail(400,"评估需要一份完整的修改提议");
                if (evaluation_origin) {
                    if (pkg || !no_changes) return Fail(400,"请用原世界的当前定义选择比较起点");
                    evaluation_origin->definition=draft.definition;
                    evaluation_origin->current=std::make_shared<const WorldCheckpoint>(next->scene->ActiveRuntime()->ExportCheckpoint());
                    evaluation_origin->state=std::move(*next);
                    return {200,Value(Value::Object{{"ok",Value(true)}}),{},{}};
                }
                const auto batch=no_changes?Value(Value::Array{}):draft.batches.back();
                const auto pin=DefinitionId(Value(Value::Array{draft.definition,*requested,batch,DecU64(evaluation_steps)}));
                if (pin.empty()) return Fail(422,"无法锁定提议依赖的原值");
                Value initial,projection;
                if (!RunPreview(*next->scene,evaluation_steps,initial,projection,error,pkg,cancelled,advanced,measurements))
                    return cancelled && cancelled->load()?Fail(409,"已取消规划","cancelled"):Rejected(error);
                if (cancelled && cancelled->load()) return Fail(409,"已取消规划","cancelled");
                Value::Object response{{"ok",Value(true)},{"proposal",*requested},{"initial",std::move(initial)},
                    {"preview",std::move(projection)},{"preview_id",Value(pin)},{"steps",DecU64(evaluation_steps)},
                    {"basis",Value("instance")},{"base_revision",DecU64(next->base->revision)},
                    {"projection_only",Value(no_changes)},
                    {"explicit_edits",DecU64(std::get<Value::Array>(batch.data).size())}};
                if (!pkg && std::none_of(next->scene->rules.begin(),next->scene->rules.end(),
                    [](const auto& rule){return rule.IsAdvance() && blueprint_play::IsImmediateAction(rule);}))
                    response.emplace_back("event_driven",Value(true));
                return {200,Value(std::move(response)),{},{}};
            }
            if (const auto* expected=Member(request,"expected_preview_id")) {
                u64 steps{};
                if (!requested || !ReadU64Json(request,"preview_steps",steps) || !steps || steps>1000) return Fail(400,"提议缺少步数");
                const auto pin=DefinitionId(Value(Value::Array{draft.definition,*requested,draft.batches.back(),DecU64(steps)}));
                if (pin.empty() || *expected!=Value(pin)) return conflict("提议涉及的内容已变化，请重新规划");
            }
        }
        if (simulate && !Simulate(*next->scene,head,request,op=="act",error,nullptr,cancelled,nullptr,nullptr,
            op=="step"?nullptr:&turns))
            return cancelled && cancelled->load() ? Fail(409,"试运行已取消","cancelled") : Rejected(error);
        if (cancelled && cancelled->load()) return Fail(409,"已取消本次操作","cancelled");
        if (preview_only && op=="edit")
            return {200,Describe(*next->scene,draft,head,revision,request,can_apply,pkg),{},{}};

        if (read) {
            if (op=="sample") return sample(*next->scene);
            if (op=="observe") {
                auto result=observe(*next->scene);
                if (result.status==200 && !active) {
                    next->revision=head.revision;
                    trials_[key]=std::move(next);
                }
                return result;
            }
            next->revision = head.revision;
            auto body = Describe(*next->scene, draft, head, revision, request, can_apply, pkg);
            // Reading the explicit edits must not reset the author's current simulation.
            if (!active) trials_[key] = std::move(next);
            return {200, std::move(body), {}, {}};
        }
    }

    CommonSnapshotRef updated;
    u64 head_number{};
    if (!ParseRevisionU64(head.revision,head_number) || head_number==(std::numeric_limits<u64>::max)())
        return Fail(409,"无法建立新草稿修订","revision_conflict");
    const auto next_revision=FormatRevisionU64(head_number+1);
    draft.AdvanceDeliveries(op,next_revision,discard?source:*next->scene);
    const auto wake_collaborators=[&](const Draft& result) {
        for (const auto& entry:result.deliveries) {
            if (authoring_schema::Str(entry,"revision")!=next_revision) continue;
            WakeReaders("offer/"+authoring_schema::Str(entry,"offer_id"),0,0,true);
        }
    };
    if (op=="edit" && judgement && Member(judgement->delivery,"offer_id") &&
        !draft.Place(judgement->delivery,next_revision))
        return Fail(409,"提议已进入试运行或已经随草稿应用，请按提议编号读取回执","offer_staged");
    if (apply || discard) {
        Draft closed;
        closed.deliveries=std::move(draft.deliveries);
        closed.original_opening=discard && draft.original_opening;
        closed.receipts=draft.receipts;
        issue_receipt(closed,discard?source:*next->scene,revision);
        if (apply) {
            for (const auto& [issued,record]:source.event_audits)
                next->scene->event_audits.try_emplace(issued,record);
            while (next->scene->event_audits.size()>128) next->scene->event_audits.erase(next->scene->event_audits.begin());
            if (!source.AcceptsDefinition(*next->scene,error))
                return Fail(409,error,"application_conflict");
            if (release) next->scene->adopted_release=release->reference;
            auto& opening=next->scene->authored_opening;
            std::string origin_error;
            if (!authoring_source::ResolveWorld(source,wb_,package_loader_,opening,origin_error))
                return Fail(409,origin_error,"opening_unavailable");
            const auto changes=draft.Changes();
            if (!authoring_source::ApplyEdits(opening,std::get<Value::Array>(changes.data),origin_error))
                return Fail(409,origin_error,"opening_edit_failed");
        }
        const auto store = [&] {
            if (discard || !durable) return true;
            if (persistence_failed_.load() || !source.durable_store || !source.durable_store->IsOpen()) {
                error = "原世界存储不可用，改动仍留在草稿中";
                return false;
            }
            const auto checkpoint = next->scene->ActiveRuntime()->ExportCheckpoint();
            if (!PrepareAdoption(config_.data_dir, manifest, *next->scene, head, checkpoint, closed.Save(), error)) {
                if (error.empty()) error = "无法保存待应用的编辑，原世界尚未修改";
                return false;
            }
            if (source.durable_store->RotateCheckpoint(checkpoint, &error) == ErrorCode::SUCCESS) return true;
            persistence_failed_.store(true);
            return false;
        };
        if (!wb_.StoreInstanceEdits(head, closed.Save(), updated, store))
            return Fail(503, error.empty() ? "无法保存此次编辑" : error, "persistence_failed");
        if (apply) {
            const bool bound = ext_wb_.Lifecycle().GetWorldRuntime() == source.ActiveRuntime();
            auto& scene = *next->scene;
            if (scene.definition_session) {
                source.definition_session.swap(scene.definition_session);
                source.projection.swap(scene.projection);
                source.generic_shared.swap(scene.generic_shared);
                source.loaded_native_libs.swap(scene.loaded_native_libs);
                source.loaded_wasm_modules.swap(scene.loaded_wasm_modules);
                source.loaded_workers.swap(scene.loaded_workers);
                source.kinematics = std::move(scene.kinematics);
                source.clock_error.clear();
                source.DropApprovals("expired");
            } else {
                const auto old_step=std::find_if(source.rules.begin(),source.rules.end(),[](const auto& r){return r.IsAdvance();});
                const auto new_step=std::find_if(scene.rules.begin(),scene.rules.end(),[](const auto& r){return r.IsAdvance();});
                if (old_step==source.rules.end() || new_step==scene.rules.end() ||
                    old_step->rule_id!=new_step->rule_id || old_step->interval_ms!=new_step->interval_ms || !source.clock_error.empty()) source.world_tick_phase=0;
                source.clock_error.clear();
                source.native_extensions.swap(scene.native_extensions);
                source.rules.swap(scene.rules);
                source.action_terms.swap(scene.action_terms);
                source.title.swap(scene.title);
                source.summary.swap(scene.summary);
                source.field_defs.swap(scene.field_defs);
                source.relation_types.swap(scene.relation_types);
                source.categories.swap(scene.categories);
                source.entity_labels.swap(scene.entity_labels);
                source.gameplay.swap(scene.gameplay);
                source.role_activity.clear();
                source.presentation_events.clear();
                source.DropApprovals("expired");
                std::erase_if(source.last_turn,[&](const auto& turn) {
                    const auto* role=source.gameplay?source.gameplay->Find(turn.second):nullptr;
                    return !role || role->actor!=turn.first || !source.gameplay->controls.contains(turn.first) ||
                        source.gameplay->controls.at(turn.first).mode!="turns";
                });
                source.views.swap(scene.views);
                std::swap(source.application,scene.application);
                ResetWorldPlayControlsLocked(source.world_key);
                source.rule_bridge.swap(scene.rule_bridge);
                source.runtime.swap(scene.runtime);
            }
            source.event_audits.swap(scene.event_audits);
            source.next_action_req_seq=scene.next_action_req_seq;
            source.authored_opening=std::move(scene.authored_opening);
            source.adopted_release=scene.adopted_release;
            if (release) ext_wb_.AdoptRelease(*release);
            source.last_stream_synced_rev = 0;
            source.stream_snapshot.reset();
            RebindRestoredRuntimeLocked(source, bound);
        }
        trials_.erase(key);
        if (durable && !(apply ? FinishAdoption(config_.data_dir, manifest, wb_)
                              : wb_.SaveToDirectory(config_.data_dir.string()))) {
            persistence_failed_.store(true);
            return Fail(503, apply ? "编辑已经写入，存档收尾失败，需要恢复" : "无法保存已放弃的草稿状态",
                        "persistence_failed");
        }
        wake_collaborators(closed);
        if (apply) WakeReaders(key,source.ActiveRuntime()->GetRevision(),source.ActiveRuntime()->GetWorldTime());
        auto body = Describe(source, closed, updated, source.ActiveRuntime()->GetRevision(), request, can_apply, pkg);
        deliver_receipt(body,closed);
        guard.unlock();
        storage.unlock();
        EmitStudioEvent("trial_changed", Value(Value::Object{{"world_key", Value(key)}, {"revision", Value(updated.revision)}}));
        return {200, std::move(body), {}, {}};
    }
    issue_receipt(draft,*next->scene,revision);
    if (!wb_.StoreInstanceEdits(head, draft.Save(), updated))
        return Fail(409, "草稿已更新，请重新读取", "revision_conflict");
    next->revision = updated.revision;
    auto body = Describe(*next->scene, draft, updated, revision, request, can_apply, pkg);
    if (!turns.empty()) std::get<Value::Object>(body.data).emplace_back("turns",Value(std::move(turns)));
    deliver_receipt(body,draft);
    trials_[key] = std::move(next);
    if (durable && !wb_.SaveToDirectory(config_.data_dir.string())) {
        persistence_failed_.store(true);
        return Fail(503,"编辑已进入试运行，但无法保存草稿修订","persistence_failed",std::move(body));
    }
    storage.unlock();
    wake_collaborators(draft);
    EmitStudioEvent("trial_changed", Value(Value::Object{{"world_key", Value(key)}, {"revision", Value(updated.revision)}}));
    return {200, std::move(body), {}, {}};
}

} // namespace worldloom::apps
