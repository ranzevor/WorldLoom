#include "presentation_assets.hpp"
#include <worldloom/package/model_frame.hpp>
#include "blueprint_play.hpp"
#include "runtime_support.hpp"
#include <worldloom/core/sha256.hpp>
#include <random>
#include <sstream>

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <unordered_set>

namespace worldloom::apps {
using namespace runtime_detail;

Value ClientValue(const PropertyValue& property) {
    const auto& value = property.StorageValue();
    if (const auto* n = std::get_if<i64>(&value)) return MakeDecimalI64(*n);
    if (const auto* n = std::get_if<u64>(&value)) return MakeDecimalU64(*n);
    if (const auto* n = std::get_if<f64>(&value)) {
        char buffer[64];
        const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), *n);
        std::string text;
        if (converted.ec == std::errc{} &&
            NormalizeNumber(std::string_view(buffer, static_cast<std::size_t>(converted.ptr - buffer)), text) == ValueError::NONE)
            return Value(Decimal{std::move(text)});
    }
    return sub_detail::PropToJson(property);
}

const HostRuleSpec* RuntimeWorld::PendingRule(const kernel::ActiveLongAction& action) const {
    const auto found=action_terms.find(action.action_id);
    if (found!=action_terms.end() && found->second->rule_id==action.request.rule_id) return found->second.get();
    return runtime_detail::TimedRule(*this,action.request.rule_id);
}

bool HostEventAuditRecord::Read(const Value& saved,HostEventAuditRecord& record) {
    const auto text=[](const Value& row,const char* name,std::string& out) {
        const auto* value=core::Member(row,name);
        const auto* str=value ? std::get_if<std::string>(&value->data) : nullptr;
        if (!str) return false;
        out=*str;
        return true;
    };
    const auto list=[&](const char* name) {
        const auto* value=core::Member(saved,name);
        return value ? std::get_if<Value::Array>(&value->data) : nullptr;
    };
    HostEventAuditRecord event;
    using sub_detail::ReadU64Json;
    using sub_detail::ReadI64Json;
    if (!ReadU64Json(saved,"revision",event.revision) || !event.revision ||
        !text(saved,"prior_revision",event.prior_revision) || !ReadI64Json(saved,"world_time",event.world_time) ||
        !ReadI64Json(saved,"prior_time",event.prior_time) || !ReadU64Json(saved,"action_id",event.action_id) ||
        !ReadU64Json(saved,"rule_id",event.rule_id) || !ReadU64Json(saved,"actor_id",event.actor_id) ||
        !ReadU64Json(saved,"target_id",event.target_id) || !text(saved,"rule_title",event.rule_title) ||
        !text(saved,"summary",event.summary)) return false;
    const auto* fields=list("field_changes");
    const auto* links=list("relation_changes");
    const auto* models=list("model_trace");
    const auto* objects=list("population_changes");
    if (core::Member(saved,"reversible") && !core::common_detail::ReadBool(saved,"reversible",event.reversible)) return false;
    if (core::Member(saved,"evaluations")) {
        const auto* inputs=list("evaluations");
        if (!inputs || inputs->size()>64) return false;
        event.evaluations=*inputs;
    }
    if (const auto* participation=core::Member(saved,"participation")) {
        if (!std::holds_alternative<Value::Object>(participation->data) ||
            !core::Member(*participation,"role_id") || !core::Member(*participation,"source")) return false;
        event.participation=*participation;
    }
    if (const auto* membership=list("membership")) event.membership=*membership;
    else if (event.reversible) return false;
    if (!fields || !links || !models || !objects) return false;
    for (const auto& row:*fields) {
        auto& change=event.field_changes.emplace_back();
        const auto* before=core::Member(row,"before");
        const auto* after=core::Member(row,"after");
        core::u64 number{};
        if (!before || !after || !ReadU64Json(row,"entity_id",change.entity_id) ||
            !ReadU64Json(row,"field_id",number) || !number || !std::in_range<core::u32>(number) ||
            !text(row,"entity_name",change.entity_name) || !text(row,"field_name",change.field_name) ||
            !text(row,"field_label",change.field_label) || !core::common_detail::ReadBool(row,"is_reservation",change.is_reservation))
            return false;
        change.field_id=static_cast<core::u32>(number);
        if (core::Member(row,"prior_kind") && !text(row,"prior_kind",change.prior_kind)) return false;
        change.before=*before;
        change.after=*after;
    }
    for (const auto& row:*links) {
        auto& change=event.relation_changes.emplace_back();
        if (!ReadU64Json(row,"relation_id",change.relation_id) || !text(row,"kind",change.kind) ||
            !ReadU64Json(row,"from_entity",change.from_entity) || !ReadU64Json(row,"to_entity",change.to_entity) ||
            !text(row,"type_name",change.type_name) || !text(row,"type_label",change.type_label) ||
            !text(row,"note",change.note)) return false;
        if (core::Member(row,"effective_time") && !ReadI64Json(row,"effective_time",change.effective_time.emplace())) return false;
        if (core::Member(row,"until") && !ReadI64Json(row,"until",change.planned_end.emplace())) return false;
    }
    event.computations=*models;
    event.population_changes=*objects;
    record=std::move(event);
    return true;
}

Value RuntimeWorld::SaveActionTerms(bool all_active) const {
    Value::Array groups;
    std::map<const HostRuleSpec*,std::size_t> positions;
    const auto* rt=ActiveRuntime();
    const auto append=[&](ActionId id,const HostRuleSpec* spec) {
        const auto [position,added]=positions.emplace(spec,groups.size());
        if (added) {
            Value::Object entry{{"rule",spec->ToValue()}};
            if (spec->native_extensions) spec->native_extensions->Write(entry);
            entry.emplace_back("actions",Value(Value::Array{}));
            groups.emplace_back(std::move(entry));
        }
        auto& fields=std::get<Value::Object>(groups[position->second].data);
        std::get<Value::Array>(fields.back().second.data).emplace_back(std::to_string(id));
    };
    if (all_active && rt && !definition_session) {
        for (const auto& item:rt->ActiveActions())
            if (const auto* spec=PendingRule(item)) append(item.action_id,spec);
    } else for (const auto& [id,spec]:action_terms)
        if (!rt || rt->GetActiveLongAction(id)) append(id,spec.get());
    return Value(std::move(groups));
}

bool RuntimeWorld::ReadActionTerms(const Value& data) {
    const auto* groups=std::get_if<Value::Array>(&data.data);
    if (!groups) return false;
    ActionTerms bindings;
    for (const auto& group:*groups) {
        const auto* rule=Member(group,"rule");
        const auto* raw=Member(group,"actions");
        const auto* actions=raw ? std::get_if<Value::Array>(&raw->data) : nullptr;
        package::native::Dependencies binding;
        std::string reason;
        if (!package::native::Local()->Resolve(group,binding,reason)) return false;
        const package::native::Scope native_scope(binding);
        auto spec=std::make_shared<HostRuleSpec>();
        if (!rule || !HostRuleSpec::FromValue(*rule,*spec) || !spec->Timed() || spec->engine_kind!="declarative" ||
            !actions || actions->empty()) return false;
        for (const auto& id:*actions) {
            const auto* label=std::get_if<std::string>(&id.data);
            u64 value{};
            if (!label || !ParseJsonInteger(*label,value) || !value || !bindings.emplace(value,spec).second) return false;
        }
    }
    action_terms.swap(bindings);
    return true;
}

void RuntimeWorld::BindActionTerms(const WorldCheckpoint& cp,WorldRuntimeInstallation& installation) const {
    for (const auto& [id,spec]:action_terms) {
        const auto found=cp.active_actions.find(id);
        if (found!=cp.active_actions.end() && found->second.request.rule_id==spec->rule_id)
            installation.in_flight.emplace(id,BuildDeclarativeRuleDefinition(*spec,rule_bridge));
    }
}

void RuntimeWorld::ReleaseFinishedTerms() {
    const auto* rt=ActiveRuntime();
    std::erase_if(action_terms,[&](const auto& pair){return !rt || !rt->GetActiveLongAction(pair.first);});
}

namespace runtime_detail {
bool ValidPlayerName(std::string_view username) {
    return !username.starts_with("[AI]") && core::ValidUtf8(username,96) &&
           std::none_of(username.begin(),username.end(),[](unsigned char c) { return c<0x20 || c==0x7f; }) &&
           username.find_first_not_of(' ')!=std::string_view::npos;
}

[[nodiscard]] Value MakeDecimalI64(std::int64_t val) {
    if (val < -9007199254740991LL || val > 9007199254740991LL) return Value{std::to_string(val)};
    return sub_detail::DecI64(val);
}

[[nodiscard]] Value MakeDecimalU64(std::uint64_t val) {
    if (val > 9007199254740991ULL) return Value{std::to_string(val)};
    return sub_detail::DecU64(val);
}

[[nodiscard]] Value MakeDecimalF64(double val) {
    return sub_detail::DecF64(val);
}

[[nodiscard]] JsonLimits HostJsonLimits() {
    JsonLimits lim;
    lim.max_bytes = 32u * 1024u * 1024u;
    lim.max_nodes = 1048576u;
    lim.max_string_bytes = 16u * 1024u * 1024u;
    lim.max_container_items = 250000u;
    return lim;
}

[[nodiscard]] std::string SerializeCompactJson(const Value& v) {
    std::string out;
    if (SerializeCanonicalJson(v, out, nullptr, HostJsonLimits()) != JsonError::NONE) {
        return "{}";
    }
    return out;
}

void UpsertField(Value::Object& obj, std::string_view key, Value val) {
    for (auto& [k, v] : obj) {
        if (k == key) {
            v = std::move(val);
            return;
        }
    }
    obj.emplace_back(std::string(key), std::move(val));
}

[[nodiscard]] bool ParseBodyJson(std::string_view raw, Value& out_doc) {
    if (raw.empty()) {
        out_doc = Value{Value::Object{}};
        return true;
    }
    JsonLimits lim;
    lim.max_bytes = 32u * 1024u * 1024u;
    lim.max_nodes = 1048576u;
    lim.max_string_bytes = 16u * 1024u * 1024u;
    return ParseJson(raw, out_doc, nullptr, lim) == JsonError::NONE;
}

[[nodiscard]] external::WorldHttpApiResponse JsonResponse(int status, const Value& payload) {
    return external::WorldHttpApiResponse{
        status, "application/json; charset=utf-8", SerializeCompactJson(payload)};
}

[[nodiscard]] external::WorldHttpApiResponse ErrorResponse(
    int status,
    std::string_view message,
    std::string_view code,
    const Value* details
) {
    Value::Object obj;
    common_detail::PutField(obj, "ok", Value{false});
    common_detail::PutField(obj, "code", Value{std::string(code)});
    common_detail::PutField(obj, "error", Value{std::string(message)});
    if (details != nullptr) {
        common_detail::PutField(obj, "details", *details);
    }
    return JsonResponse(status, common_detail::MakeObject(std::move(obj)));
}

[[nodiscard]] std::string UrlDecode(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char ch = raw[i];
        if (ch == '+') {
            out.push_back(' ');
        } else if (ch == '%' && i + 2u < raw.size()) {
            auto hex_val = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            const int hi = hex_val(raw[i + 1u]);
            const int lo = hex_val(raw[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2u;
                continue;
            }
            out.push_back(ch);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

[[nodiscard]] std::string QueryParam(std::string_view query, std::string_view target) {
    std::size_t pos = 0;
    while (pos < query.size()) {
        const auto amp = query.find('&', pos);
        const auto part = query.substr(
            pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
        const auto eq = part.find('=');
        const auto key = (eq == std::string_view::npos) ? part : part.substr(0, eq);
        if (UrlDecode(key) == target) {
            if (eq == std::string_view::npos) return {};
            return UrlDecode(part.substr(eq + 1u));
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1u;
    }
    return {};
}

[[nodiscard]] bool ReadInt64(const Value& obj, std::string_view key, std::int64_t& out) {
    return sub_detail::ReadI64Json(obj, key, out);
}

[[nodiscard]] bool ReadU64Any(const Value& obj, std::string_view key, std::uint64_t& out) {
    const Value* m = Member(obj, key);
    if (m == nullptr) return false;
    if (const auto* s = std::get_if<std::string>(&m->data)) {
        if (ParseRevisionU64(*s, out)) return true;
    }
    return sub_detail::ReadU64Json(obj, key, out);
}

[[nodiscard]] std::string SanitizeId(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? std::string("world") : out;
}

[[nodiscard]] std::string ActionStateName(ActionState st) {
    switch (st) {
        case ActionState::PROPOSED: return "PROPOSED";
        case ActionState::PREPARED: return "PREPARED";
        case ActionState::RUNNING: return "RUNNING";
        case ActionState::WAITING: return "WAITING";
        case ActionState::COMPLETED: return "COMPLETED";
        case ActionState::REJECTED: return "REJECTED";
        case ActionState::CANCELLED: return "CANCELLED";
        case ActionState::INTERRUPTED: return "INTERRUPTED";
        case ActionState::EXPIRED: return "EXPIRED";
        case ActionState::FAILED: return "FAILED";
    }
    return "UNKNOWN";
}

[[nodiscard]] ActionState ParseActionStateName(std::string_view name, ActionState fallback) {
    if (name == "PROPOSED") return ActionState::PROPOSED;
    if (name == "PREPARED") return ActionState::PREPARED;
    if (name == "RUNNING") return ActionState::RUNNING;
    if (name == "WAITING") return ActionState::WAITING;
    if (name == "COMPLETED") return ActionState::COMPLETED;
    if (name == "REJECTED") return ActionState::REJECTED;
    if (name == "CANCELLED") return ActionState::CANCELLED;
    if (name == "INTERRUPTED") return ActionState::INTERRUPTED;
    if (name == "EXPIRED") return ActionState::EXPIRED;
    if (name == "FAILED") return ActionState::FAILED;
    return fallback;
}

[[nodiscard]] std::string GenerateBootstrapToken(std::string_view prefix) {
    static std::atomic<std::uint64_t> s_counter{1};
    std::random_device rd;
    std::array<std::uint32_t, 8> entropy{};
    for (auto& w : entropy) w = rd();
    std::ostringstream oss;
    oss << prefix << "|" << s_counter.fetch_add(1) << "|"
        << std::chrono::steady_clock::now().time_since_epoch().count();
    for (const auto w : entropy) oss << "|" << w;
    const std::string hash = Sha256::HashPrefixedHex(oss.str());
    const std::size_t colon = hash.find(':');
    const std::string hex = (colon != std::string::npos) ? hash.substr(colon + 1u) : hash;
    return "wlt-" + std::string(prefix) + "-" + hex.substr(0, std::min<std::size_t>(32u, hex.size()));
}

std::string NewPlayerCredential() {
    return "wlp1-"+Sha256::HashPrefixedHex(GenerateBootstrapToken("player")+GenerateBootstrapToken("session")).substr(7);
}

[[nodiscard]] std::string MaskTokenHint(std::string_view token) {
    if (token.size() <= 10u) return "****";
    return std::string(token.substr(0, 8u)) + "****" + std::string(token.substr(token.size() - 4u));
}

const HostRuleSpec* TimedRule(const RuntimeWorld& world,RuleId rule) {
    for (const auto& spec:world.rules) if (spec.rule_id==rule) return spec.Timed() ? &spec : nullptr;
    return nullptr;
}

Value PendingActions(const RuntimeWorld& world,std::optional<u64> actor,const std::vector<RuleId>* allowed,const blueprint_play::Perception* sight) {
    Value::Array entries;
    const auto* runtime=world.ActiveRuntime();
    if (!runtime || world.definition_session) return Value(std::move(entries));
    const auto now=runtime->GetWorldTime();
    for (const auto& item:runtime->ActiveActions()) {
        const auto& req=item.request;
        if ((actor && *actor!=req.actor.value) ||
            (allowed && std::find(allowed->begin(),allowed->end(),req.rule_id)==allowed->end())) continue;
        const auto* rule=world.PendingRule(item);
        if (!rule) continue;
        const auto end=rule->Due(item.started_time);
        if (!end) continue;
        entries.emplace_back(Value::Object{
            {"action_id",Value(std::to_string(item.action_id))},{"rule_id",Value(std::to_string(req.rule_id))},
            {"actor_id",Value(std::to_string(req.actor.value))},{"target_id",!sight || sight->Entity(req.target.value) ? Value(std::to_string(req.target.value)) : Value{}},
            {"title",Value(rule->title.empty() ? rule->name : rule->title)},{"state",Value(ActionStateName(item.state))},
            {"terms_locked",Value(world.action_terms.contains(item.action_id))},
            {"started_at",MakeDecimalI64(item.started_time)},{"due_at",MakeDecimalI64(*end)},
            {"remaining",MakeDecimalI64(*end>now ? *end-now : 0)},{"cancellable",Value(rule->cancellable)}});
        const auto field=world.field_defs.find(rule->cost_field_id);
        if (field!=world.field_defs.end() && (!sight || field->second.visibility=="affiliated" ||
            (field->second.visibility=="public" && sight->Field(field->first)))) {
            const auto& label=field->second.label.empty()?field->second.name:field->second.label;
            core::i64 amount{};
            if (core::ParseJsonInteger(rule->cost_expr,amount) && amount>=rule->spent_at_start)
                std::get<Value::Object>(entries.back().data).emplace_back("reserve",Value(Value::Object{
                    {"field_id",sub_detail::DecU64(field->first)},{"label",Value(label)},{"amount",MakeDecimalI64(amount)},
                    {"spent",MakeDecimalI64(rule->spent_at_start)},{"refundable",MakeDecimalI64(amount-rule->spent_at_start)}}));
        }
    }
    return Value(std::move(entries));
}

bool SettleDue(RuntimeWorld& world,std::string& reason,const CompletionSink& sink) {
    auto* runtime=world.ActiveRuntime();
    if (!runtime || world.definition_session) return true;
    const auto now=runtime->GetWorldTime();
    std::map<std::pair<WorldTime,ActionId>,ActiveLongAction> due;
    for (const auto& item:runtime->ActiveActions()) {
        const auto* rule=world.PendingRule(item);
        if (!rule || item.state!=ActionState::RUNNING) continue;
        const auto end=rule->Due(item.started_time);
        if (!end) {reason="持续行动结束时间越界";return false;}
        if (*end<=now) due.emplace(std::pair{*end,item.action_id},item);
    }
    for (const auto& [key,item]:due) {
        std::optional<WorldSnapshot> before;
        if (sink) before=runtime->Snapshot();
        world.CaptureComputation(item.request.rule_id,item.action_id);
        const auto receipt=runtime->AdvanceLongAction(key.second,ActionState::COMPLETED,
                                                      std::nullopt,world.next_action_req_seq++);
        if (!receipt.Succeeded() || receipt.state!=ActionState::COMPLETED) {
            reason="持续行动 "+std::to_string(key.second)+" 到期后无法完成";
            if (!receipt.reason.empty()) reason+="，"+receipt.reason;
            return false;
        }
        if (sink) sink(*before,runtime->Snapshot(),item,receipt);
        world.action_terms.erase(item.action_id);
    }
    return true;
}

[[nodiscard]] ActionReceipt SubmitSessionAction(RuntimeWorld& sess, const ActionRequest& req) {
    ActionReceipt receipt;
    if (sess.definition_session) {
        std::shared_ptr<const ActionReceipt> rc_ptr;
        std::string serr;
        sess.observed_inputs.clear();
        sess.observed_revision=0;
        const auto err = sess.definition_session->SubmitAction(req, &rc_ptr, &serr,
            req.rule_id>=5000?&sess.observed_inputs:nullptr);
        if (rc_ptr && !sess.observed_inputs.empty()) sess.observed_revision=rc_ptr->revision;
        if (!rc_ptr) {
            receipt.error_code = err;
            receipt.state = ActionState::REJECTED;
            receipt.reason = std::move(serr);
            return receipt;
        }
        receipt = *rc_ptr;
    } else if (sess.runtime && TimedRule(sess,req.rule_id)) {
        auto start=req;
        start.requested_state=ActionState::RUNNING;
        receipt=sess.runtime->StartLongAction(start);
    } else if (sess.runtime) {
        receipt = sess.runtime->SubmitAction(req);
    }
    if (receipt.Succeeded() && (receipt.state == ActionState::REJECTED || receipt.state == ActionState::FAILED))
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
    return receipt;
}

[[nodiscard]] bool MatchWorldSubpath(
    std::string_view path,
    std::string_view suffix,
    std::string& out_world_key
) {
    constexpr std::string_view kPrefix = "/api/v1/worlds/";
    if (!path.starts_with(kPrefix) || !path.ends_with(suffix)) return false;
    if (path.size() <= kPrefix.size() + suffix.size()) return false;
    const std::string_view mid = path.substr(kPrefix.size(), path.size() - kPrefix.size() - suffix.size());
    if (mid.find('/') != std::string_view::npos) return false;
    out_world_key = UrlDecode(mid);
    return !out_world_key.empty();
}

[[nodiscard]] core::u64 NowMonotonicMs() noexcept {
    return static_cast<core::u64>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool IsObserverPackage(const RuntimeWorld& session, const WorldPackageLoader& loader) {
    if (!session.definition_session || session.gameplay || !session.projection ||
        session.projection->IsSpatial()) return false;
    const auto* pkg=loader.FindPackage(session.package_id,session.package_content_id);
    return pkg && pkg->lock_verified && !pkg->is_spatial && pkg->AvailableOn(package::PackageExecutionPlatform());
}

bool BindPackagePlay(RuntimeWorld& world,const LoadedWorldPackage& pkg,std::string& error) {
    if (!world.ObjectPackage()) return true;
    std::vector<HostRuleSpec> actions;
    std::set<std::string> names;
    for (const auto& model:pkg.external_models) {
        if (!model.frame || !model.frame->interactive) continue;
        const auto& entry=model.action;
        HostRuleSpec rule;
        rule.engine_kind="package";
        rule.rule_id=model.rule_id;
        rule.name=DeclaredState::Text(entry,"name");
        rule.title=DeclaredState::Text(entry,"title",rule.name);
        rule.description=DeclaredState::Text(entry,"description");
        if (!names.insert(rule.name).second || !kernel::definition_detail::Identifier(rule.name) ||
            (Member(entry,"target") && !common_detail::ReadBool(entry,"target",rule.require_target))) {
            error="世界包行动标识重复或目标声明无效 "+rule.name;
            return false;
        }
        if (const auto* arguments=Member(entry,"arguments")) {
            if (!rule.arguments.Read(*arguments,rule.require_target,error)) return false;
            if (rule.arguments.Writes()) {
                error="扩展行动的输出由模型的 writes 指定";
                return false;
            }
        }
        std::set<std::string> consumed;
        if (const auto* communication=Member(entry,"communication")) {
            if (!rule.arguments.ReadCommunication(*communication,rule.require_target,error)) return false;
            for (const auto& port:rule.arguments.ports)
                if (rule.arguments.communication->Uses(port.id)) consumed.insert(port.id);
        }
        for (const auto& port:model.frame->ports) {
            if (port.scope=="target" || port.scope=="target_id" || port.scope=="linked") rule.require_target=true;
            if (port.scope!="argument") continue;
            const auto it=std::find_if(rule.arguments.ports.begin(),rule.arguments.ports.end(),
                [&](const auto& argument){return argument.id==port.key;});
            if (it==rule.arguments.ports.end()) {
                error=rule.name+" 的模型引用了未定义的行动参数 "+port.key;
                return false;
            }
            consumed.insert(port.key);
        }
        if (model.kind=="wasm" && consumed.size()!=rule.arguments.ports.size()) {
            error=rule.name+" 有未接入 Wasm 端口的行动参数";
            return false;
        }
        for (const auto& [_,scope]:model.frame->outputs) if (scope=="target") rule.require_target=true;
        actions.push_back(std::move(rule));
    }
    world.rules=std::move(actions);
    if (!world.rule_bridge) world.rule_bridge=std::make_shared<HostRuleRuntimeBridge>();
    world.rule_bridge->fields=world.field_defs;
    world.rule_bridge->entity_labels=world.entity_labels;
    if (!world.subsystems) world.subsystems=std::make_unique<HostWorldDomainSubsystems>();
    BlueprintDescriptor definition;
    definition.rules=world.rules;
    if (!blueprint_play::Compile(Member(pkg.definition_catalog_json,"gameplay"),definition,&world,error) ||
        !blueprint_play::BindApplication(Member(pkg.definition_catalog_json,"application"),definition,&world,error) ||
        !blueprint_play::ReadViews(Member(pkg.definition_catalog_json,"views"),definition,&world,error)) return false;
    world.gameplay=std::move(definition.gameplay);
    world.application=std::move(definition.application);
    world.views=std::move(definition.views);
    return true;
}

bool BindPackageInstance(RuntimeWorld& sess, const LoadedWorldPackage& pkg,
                         package::WorldPackageInstantiationResult instance,std::string& error) {
    // Both fresh Studio instances and independent game images need the same
    // field bindings. Preserve visibility settings restored from a saved game.
    if (sess.field_defs.empty()) {
        std::set<std::string> used_field_names;
        for (const auto& fb : instance.session->WorldDefinition().fields) {
            HostFieldSchemaSpec fs;
            fs.field_id = fb.field_id;
            fs.name = used_field_names.contains(fb.key.second)
                ? (fb.key.first + "_" + fb.key.second)
                : fb.key.second;
            used_field_names.insert(fs.name);
            fs.label = fs.name;
            fs.kind = (fb.kind == PropertyValueKind::BOOLEAN) ? "bool"
                : (fb.kind == PropertyValueKind::REAL) ? "real"
                : (fb.kind == PropertyValueKind::TEXT) ? "text" : "int";
            fs.visibility = "public";
            if (const auto* state=instance.shared_state->object_state.get()) {
                const auto it=state->properties.find(fb.key.second);
                if (it!=state->properties.end()) {
                    fs.label=it->second.label;
                    fs.unit=it->second.definition.unit;
                    fs.visibility=it->second.published?"public":"author_only";
                }
            }
            sess.field_defs.emplace(fs.field_id, std::move(fs));
        }
    }
    if (instance.shared_state && instance.shared_state->object_state) {
        std::int32_t index{};
        for (const auto& object:instance.session->WorldDefinition().entities) {
            const kernel::PersistentIdentity id{object.id};
            if (sess.entity_labels.contains(id)) continue;
            HostEntityLabelSpec label;
            label.grid_x=(index%8)*4+2;
            label.grid_y=(index/8)*3+2;
            ++index;
            for (const auto& field:object.overrides) {
                if (field.field.first!="meta") continue;
                if (const auto* text=std::get_if<std::string>(&field.value.data)) {
                    if (field.field.second=="name") label.name=*text;
                    if (field.field.second=="class_tag") label.category=*text;
                }
            }
            sess.entity_labels.emplace(id,std::move(label));
        }
    }
    sess.native_extensions=std::move(instance.native_extensions);
    sess.play=!pkg.extension.empty() && pkg.native_extensions?pkg.native_extensions->Find<PlayExtension>("play",pkg.extension):nullptr;
    if (!pkg.extension.empty() && (!sess.play || sess.play->id!=pkg.extension)) {
        error="作品没有声明所需的玩家扩展 "+pkg.extension;
        return false;
    }
    sess.presenter=sess.play?presentation::Entry(*sess.play,pkg.renderer_binding_json,pkg.native_extensions):std::string(presentation::objects);
    if (sess.presenter.empty()) {error="作品指定的表现组件没有安装";return false;}
    sess.kinematics.Bind(sess.play && sess.play->motion?sess.play->motion():nullptr);
    sess.definition_session = std::move(instance.session);
    sess.generic_shared = std::move(instance.shared_state);
    sess.projection = std::move(instance.projection);
    sess.loaded_native_libs = std::move(instance.loaded_native_libs);
    sess.loaded_wasm_modules = std::move(instance.loaded_wasm_modules);
    sess.loaded_workers = std::move(instance.loaded_workers);
    sess.package_content_id = pkg.content_digest;
    sess.dependency_lock = std::move(instance.dependency_lock);
    sess.enabled_tick_rules = sess.generic_shared->ordering;
    sess.extension_schedule = sess.generic_shared->schedule;
    sess.observed_inputs.clear();
    sess.observed_revision=0;
    sess.package_version=pkg.version_text;
    for (const auto& model:pkg.external_models) if (model.rule_id && model.every) {
        if (!sess.extension_schedule.emplace(model.rule_id,std::make_pair(model.every,model.offset)).second) {
            error="A scheduled rule was declared more than once";
            return false;
        }
        sess.enabled_tick_rules.push_back(model.rule_id);
    }
    sess.world_tick_phase = 0;
    sess.last_stream_synced_rev = 0;
    sess.stream_snapshot.reset();
    sess.aoi_index = external::ChunkedSpatialAoiIndex(16.0f, pkg.dimensions == 3, 2, pkg.dimensions == 3 ? 2 : 0);
    return BindPackagePlay(sess,pkg,error);
}

[[nodiscard]] bool RestorePackageInstance(const package::WorldPackageLoader& loader, RuntimeWorld& sess,
                                          const WorldCheckpoint& checkpoint, std::string& error,
                                          bool rotate_store) {
    const auto* pkg = loader.FindPackage(sess.package_id, sess.package_content_id);
    if (!pkg || (!sess.package_content_id.empty() && sess.package_content_id != pkg->content_digest)) {
        error = "Saved world requires the installed package with matching content: " + sess.package_id;
        return false;
    }
    auto instance = loader.InstantiatePackage(sess.package_id, checkpoint.address, sess.package_params, {}, sess.package_content_id,
                                              sess.dependency_lock ? &*sess.dependency_lock : nullptr);
    if (!instance.ok || !instance.session) {
        error = instance.error_message;
        return false;
    }
    if (instance.session->RestoreCheckpointChecked(checkpoint, &error) != ErrorCode::SUCCESS) return false;
    if (instance.projection) instance.projection->SyncFromSnapshot(instance.session->Runtime().Snapshot());
    if (rotate_store && sess.durable_store && sess.durable_store->IsOpen() &&
        sess.durable_store->RotateCheckpoint(checkpoint, &error) != ErrorCode::SUCCESS) return false;
    return BindPackageInstance(sess,*pkg,std::move(instance),error);
}

bool EncodeObjectAction(const RuntimeWorld& world,RuleId id,PersistentIdentity target,const Value* args,
                        std::string& body,std::string& error) {
    const auto found=std::find_if(world.rules.begin(),world.rules.end(),[&](const auto& entry){
        return entry.engine_kind=="package" && entry.rule_id==id;
    });
    if (!world.ObjectPackage() || found==world.rules.end()) {
        error="请选择世界包开放的行动";
        return false;
    }
    if (blueprint_play::UsesTarget(*found)!=target.IsValid()) {
        error=target.IsValid()?"这项行动不接收目标":"请提供这项行动的目标";
        return false;
    }
    std::string encoded;
    if (!found->arguments.Empty()) {
        if (!found->arguments.Encode(args,encoded,error)) return false;
    } else if (args && *args!=Value(Value::Object{}) && *args!=Value("") && *args!=Value("{}")) {
        error="这项行动不接收参数";
        return false;
    }
    body=EncodePackageOpParams(encoded);
    return true;
}

[[nodiscard]] std::string EncodePackageOpParams(std::string_view raw_json) {
    std::string enc;
    const Value wrapped = Value(Value::Object{{"payload", Value{raw_json.empty() ? std::string("{}") : std::string(raw_json)}}});
    if (narrative::EncodeOperationParameters(wrapped, enc) == ValueError::NONE) {
        return enc;
    }
    return std::string(raw_json);
}

[[nodiscard]] PersistentIdentity FindPlayerEntityByName(
    const RuntimeWorld& world,
    const WorldSnapshot& snap,
    std::string_view name
) {
    if (!world.generic_shared || world.generic_shared->participant_class.empty()) return {};
    for (const auto& [pid, est] : snap.entities) {
        const auto ct = est.fields.find(package::ObjectMetadata::ClassTag);
        if (ct == est.fields.end()) continue;
        const auto* cs = std::get_if<std::string>(&ct->second.StorageValue());
        if (!cs || *cs != world.generic_shared->participant_class) continue;
        const auto nt = est.fields.find(package::ObjectMetadata::Name);
        if (nt != est.fields.end()) {
            if (const auto* ns = std::get_if<std::string>(&nt->second.StorageValue()); ns && *ns == name) {
                return pid;
            }
        }
    }
    return {};
}

} // namespace runtime_detail

} // namespace worldloom::apps
