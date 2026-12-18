#include <worldloom/narrative/actor_control_handoff_service.hpp>
#include <algorithm>
#include <limits>
#include <utility>

namespace worldloom::narrative {
namespace {
using core::Value;
using Object=Value::Object;
using Array=Value::Array;
using U64=std::uint64_t;
using I64=std::int64_t;

std::string Text(const Value& item,std::string_view key) {
    const auto* raw=core::Member(item,key);
    if (raw) if (const auto* s=std::get_if<std::string>(&raw->data)) return *s;
    return {};
}

const Array& Rows(const Value& item,std::string_view key) {
    static const Array empty;
    const auto* value=core::Member(item,key);
    if (value) if (const auto* rows=std::get_if<Array>(&value->data)) return *rows;
    return empty;
}

U64 Number(const Value& item,const char* key) {
    U64 value{};
    return core::ParseJsonInteger(Text(item,key),value)?value:0;
}

Array Numbers(const auto& data) {
    Array values;
    for (const auto entry:data) values.emplace_back(std::to_string(entry));
    return values;
}

bool ReadNumbers(const Value& data,const char* key,auto& out) {
    for (const auto& value:Rows(data,key)) {
        U64 number{};
        const auto* s=std::get_if<std::string>(&value.data);
        if (!s || !core::ParseJsonInteger(*s,number) || !number) return false;
        out.insert(out.end(),number);
    }
    return true;
}

Value SaveBinding(const std::string& actor,const ActorControlBinding& b) {
    Array sources;
    for (const auto& p:b.priority_order) sources.emplace_back(p);
    Object row{{"id",Value(actor)},{"bid",Value(b.binding_id)},{"brev",Value(std::to_string(b.revision))},
        {"ctrl",Value(b.controller_id)},{"mode",Value(std::to_string(static_cast<int>(b.mode)))},
        {"proposer",Value(b.proposer_id)},{"priority",Value(std::move(sources))},{"rules",Value(Numbers(b.rules))}};
    if (b.until) row.emplace_back("until",Value(std::to_string(*b.until)));
    return Value(std::move(row));
}

bool ReadBinding(const Value& row,ActorControlBinding& out) {
    out.binding_id=Text(row,"bid");
    out.controller_id=Text(row,"ctrl");
    out.proposer_id=Text(row,"proposer");
    out.revision=Number(row,"brev");
    const auto mode=Text(row,"mode");
    if (mode=="0") out.mode=ControlMode::EXCLUSIVE;
    else if (mode=="1") out.mode=ControlMode::COLLABORATIVE_PROPOSE_CONFIRM;
    else if (mode=="2") out.mode=ControlMode::ARBITRATED_PRIORITY;
    else return false;
    for (const auto& value:Rows(row,"priority")) {
        const auto* id=std::get_if<std::string>(&value.data);
        if (!id) return false;
        out.priority_order.push_back(*id);
    }
    if (core::Member(row,"until")) {
        I64 until{};
        if (!core::ParseJsonInteger(Text(row,"until"),until)) return false;
        out.until=until;
    }
    return out.revision && ReadNumbers(row,"rules",out.rules) && out.Valid();
}
} // namespace

bool ActorControlBinding::Valid() const {
    if (binding_id.empty() || controller_id.empty() || rules.contains(0)) return false;
    if (mode==ControlMode::EXCLUSIVE) return proposer_id.empty() && priority_order.empty();
    if (mode==ControlMode::COLLABORATIVE_PROPOSE_CONFIRM)
        return !proposer_id.empty() && proposer_id!=controller_id && priority_order.empty();
    if (!proposer_id.empty() || priority_order.size()<2 || priority_order.size()>64) return false;
    std::set<std::string> sources;
    return std::all_of(priority_order.begin(),priority_order.end(),[&](const auto& id) {
        return !id.empty() && sources.insert(id).second;
    });
}

bool ActorControlBinding::Accepts(U64 rule,I64 time) const {
    return (!until || time<*until) && (rules.empty() || rules.contains(rule));
}

bool ActorControlBinding::CanPropose(const std::string& subject) const {
    if (mode==ControlMode::COLLABORATIVE_PROPOSE_CONFIRM) return proposer_id==subject;
    if (mode==ControlMode::ARBITRATED_PRIORITY)
        return std::find(priority_order.begin(),priority_order.end(),subject)!=priority_order.end();
    return false;
}

Value ActorControlBinding::Describe(bool identities) const {
    Object fields{{"binding_id",Value(binding_id)},{"binding_revision",Value(std::to_string(revision))},
        {"mode",Value(mode==ControlMode::EXCLUSIVE?"exclusive":mode==ControlMode::ARBITRATED_PRIORITY?"priority":"collaborative")},
        {"rule_ids",Value(Numbers(rules))}};
    if (until) fields.emplace_back("until",Value(std::to_string(*until)));
    if (identities) {
        fields.emplace_back("controller_id",Value(controller_id));
        if (!proposer_id.empty()) fields.emplace_back("proposer_id",Value(proposer_id));
        Array sources;
        for (const auto& id:priority_order) sources.emplace_back(id);
        if (!sources.empty()) fields.emplace_back("priority_order",Value(std::move(sources)));
    }
    return Value(std::move(fields));
}

Value ControlIntent::Describe(bool identities) const {
    Object fields{{"intent_id",Value(id)},{"actor_id",Value(actor)},{"binding_id",Value(binding)},
        {"binding_revision",Value(std::to_string(binding_revision))},{"world_revision",Value(std::to_string(world_revision))},
        {"action",action}};
    if (identities) fields.emplace_back("source",Value(source));
    return Value(std::move(fields));
}

std::optional<ActorControlBinding> ActorControlHandoffService::GetControlBinding(const std::string& actor) const {
    const auto it=actors_.find(actor);
    if (it==actors_.end()) return std::nullopt;
    return it->second;
}

U64 ActorControlHandoffService::Revision(const std::string& actor) const {
    const auto it=revisions_.find(actor);
    return it==revisions_.end()?0:it->second;
}

bool ActorControlHandoffService::ValidateActorActionAuthority(const std::string& actor,const std::string& subject,
        const std::string& expected_binding,core::CommonServiceError* reason) const {
    const auto it=actors_.find(actor);
    if (it==actors_.end() && expected_binding.empty()) return true;
    if (it==actors_.end() || expected_binding!=it->second.binding_id) {
        if (reason) *reason=core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide","当前控制绑定已经变化");
        return false;
    }
    if (it->second.mode!=ControlMode::EXCLUSIVE || it->second.controller_id!=subject) {
        if (reason) *reason=core::CommonServiceError::Make(core::ServiceErrorCode::WL_AUTH_DENIED,
            "decide",it->second.mode==ControlMode::EXCLUSIVE?"当前身份没有该对象的独占控制权":"此对象需要按绑定提交意图并裁定");
        return false;
    }
    return true;
}

HandoffPlanResult ActorControlHandoffService::Replace(const std::string& actor,const std::string& expected_binding,
        U64 revision,std::optional<ActorControlBinding> replacement,const std::string& key,
        U64 boundary,std::string disposition,std::vector<U64> pending) {
    HandoffPlanResult result;
    const auto deny=[&](std::string reason) {
        result.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,"adopt",std::move(reason));
        return result;
    };
    const auto old=GetControlBinding(actor);
    if (key.empty() || actor.empty() || revision!=Revision(actor) || (old?old->binding_id:"")!=expected_binding ||
        (!old && !replacement) || revision==(std::numeric_limits<U64>::max)()) return deny("交接目标或当前绑定已经变化");
    if (disposition!="transfer" && disposition!="wait") return deny("请选择在途行动的处理方式");
    if (disposition=="wait" && !pending.empty()) return deny("请等待进行中的行动结束");
    if (replacement) {
        if (!replacement->Valid() || replacement->binding_id==expected_binding)
            return deny("请指定有效且不同于当前绑定的新绑定");
        for (const auto& [_,b]:actors_)
            if (b.binding_id==replacement->binding_id) return deny("控制绑定编号已被使用");
        for (const auto& [_,history]:history_)
            for (const auto& change:history)
                if (change.new_binding_id==replacement->binding_id || change.old_binding_id==replacement->binding_id)
                    return deny("请使用此前未使用的控制绑定编号");
    }
    result.idempotency_key=key;
    result.new_revision=revision+1;
    result.world_revision=boundary;
    result.handoff_id=actor+"/"+std::to_string(result.new_revision);
    result.old_binding_id=expected_binding;
    result.disposition=std::move(disposition);
    result.pending=std::move(pending);
    if (old) result.from_controller=old->controller_id;
    if (replacement) {
        result.new_binding_id=replacement->binding_id;
        result.to_controller=replacement->controller_id;
        replacement->revision=result.new_revision;
        actors_.insert_or_assign(actor,std::move(*replacement));
    } else actors_.erase(actor);
    revisions_[actor]=result.new_revision;
    std::erase_if(intents_,[&](const auto& entry){return entry.second.actor==actor;});
    result.ok=true;
    history_[actor].push_back(result);
    return result;
}

std::vector<HandoffPlanResult> ActorControlHandoffService::QueryHandoffHistory(const std::string& actor) const {
    if (const auto it=history_.find(actor);it!=history_.end()) return it->second;
    return {};
}

bool ActorControlHandoffService::Propose(ControlIntent intent) {
    const auto it=actors_.find(intent.actor);
    if (intent.id.empty() || it==actors_.end() || it->second.binding_id!=intent.binding ||
        it->second.revision!=intent.binding_revision || !it->second.CanPropose(intent.source)) return false;
    if (const auto old=intents_.find(intent.id);old!=intents_.end())
        return old->second.Describe(true)==intent.Describe(true);
    for (const auto& [_,active]:intents_)
        if (active.actor==intent.actor && active.source==intent.source && active.world_revision==intent.world_revision) return false;
    intents_.emplace(intent.id,std::move(intent));
    return true;
}

std::vector<ControlIntent> ActorControlHandoffService::Intents(const std::string& actor,U64 boundary) const {
    std::vector<ControlIntent> result;
    const auto it=actors_.find(actor);
    if (it==actors_.end()) return result;
    for (const auto& [_,intent]:intents_) if (intent.actor==actor && intent.world_revision==boundary)
        result.push_back(intent);
    if (it->second.mode==ControlMode::ARBITRATED_PRIORITY) {
        const auto& order=it->second.priority_order;
        std::sort(result.begin(),result.end(),[&](const auto& a,const auto& b) {
            return std::find(order.begin(),order.end(),a.source)<std::find(order.begin(),order.end(),b.source);
        });
    }
    return result;
}

bool ActorControlHandoffService::Remove(const std::string& id) {
    return intents_.erase(id)>0;
}

void ActorControlHandoffService::AdvanceBoundary(U64 boundary) {
    std::erase_if(intents_,[&](const auto& pair){return pair.second.world_revision!=boundary;});
}

void ActorControlHandoffService::DiscardIntents() {intents_.clear();}

Value ActorControlHandoffService::SnapshotToValue() const {
    Array bindings,history,owners,proposals;
    for (const auto& [id,binding]:actors_) bindings.push_back(SaveBinding(id,binding));
    for (const auto& [id,items]:history_) for (const auto& item:items) {
        history.emplace_back(Object{{"k",Value(item.handoff_id)},{"bkey",Value(item.idempotency_key)},
            {"from",Value(item.from_controller)},{"to",Value(item.to_controller)},{"oldb",Value(item.old_binding_id)},
            {"newb",Value(item.new_binding_id)},{"rev",Value(std::to_string(item.new_revision))},
            {"boundary",Value(std::to_string(item.world_revision))},{"disposition",Value(item.disposition)},
            {"pending",Value(Numbers(item.pending))}});
        owners.emplace_back(Object{{"aid",Value(id)},{"id",Value(item.handoff_id)}});
    }
    for (const auto& [_,intent]:intents_) proposals.push_back(intent.Describe(true));
    return Value(Object{{"actors",Value(std::move(bindings))},{"handoffs",Value(std::move(history))},
        {"hohist",Value(std::move(owners))},{"intents",Value(std::move(proposals))}});
}

bool ActorControlHandoffService::RestoreFromValue(const Value& data) {
    const auto* entries=core::Member(data,"actors");
    if (!entries || !std::holds_alternative<Array>(entries->data)) return false;
    ActorControlHandoffService restored;
    std::set<std::string> used;
    for (const auto& row:Rows(data,"actors")) {
        ActorControlBinding b;
        const auto actor=Text(row,"id");
        if (actor.empty() || !ReadBinding(row,b) || !used.insert(b.binding_id).second ||
            !restored.actors_.emplace(actor,b).second) return false;
        restored.revisions_[actor]=b.revision;
    }
    std::map<std::string,const Value*> records;
    for (const auto& row:Rows(data,"handoffs")) {
        const auto key=Text(row,"k");
        if (key.empty() || !records.emplace(key,&row).second) return false;
    }
    for (const auto& entry:Rows(data,"hohist")) {
        const auto actor=Text(entry,"aid"),id=Text(entry,"id");
        if (actor.empty() || !records.contains(id)) return false;
        const auto& row=*records.at(id);
        auto& result=restored.history_[actor].emplace_back();
        result.ok=true;
        result.handoff_id=id;
        result.idempotency_key=Text(row,"bkey");
        result.from_controller=Text(row,"from");
        result.to_controller=Text(row,"to");
        result.old_binding_id=Text(row,"oldb");
        result.new_binding_id=Text(row,"newb");
        result.new_revision=Number(row,"rev");
        result.world_revision=Number(row,"boundary");
        result.disposition=Text(row,"disposition");
        if (!result.new_revision || !ReadNumbers(row,"pending",result.pending)) return false;
        auto& revision=restored.revisions_[actor];
        revision=(std::max)(revision,result.new_revision);
    }
    for (const auto& row:Rows(data,"intents")) {
        const auto* action=core::Member(row,"action");
        if (!action || !restored.Propose(ControlIntent{Text(row,"intent_id"),Text(row,"source"),
                Text(row,"binding_id"),Text(row,"actor_id"),Number(row,"binding_revision"),Number(row,"world_revision"),*action}))
            return false;
    }
    *this=std::move(restored);
    return true;
}

} // namespace worldloom::narrative
