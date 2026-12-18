#pragma once
#include <worldloom/sdk/v1/value.hpp>
#include "action_arguments.hpp"

#include "population.hpp"

#include "computation.hpp"

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_presentation.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/narrative/actor_control_handoff_service.hpp>
#include <worldloom/narrative/episodic_memory_store.hpp>
#include <worldloom/narrative/epistemic_belief_graph.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>
#include <worldloom/sensory/raycast_los.hpp>
#include <worldloom/sensory/subscription_delivery_service.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


namespace worldloom::apps {

namespace blueprint_play { struct Definition; }



// ============================================================================
// 1. Self-Describing World Schema, Categories, Entity Metadata & Relation Types
// ============================================================================

struct HostFieldSchemaSpec {
    core::u32 field_id{0};
    std::string name{};
    std::string label{};
    std::string kind{"int"};          // "bool" | "int" | "real" | "text"
    std::string unit{};
    std::string visibility{"public"}; // "public" | "affiliated" | "author_only"
    std::optional<double> min_val{};
    std::optional<double> max_val{};
    std::string semantic{};

    [[nodiscard]] bool Accepts(const kernel::PropertyValue& value) const {
        const auto& storage=value.StorageValue();
        if (kind=="text") return std::holds_alternative<std::string>(storage);
        if (kind=="bool") return std::holds_alternative<bool>(storage);
        double number{};
        if (const auto* v=std::get_if<core::i64>(&storage); v && kind=="int") number=static_cast<double>(*v);
        else if (const auto* real=std::get_if<core::f64>(&storage); real && kind=="real") number=*real;
        else return false;
        return std::isfinite(number) && (!min_val || number>=*min_val) && (!max_val || number<=*max_val);
    }

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "field_id", sub_detail::DecU64(field_id));
        core::common_detail::PutField(o, "name", core::Value{name});
        core::common_detail::PutField(o, "label", core::Value{label.empty() ? name : label});
        core::common_detail::PutField(o, "kind", core::Value{kind});
        core::common_detail::PutField(o, "unit", core::Value{unit});
        core::common_detail::PutField(o, "visibility", core::Value{visibility});
        if (!semantic.empty()) core::common_detail::PutField(o,"semantic",core::Value{semantic});
        if (min_val.has_value()) core::common_detail::PutField(o, "min_val", sub_detail::DecF64(*min_val));
        if (max_val.has_value()) core::common_detail::PutField(o, "max_val", sub_detail::DecF64(*max_val));
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, HostFieldSchemaSpec& out) {
        std::uint64_t fid = 0;
        if (!sub_detail::ReadU64Json(v, "field_id", fid) || fid == 0) return false;
        out.field_id = static_cast<core::u32>(fid);
        if (!core::common_detail::ReadString(v, "name", out.name) || out.name.empty()) return false;
        (void)core::common_detail::ReadString(v, "label", out.label);
        if (out.label.empty()) out.label = out.name;
        (void)core::common_detail::ReadString(v, "kind", out.kind);
        (void)core::common_detail::ReadString(v, "unit", out.unit);
        (void)core::common_detail::ReadString(v, "visibility", out.visibility);
        if (out.kind.empty()) out.kind = "int";
        if (out.visibility.empty()) out.visibility = "public";
        if (core::Member(v,"semantic") && (!core::common_detail::ReadString(v,"semantic",out.semantic) ||
            out.semantic.empty() || !core::ValidUtf8(out.semantic,96))) return false;
        double mv = 0.0;
        if (core::Member(v,"min_val")) {
            if (!sub_detail::ReadF64Json(v,"min_val",mv)) return false;
            out.min_val=mv;
        }
        if (core::Member(v,"max_val")) {
            if (!sub_detail::ReadF64Json(v,"max_val",mv)) return false;
            out.max_val=mv;
        }
        if ((out.min_val || out.max_val) && out.kind!="int" && out.kind!="real") return false;
        if (out.min_val && out.max_val && *out.min_val>*out.max_val) return false;
        return true;
    }
};

struct HostCategorySpec {
    std::string id{};
    std::string label{};
    std::string color{"#82d4cc"};

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "id", core::Value{id});
        core::common_detail::PutField(o, "label", core::Value{label.empty() ? id : label});
        core::common_detail::PutField(o, "color", core::Value{color});
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, HostCategorySpec& out) {
        if (!core::common_detail::ReadString(v, "id", out.id) || out.id.empty()) return false;
        (void)core::common_detail::ReadString(v, "label", out.label);
        if (out.label.empty()) out.label = out.id;
        (void)core::common_detail::ReadString(v, "color", out.color);
        if (out.color.empty()) out.color = "#82d4cc";
        return true;
    }
};

struct HostRelationTypeSpec {
    core::u64 type_id{0};
    std::string name{};
    std::string label{};
    std::string from_role{"from"};
    std::string to_role{"to"};
    bool allow_self_loop{true};
    std::vector<RelationField> attributes{};

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "type_id", sub_detail::DecU64(type_id));
        core::common_detail::PutField(o, "name", core::Value{name});
        core::common_detail::PutField(o, "label", core::Value{label.empty() ? name : label});
        core::common_detail::PutField(o, "from_role", core::Value{from_role});
        core::common_detail::PutField(o, "to_role", core::Value{to_role});
        core::common_detail::PutField(o, "allow_self_loop", core::Value{allow_self_loop});
        if (!attributes.empty()) o.emplace_back("attributes",RelationField::Write(attributes));
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, HostRelationTypeSpec& out) {
        if (!sub_detail::ReadU64Json(v, "type_id", out.type_id) || out.type_id == 0) return false;
        if (!core::common_detail::ReadString(v, "name", out.name) || out.name.empty()) return false;
        (void)core::common_detail::ReadString(v, "label", out.label);
        if (out.label.empty()) out.label = out.name;
        (void)core::common_detail::ReadString(v, "from_role", out.from_role);
        (void)core::common_detail::ReadString(v, "to_role", out.to_role);
        (void)core::common_detail::ReadBool(v, "allow_self_loop", out.allow_self_loop);
        if (!RelationField::Read(core::Member(v,"attributes"),out.attributes)) return false;
        if (out.from_role.empty()) out.from_role = "from";
        if (out.to_role.empty()) out.to_role = "to";
        return true;
    }
};

struct HostEntityLabelSpec {
    std::string name{};
    std::string category{"entity"};
    std::int32_t grid_x{2};
    std::int32_t grid_y{2};
    std::optional<double> canvas_x{};
    std::optional<double> canvas_y{};
    bool retired{false};

    [[nodiscard]] core::Value ToValue(core::u64 id_val) const {
        core::Value::Object o;
        core::common_detail::PutField(o, "id", sub_detail::DecU64(id_val));
        core::common_detail::PutField(o, "name", core::Value{name});
        core::common_detail::PutField(o, "category", core::Value{category});
        core::common_detail::PutField(o, "grid_x", sub_detail::DecI64(grid_x));
        core::common_detail::PutField(o, "grid_y", sub_detail::DecI64(grid_y));
        if (canvas_x.has_value()) core::common_detail::PutField(o, "canvas_x", sub_detail::DecF64(*canvas_x));
        if (canvas_y.has_value()) core::common_detail::PutField(o, "canvas_y", sub_detail::DecF64(*canvas_y));
        core::common_detail::PutField(o, "retired", core::Value{retired});
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, core::u64& out_id, HostEntityLabelSpec& out) {
        if (!sub_detail::ReadU64Json(v, "id", out_id) || out_id == 0) return false;
        if (!core::common_detail::ReadString(v, "name", out.name)) return false;
        (void)core::common_detail::ReadString(v, "category", out.category);
        if (out.category.empty()) out.category = "entity";
        std::int64_t gx = 2, gy = 2;
        if (sub_detail::ReadI64Json(v, "grid_x", gx)) out.grid_x = static_cast<std::int32_t>(gx);
        if (sub_detail::ReadI64Json(v, "grid_y", gy)) out.grid_y = static_cast<std::int32_t>(gy);
        double cx = 0.0, cy = 0.0;
        if (sub_detail::ReadF64Json(v, "canvas_x", cx)) out.canvas_x = cx;
        if (sub_detail::ReadF64Json(v, "canvas_y", cy)) out.canvas_y = cy;
        (void)core::common_detail::ReadBool(v, "retired", out.retired);
        return true;
    }
};

[[nodiscard]] inline std::map<core::u64, HostRelationTypeSpec> DefaultRelationTypes() {
    return {{1,{1,"connected_to","关系","from","to",true}}};
}

[[nodiscard]] inline std::map<std::string, HostCategorySpec> DefaultCategories() {
    return {{"entity",{"entity","对象","#82d4cc"}}};
}

[[nodiscard]] inline kernel::RelationOptions BuildSessionRelationOptions(
    const std::map<core::u64, HostRelationTypeSpec>& rel_types
) {
    kernel::RelationOptions opts;
    opts.limits.source = {"worldloom.host.relations", 1, 1};
    opts.limits.max_type_declarations = 64;
    opts.limits.max_facts = 65536;
    opts.limits.max_effects_per_settlement = 4096;
    const auto active_map = rel_types.empty() ? DefaultRelationTypes() : rel_types;
    for (const auto& [tid, spec] : active_map) {
        kernel::RelationTypeDefinition def;
        def.key = kernel::RelationTypeKey{tid, 1};
        def.meaning = spec.name;
        def.source = {"worldloom.host.relations", 1, tid};
        def.roles = {
            kernel::RelationRoleDefinition{1, spec.from_role.empty() ? "from" : spec.from_role, 0, 1, false},
            kernel::RelationRoleDefinition{2, spec.to_role.empty() ? "to" : spec.to_role, 0, 1, false},
        };
        def.attributes.emplace(1, kernel::RelationAttributeDefinition{
            1, kernel::PropertyValueKind::TEXT, false, "note", ""});
        core::u32 attribute=2;
        for (const auto& field:spec.attributes) {
            def.attributes.emplace(attribute,kernel::RelationAttributeDefinition{
                attribute,field.Kind(),false,field.name,field.unit});
            ++attribute;
        }
        def.allow_entity_across_roles = spec.allow_self_loop;
        opts.types.emplace(def.key, std::move(def));
    }
    return opts;
}

// ============================================================================
// 2. Data-Driven, Wasm-FFI & Coupled-Solver Executable Rule Engine
// ============================================================================

struct HostDeclarativeOp {
    // selector: "actor" | "target" | "target_or_actor" | "target_or_first_category:<cat>"
    //         | "entity:<id>" | "category:<cat>" | "relation_edges:<type_name>"
    std::string selector{"actor"};
    core::u32 field_id{1};
    core::u32 secondary_field_id{0};
    // op: "set" | "add" | "cycle" | "when" | "set_bool" | "transfer_to_target" | "conditional_set" | "graph_flow" | "create_relation"
    std::string op{"add"};
    // Supports integer literal, "$param", "$policy:<key>:<default>"
    std::string amount_expr{"1"};
    std::optional<std::int64_t> min_guard{};
    std::int64_t threshold{0};
    std::int64_t true_val{0};
    std::int64_t false_val{0};
    bool bool_val{true};
    std::string relation_type{"connected_to"};
    std::optional<core::Value> literal{};
    std::string label{};
    chronology::Schedule schedule{};

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "selector", core::Value{selector});
        core::common_detail::PutField(o, "field_id", sub_detail::DecU64(field_id));
        if (secondary_field_id != 0) {
            core::common_detail::PutField(o, "secondary_field_id", sub_detail::DecU64(secondary_field_id));
        }
        core::common_detail::PutField(o, "op", core::Value{op});
        if (literal) core::common_detail::PutField(o,"literal",*literal);
        else core::common_detail::PutField(o, "amount_expr", core::Value{amount_expr});
        if (!label.empty()) core::common_detail::PutField(o,"label",core::Value(label));
        if (!schedule.Default()) o.emplace_back("schedule",schedule.ToValue());
        if (min_guard.has_value()) core::common_detail::PutField(o, "min_guard", sub_detail::DecI64(*min_guard));
        core::common_detail::PutField(o, "threshold", sub_detail::DecI64(threshold));
        core::common_detail::PutField(o, "true_val", sub_detail::DecI64(true_val));
        core::common_detail::PutField(o, "false_val", sub_detail::DecI64(false_val));
        core::common_detail::PutField(o, "bool_val", core::Value{bool_val});
        if (!relation_type.empty()) core::common_detail::PutField(o, "relation_type", core::Value{relation_type});
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, HostDeclarativeOp& out) {
        (void)core::common_detail::ReadString(v, "selector", out.selector);
        std::uint64_t fid = 1, sfid = 0;
        if (sub_detail::ReadU64Json(v, "field_id", fid)) out.field_id = static_cast<core::u32>(fid);
        if (sub_detail::ReadU64Json(v, "secondary_field_id", sfid)) out.secondary_field_id = static_cast<core::u32>(sfid);
        (void)core::common_detail::ReadString(v, "op", out.op);
        (void)core::common_detail::ReadString(v,"label",out.label);
        out.schedule={};
        if (const auto* timing=core::Member(v,"schedule")) {
            std::string error;
            if (!out.schedule.Read(*timing,error)) return false;
        }
        if (const auto* value=core::Member(v,"literal")) {
            if (out.op!="set" || core::Member(v,"amount_expr")) return false;
            out.literal=*value;
            out.amount_expr.clear();
        } else (void)core::common_detail::ReadString(v,"amount_expr",out.amount_expr);
        std::int64_t mg = 0;
        if (sub_detail::ReadI64Json(v, "min_guard", mg)) out.min_guard = mg;
        (void)sub_detail::ReadI64Json(v, "threshold", out.threshold);
        (void)sub_detail::ReadI64Json(v, "true_val", out.true_val);
        (void)sub_detail::ReadI64Json(v, "false_val", out.false_val);
        (void)core::common_detail::ReadBool(v, "bool_val", out.bool_val);
        (void)core::common_detail::ReadString(v, "relation_type", out.relation_type);
        return !out.op.empty();
    }
};

// The serialized model and its content lock always travel with the executable rule.
struct BoundComputation {
    core::Value graph;
    core::Value lock;
    std::shared_ptr<const computation::Program> program;
};

struct RelationChange {
    enum class Role { Fixed, Actor, Target };
    struct Subject {
        Role role{Role::Fixed};
        kernel::PersistentIdentity object{};
    };
    Subject from,to;
    std::string label;
    bool connect{};
    bool renew{};
    RelationTerm term{};
    struct Transfer {
        std::string name;
        Subject subject;
        core::u32 field{};
        bool accumulate{};
    };
    std::vector<Transfer> transfers{};
    chronology::Schedule schedule{};
    bool require_change{};
    struct Guard {
        Subject subject;
        core::u32 field{};
        bool expected{};
    };
    std::optional<Guard> guard;
    core::Value source;
};

struct LawObservation {
    using Value=core::Value;
    using Id=kernel::PersistentIdentity;
    using Property=kernel::PropertyValue;
    const kernel::ActionSnapshot& boundary;
    Value::Array* target{};
    std::size_t ordinal{};

    void Record(Id owner,core::u32 field,std::string_view op,const Property& amount,bool additive,
                Id other={},core::u32 source=0,const HostDeclarativeOp* law=nullptr,
                const std::string& argument={}) const {
        if (!target) return;
        Value::Array reads;
        const auto read=[&](const char* port,Id id,core::u32 key) {
            Value::Object origin{{"port",Value(port)},{"entity",Value(std::to_string(id.value))},
                {"field",sub_detail::DecU64(key)}};
            if (const auto initial=boundary.ReadField(id,key))
                origin.emplace_back("value",sub_detail::PropToJson(*initial));
            reads.emplace_back(std::move(origin));
        };
        if (additive || op=="cycle") read("initial",owner,field);
        if (source && other.IsValid()) read(op=="transfer_to_target"?"sender":"condition",other,source);
        Value::Object row{{"law",Value(std::string(op))},{"executed",Value(true)},
            {"entity",Value(std::to_string(owner.value))},{"field",sub_detail::DecU64(field)},
            {"writes",Value(additive?"add":"set")},{"amount",sub_detail::PropToJson(amount)},
            {"reads",Value(std::move(reads))}};
        if (law) {
            row.emplace_back("ordinal",sub_detail::DecU64(ordinal));
            row.emplace_back("selector",Value(law->selector));
            if (!law->label.empty()) row.emplace_back("label",Value(law->label));
            if (!law->schedule.Default()) row.emplace_back("schedule",law->schedule.ToValue());
            if (op=="cycle") row.emplace_back("period",sub_detail::DecI64(law->threshold));
            if (op=="when" || op=="conditional_set" || op=="graph_flow") {
                row.emplace_back("threshold",sub_detail::DecI64(law->threshold));
                row.emplace_back("comparison",Value(op=="when"?"ge":"gt"));
            }
            if (law->min_guard) row.emplace_back("minimum",sub_detail::DecI64(*law->min_guard));
            if (!law->literal && law->amount_expr.starts_with("$")) row.emplace_back("input",Value(law->amount_expr));
        }
        if (!argument.empty()) row.emplace_back("input",Value(argument));
        target->emplace_back(std::move(row));
    }
};

// The platform editor is outside the exact JSON identifier range exposed
// to applications. Its identity is never allocated to an authored action.
inline constexpr kernel::RuleId AuthorMutationRule=core::u64{1}<<std::numeric_limits<double>::digits;
inline constexpr kernel::RuleId MaxApplicationRule=AuthorMutationRule-1;

struct HostRuleSpec {
    kernel::RuleId rule_id{0};
    std::string name{};
    std::string title{};
    std::string mode{"immediate"};        // "immediate" | "long"
    std::string engine_kind{"declarative"};
    std::string description{};
    std::string param_hint{};
    std::int64_t advance_time_delta{0};
    bool require_target{false};
    core::u32 cost_field_id{0};
    std::string cost_expr{};
    std::string reject_reason{"precondition_failed"};
    std::vector<HostDeclarativeOp> ops{};
    std::shared_ptr<const BoundComputation> calculation{};
    std::vector<RelationChange> links;
    std::vector<population::Change> population_changes;
    ActionArguments arguments;
    package::native::Dependencies native_extensions;

    [[nodiscard]] bool BindRelations(const core::Value& rows,std::string& error);
    [[nodiscard]] bool ProjectRelations(const kernel::ActionSnapshot& snap,kernel::ActionEvaluation& effects,
                                        std::string& error) const;

    [[nodiscard]] bool BindComputation(const core::Value& graph, std::string& error);
    [[nodiscard]] bool CheckComputation(const std::map<core::u32,HostFieldSchemaSpec>& properties,
                                        const std::set<core::u64>& entities, std::string& error) const;

    std::shared_ptr<const chronology::Timeline> timeline{};
    [[nodiscard]] bool UsesTimeline() const {
        for (const auto& operation:ops) if (!operation.schedule.domain.empty()) return true;
        for (const auto& change:links) if (!change.schedule.domain.empty()) return true;
        if (calculation && computation::UsesTimeline(*calculation->program)) return true;
        return std::any_of(population_changes.begin(),population_changes.end(),[](const auto& change){
            return !change.schedule.domain.empty() || (change.calculation && computation::UsesTimeline(*change.calculation));
        });
    }

    core::u64 interval_ms{};
    core::i64 duration{};
    core::i64 spent_at_start{};
    bool cancellable{true};

    [[nodiscard]] bool Timed() const noexcept {return mode=="long" && duration>0;}
    [[nodiscard]] std::optional<kernel::WorldTime> Due(kernel::WorldTime start) const {
        if (!Timed() || start>(std::numeric_limits<kernel::WorldTime>::max)()-duration) return {};
        return start+duration;
    }

    bool advances_clock{};
    [[nodiscard]] bool IsAdvance() const noexcept {return advances_clock;}
    [[nodiscard]] static HostRuleSpec Advance(kernel::RuleId id,std::string key,std::string label,core::i64 delta=1) {
        HostRuleSpec rule;
        rule.advances_clock=true;
        rule.rule_id=id;
        rule.name=std::move(key);
        rule.title=std::move(label);
        rule.advance_time_delta=delta;
        return rule;
    }
    [[nodiscard]] static kernel::RuleId Allocate(const std::vector<HostRuleSpec>& rules) {
        kernel::RuleId id=1;
        while (std::any_of(rules.begin(),rules.end(),[&](const auto& r){return r.rule_id==id;})) ++id;
        return id;
    }

    [[nodiscard]] bool SetInterval(const core::Value& value,std::string& error) {
        const auto* decimal=std::get_if<core::Decimal>(&value.data);
        core::u64 interval{};
        if (!IsAdvance() || engine_kind!="declarative" || mode!="immediate" ||
            advance_time_delta<1 || !decimal ||
            !core::ParseJsonInteger(decimal->text,interval) || interval>86400000) {
            error="自动演化间隔应为 1 至 86400000 毫秒，0 为手动";
            return false;
        }
        interval_ms=interval;
        return true;
    }

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "rule_id", sub_detail::DecU64(rule_id));
        if (IsAdvance()) o.emplace_back("activation",core::Value("advance"));
        core::common_detail::PutField(o, "name", core::Value{name});
        core::common_detail::PutField(o, "title", core::Value{title.empty() ? name : title});
        core::common_detail::PutField(o, "mode", core::Value{mode});
        core::common_detail::PutField(o, "engine_kind", core::Value{engine_kind});
        core::common_detail::PutField(o, "description", core::Value{description});
        core::common_detail::PutField(o, "param_hint", core::Value{param_hint});
        core::common_detail::PutField(o, "advance_time_delta", sub_detail::DecI64(advance_time_delta));
        core::common_detail::PutField(o, "require_target", core::Value{require_target});
        core::common_detail::PutField(o, "cost_field_id", sub_detail::DecU64(cost_field_id));
        core::common_detail::PutField(o, "cost_expr", core::Value{cost_expr});
        core::common_detail::PutField(o, "reject_reason", core::Value{reject_reason});
        core::Value::Array ops_arr;
        for (const auto& op : ops) ops_arr.push_back(op.ToValue());
        core::common_detail::PutField(o, "ops", core::Value{std::move(ops_arr)});
        if (interval_ms) core::common_detail::PutField(o,"interval_ms",sub_detail::DecU64(interval_ms));
        if (timeline) o.emplace_back("time_domains",timeline->Definition());
        if (!arguments.Empty()) o.emplace_back("arguments",arguments.definition);
        if (arguments.communication) o.emplace_back("communication",arguments.communication->source);
        if (Timed()) {
            o.emplace_back("duration",sub_detail::DecI64(duration));
            o.emplace_back("cancellable",core::Value(cancellable));
            if (spent_at_start) o.emplace_back("spent_at_start",sub_detail::DecI64(spent_at_start));
        }
        if (!population_changes.empty()) {
            o.emplace_back("population",population::Source(population_changes));
            o.emplace_back("population_lock",population::Lock(population_changes));
        }
        if (!links.empty()) {
            core::Value::Array rows;
            for (const auto& link:links) rows.push_back(link.source);
            core::common_detail::PutField(o,"links",core::Value(std::move(rows)));
        }
        if (calculation) {
            core::common_detail::PutField(o, "computation", calculation->graph);
            core::common_detail::PutField(o, "model_lock", calculation->lock);
        }
        return core::common_detail::MakeObject(std::move(o));
    }

    [[nodiscard]] static bool FromValue(const core::Value& v, HostRuleSpec& out) {
        if (const auto* binding=package::native::Scope::Current()) out.native_extensions=*binding;
        if (!sub_detail::ReadU64Json(v, "rule_id", out.rule_id) || out.rule_id == 0) return false;
        out.advances_clock=false;
        if (core::Member(v,"activation")) {
            std::string activation;
            if (!core::common_detail::ReadString(v,"activation",activation) ||
                (activation!="advance" && activation!="action")) return false;
            out.advances_clock=activation=="advance";
        }
        if (!core::common_detail::ReadString(v, "name", out.name) || out.name.empty()) return false;
        (void)core::common_detail::ReadString(v, "title", out.title);
        if (out.title.empty()) out.title = out.name;
        (void)core::common_detail::ReadString(v, "mode", out.mode);
        if (out.mode.empty()) out.mode = "immediate";
        out.duration=0;
        out.cancellable=true;
        if (core::Member(v,"duration") &&
            (out.mode!="long" || out.IsAdvance() || !sub_detail::ReadI64Json(v,"duration",out.duration) || out.duration<1))
            return false;
        if (core::Member(v,"cancellable") && (!out.Timed() || !core::common_detail::ReadBool(v,"cancellable",out.cancellable)))
            return false;
        (void)core::common_detail::ReadString(v, "engine_kind", out.engine_kind);
        if ((out.rule_id==AuthorMutationRule && out.engine_kind!="author_mutate") ||
            (out.rule_id!=AuthorMutationRule && (out.rule_id>MaxApplicationRule || out.engine_kind!="declarative"))) return false;
        (void)core::common_detail::ReadString(v, "description", out.description);
        (void)core::common_detail::ReadString(v, "param_hint", out.param_hint);
        (void)sub_detail::ReadI64Json(v, "advance_time_delta", out.advance_time_delta);
        (void)core::common_detail::ReadBool(v, "require_target", out.require_target);
        if (out.IsAdvance() && (out.advance_time_delta<1 || out.engine_kind!="declarative" ||
            out.mode!="immediate" || out.require_target || core::Member(v,"communication"))) return false;
        std::uint64_t cfid = 0;
        if (sub_detail::ReadU64Json(v, "cost_field_id", cfid)) out.cost_field_id = static_cast<core::u32>(cfid);
        (void)core::common_detail::ReadString(v, "cost_expr", out.cost_expr);
        out.spent_at_start=0;
        if (core::Member(v,"spent_at_start")) {
            core::i64 total{};
            if (!out.Timed() || !out.cost_field_id || !core::ParseJsonInteger(out.cost_expr,total) ||
                !sub_detail::ReadI64Json(v,"spent_at_start",out.spent_at_start) ||
                out.spent_at_start<0 || out.spent_at_start>total) return false;
        }
        (void)core::common_detail::ReadString(v, "reject_reason", out.reject_reason);
        out.ops.clear();
        if (const auto* oa = core::Member(v, "ops")) {
            if (const auto* arr = std::get_if<core::Value::Array>(&oa->data)) {
                for (const auto& item : *arr) {
                    HostDeclarativeOp op;
                    if (!HostDeclarativeOp::FromValue(item,op)) return false;
                    out.ops.push_back(std::move(op));
                }
            }
        }
        out.arguments={};
        if (const auto* named=core::Member(v,"arguments")) {
            std::string error;
            if (out.IsAdvance() || out.rule_id==AuthorMutationRule || !out.arguments.Read(*named,out.require_target,error)) return false;
        }
        if (const auto* communication=core::Member(v,"communication")) {
            std::string issue;
            if (!out.arguments.ReadCommunication(*communication,out.require_target,issue)) return false;
        }
        out.population_changes.clear();
        if (const auto* changes=core::Member(v,"population")) {
            std::string error;
            const auto* lock=core::Member(v,"population_lock");
            if (!lock || !population::Bind(*changes,out.IsAdvance(),out.population_changes,out.require_target,error) ||
                population::Lock(out.population_changes)!=*lock) return false;
        } else if (core::Member(v,"population_lock")) return false;
        out.links.clear();
        if (const auto* effects=core::Member(v,"links")) {
            std::string error;
            if (!out.BindRelations(*effects,error)) return false;
        }
        out.calculation.reset();
        if (const auto* graph=core::Member(v,"computation")) {
            const auto* lock=core::Member(v,"model_lock");
            std::string error;
            if (!lock || !out.BindComputation(*graph,error) || !out.calculation ||
                out.calculation->lock!=*lock) return false;
        } else if (core::Member(v,"model_lock")) return false;
        out.timeline.reset();
        if (const auto* domains=core::Member(v,"time_domains")) {
            std::string error;
            out.timeline=chronology::Timeline::Bind(*domains,error);
            if (!out.timeline) return false;
        }
        out.interval_ms=0;
        if (const auto* interval=core::Member(v,"interval_ms")) {
            std::string error;
            if (!out.SetInterval(*interval,error)) return false;
        }
        return true;
    }
};

struct HostRuleRuntimeBridge {
    mutable std::mutex mtx;
    std::optional<core::Value::Array> model_trace;
    std::set<core::u64> controlled;
    std::shared_ptr<const computation::Semantics> semantics{};
    std::shared_ptr<const chronology::Timeline> timeline{};
    std::map<core::u32,HostFieldSchemaSpec> fields{};
    std::map<kernel::PersistentIdentity, HostEntityLabelSpec> entity_labels{};
    std::map<core::u64, HostRelationTypeSpec> relation_types{};
    std::map<std::string, std::int64_t> policy_params{};

    [[nodiscard]] std::shared_ptr<HostRuleRuntimeBridge> Clone() const {
        std::lock_guard<std::mutex> lk(mtx);
        auto copy = std::make_shared<HostRuleRuntimeBridge>();
        copy->semantics=semantics;
        copy->timeline=timeline;
        copy->controlled=controlled;
        copy->fields = fields;
        copy->entity_labels = entity_labels;
        copy->relation_types = relation_types;
        copy->policy_params = policy_params;
        return copy;
    }

    [[nodiscard]] computation::Categories Categories() const {
        std::lock_guard lock(mtx);
        computation::Categories labels;
        for (const auto& [id,entry]:entity_labels) if (!entry.retired) labels.emplace(id.value,entry.category);
        return labels;
    }

    [[nodiscard]] bool AcceptState(const kernel::WorldRuntime& world,std::string& error) const {
        return !semantics || computation::CheckState(*semantics,world.Snapshot(),Categories(),error,timeline.get());
    }

    [[nodiscard]] bool LoadSemantics(const core::Value& entry,std::string& error) {
        const auto* definition=core::Member(entry,"semantics");
        const auto* lock=core::Member(entry,"semantics_lock");
        if (!definition && !lock) {semantics.reset();return true;}
        if (definition && lock) {
            auto next=computation::DefineSemantics(*definition,error);
            if (!next) return false;
            if (next->lock==*lock) {semantics=std::move(next);return true;}
        }
        error="世界语义依赖与固定的版本不符";
        return false;
    }

    void SaveSemantics(core::Value::Object& fields_out) const {
        if (!semantics) return;
        fields_out.emplace_back("semantics",semantics->source);
        fields_out.emplace_back("semantics_lock",semantics->lock);
    }

    [[nodiscard]] bool WithinBounds(const kernel::ActionSnapshot& snapshot,
                                    const std::vector<kernel::StateMutation>& changes,std::string& reason) const {
        std::lock_guard<std::mutex> lock(mtx);
        std::map<std::pair<kernel::PersistentIdentity,core::u32>,kernel::PropertyValue> pending;
        for (const auto& mutation:changes) {
            const auto descriptor=fields.find(mutation.field_id);
            if (descriptor==fields.end()) continue;
            const auto& field=descriptor->second;
            if (!field.min_val && !field.max_val) continue;
            const auto key=std::make_pair(mutation.entity,mutation.field_id);
            auto next=mutation.value;
            if (mutation.operation==kernel::MutationOp::ADD) {
                const auto prior=pending.find(key);
                const auto existing=prior==pending.end() ? snapshot.ReadField(mutation.entity,mutation.field_id)
                    : std::optional<kernel::PropertyValue>{prior->second};
                if (!existing || !field.Accepts(*existing)) {
                    reason="当前属性值不满足定义 "+field.name;
                    return false;
                }
                if (field.kind=="int") {
                    const auto before=std::get<core::i64>(existing->StorageValue());
                    const auto* delta=std::get_if<core::i64>(&mutation.value.StorageValue());
                    if (!delta || (*delta>0 && before>(std::numeric_limits<core::i64>::max)()-*delta) ||
                        (*delta<0 && before<(std::numeric_limits<core::i64>::min)()-*delta)) {
                        reason="属性增量越界 "+field.name;
                        return false;
                    }
                    next=kernel::PropertyValue(before+*delta);
                } else {
                    const auto* delta=std::get_if<core::f64>(&mutation.value.StorageValue());
                    if (!delta) { reason="属性增量类型不符 "+field.name; return false; }
                    next=kernel::PropertyValue(std::get<core::f64>(existing->StorageValue())+*delta);
                }
            }
            pending.insert_or_assign(key,std::move(next));
        }
        for (const auto& [key,next]:pending) {
            const auto& field=fields.at(key.second);
            if (field.Accepts(next)) continue;
            reason="对象 "+std::to_string(key.first.value)+" 的属性「"+field.name+"」超出允许范围";
            return false;
        }
        return true;
    }

    [[nodiscard]] std::optional<core::u64> FindRelationTypeId(std::string_view name_or_id) const {
        std::lock_guard<std::mutex> lk(mtx);
        for (const auto& [tid, spec] : relation_types) {
            if (spec.name == name_or_id) return tid;
        }
        std::int64_t iv = 0;
        if (sub_detail::ParseI64Text(name_or_id, iv) && iv > 0) {
            const auto u = static_cast<core::u64>(iv);
            if (relation_types.contains(u)) return u;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::int64_t ResolveExpr(
        std::string_view expr,
        std::string_view req_params,
        std::string_view param_hint
    ) const {
        if (expr.empty()) return 0;
        if (expr == "$param") {
            std::int64_t pv = 0;
            if (!req_params.empty() && sub_detail::ParseI64Text(req_params, pv)) return pv;
            if (!param_hint.empty() && sub_detail::ParseI64Text(param_hint, pv)) return pv;
            return 0;
        }
        if (expr == "-$param") {
            return -ResolveExpr("$param", req_params, param_hint);
        }
        if (expr.starts_with("$policy:")) {
            const auto rest = expr.substr(8u);
            const auto sep = rest.find(':');
            const std::string key(sep == std::string_view::npos ? rest : rest.substr(0, sep));
            std::int64_t def_v = 0;
            if (sep != std::string_view::npos) {
                (void)sub_detail::ParseI64Text(rest.substr(sep + 1u), def_v);
            }
            std::lock_guard<std::mutex> lk(mtx);
            const auto it = policy_params.find(key);
            if (it != policy_params.end()) return it->second;
            return def_v;
        }
        std::int64_t lit = 0;
        (void)sub_detail::ParseI64Text(expr, lit);
        return lit;
    }

    [[nodiscard]] std::vector<kernel::PersistentIdentity> ResolveTargets(
        std::string_view selector,
        const kernel::ActionSnapshot& snap
    ) const {
        std::vector<kernel::PersistentIdentity> out;
        if (selector == "actor") {
            if (snap.request.actor.IsValid() && snap.entities.contains(snap.request.actor)) {
                out.push_back(snap.request.actor);
            }
            return out;
        }
        if (selector == "target") {
            if (snap.request.target.IsValid() && snap.entities.contains(snap.request.target)) {
                out.push_back(snap.request.target);
            }
            return out;
        }
        if (selector == "target_or_actor") {
            const auto id = snap.request.target.IsValid() ? snap.request.target : snap.request.actor;
            if (id.IsValid() && snap.entities.contains(id)) out.push_back(id);
            return out;
        }
        if (selector.starts_with("target_or_first_category:")) {
            if (snap.request.target.IsValid() && snap.entities.contains(snap.request.target)) {
                out.push_back(snap.request.target);
                return out;
            }
            const auto cat = selector.substr(25u);
            std::lock_guard<std::mutex> lk(mtx);
            for (const auto& [pid, _] : snap.entities) {
                const auto lit = entity_labels.find(pid);
                if (lit != entity_labels.end() && !lit->second.retired && lit->second.category == cat) {
                    out.push_back(pid);
                    break;
                }
            }
            return out;
        }
        if (selector.starts_with("entity:")) {
            std::int64_t eid = 0;
            if (sub_detail::ParseI64Text(selector.substr(7u), eid) && eid > 0) {
                const kernel::PersistentIdentity pid{static_cast<core::u64>(eid)};
                if (snap.entities.contains(pid)) out.push_back(pid);
            }
            return out;
        }
        if (selector.starts_with("category:")) {
            const auto cat = selector.substr(9u);
            std::lock_guard<std::mutex> lk(mtx);
            for (const auto& [pid, _] : snap.entities) {
                const auto lit = entity_labels.find(pid);
                if (lit != entity_labels.end() && !lit->second.retired && lit->second.category == cat) {
                    out.push_back(pid);
                }
            }
            return out;
        }
        if (selector == "all") {
            std::lock_guard<std::mutex> lk(mtx);
            for (const auto& [pid, _] : snap.entities) {
                const auto lit = entity_labels.find(pid);
                if (lit == entity_labels.end() || !lit->second.retired) out.push_back(pid);
            }
        }
        return out;
    }
};


[[nodiscard]] inline kernel::RuleDefinition RuleWithSource(const HostRuleSpec& spec) {
    std::string fp_seed;
    auto execution=spec.ToValue();
    auto& properties=std::get<core::Value::Object>(execution.data);
    std::erase_if(properties,[](const auto& item) {
        return item.first=="title" || item.first=="description" || item.first=="param_hint";
    });
    if (core::SerializeCanonicalJson(execution,fp_seed)!=core::JsonError::NONE) return {};
    const auto sha = core::Sha256::Hash(std::string_view(fp_seed));
    core::u64 fp = spec.rule_id;
    for (std::size_t i = 0; i < 8u; ++i) fp = (fp << 8u) | static_cast<core::u64>(sha.bytes[i]);
    if (fp == 0) fp = spec.rule_id + 1u;

    kernel::RuleDefinition def;
    def.source = {"worldloom.host.dynamic", 1, fp};
    return def;
}

[[nodiscard]] inline kernel::RuleDefinition BuildDeclarativeRuleDefinition(
    const HostRuleSpec& spec, std::shared_ptr<HostRuleRuntimeBridge> bridge,
    computation::SemanticBoundary boundary=computation::SemanticBoundary::CommittedState) {
    if (bridge && spec.IsAdvance()) bridge->timeline=spec.timeline;
    auto def=RuleWithSource(spec);
    def.allow_world_origin=spec.IsAdvance() && spec.mode=="immediate";
    def.reads_commitments=std::any_of(spec.population_changes.begin(),spec.population_changes.end(),
        [](const auto& operation){return operation.op=="retire" || operation.pool.has_value() || operation.resolution!=nullptr;});
    if (bridge && bridge->semantics) {
        auto& source=def.source;
        const auto fingerprint=core::Sha256::Hash(std::to_string(source.content_fingerprint)+"|"+bridge->semantics->identity);
        core::u64 number{};
        for (std::size_t i=0;i<8;++i) number=(number<<8u)|fingerprint.bytes[i];
        source.content_fingerprint=number ? number : 1;
    }
    def.evaluator = [spec, bridge, boundary](const kernel::ActionSnapshot& snap) -> kernel::ActionEvaluation {
        kernel::ActionEvaluation ev;
        if (!bridge) {
            ev.state = kernel::ActionState::REJECTED;
            ev.reason = "missing_rule_bridge";
            return ev;
        }

        LawObservation observing{snap,bridge->model_trace?&*bridge->model_trace:nullptr};
        ActionArguments::Values named;
        if (!spec.arguments.Empty() && !spec.arguments.Decode(snap.request.parameters,named,ev.reason)) {
            ev.state=kernel::ActionState::REJECTED;
            return ev;
        }
        const auto unavailable=[&](kernel::PersistentIdentity id) {
            if (id.value<population::first_identity) return false;
            const auto it=snap.entities.find(id);
            return it!=snap.entities.end() && population::Retired(it->second);
        };
        if (unavailable(snap.request.actor) || unavailable(snap.request.target)) {
            ev.state=kernel::ActionState::REJECTED;
            ev.reason="行动主体或目标已退出";
            return ev;
        }
        if (spec.mode=="long") {
            const auto refuse=[](std::string reason) {
                kernel::ActionEvaluation denied;
                denied.state=kernel::ActionState::REJECTED;
                denied.reason=std::move(reason);
                return denied;
            };
            const auto allowed=[&](const std::vector<kernel::StateMutation>& changes,std::string& reason) {
                if (!bridge->WithinBounds(snap,changes,reason)) return false;
                if (!bridge->semantics) return true;
                kernel::ActionEvaluation projected;
                projected.state=kernel::ActionState::COMPLETED;
                projected.mutations=changes;
                return computation::Permits(*bridge->semantics,snap,projected,bridge->Categories(),reason,bridge->timeline.get());
            };
            if (snap.request.action_id) {
                if (snap.request.requested_state!=kernel::ActionState::COMPLETED) {
                    if (spec.Timed() && snap.request.requested_state==kernel::ActionState::CANCELLED && !spec.cancellable)
                        return refuse("此行动一旦开始不能主动取消");
                    if (snap.request.requested_state==kernel::ActionState::CANCELLED ||
                        snap.request.requested_state==kernel::ActionState::INTERRUPTED ||
                        snap.request.requested_state==kernel::ActionState::EXPIRED ||
                        snap.request.requested_state==kernel::ActionState::FAILED) {
                        auto release=snap.reservations;
                        for (auto& change:release) {
                            const auto* amount=std::get_if<core::i64>(&change.value.StorageValue());
                            if (!amount || change.operation!=kernel::MutationOp::ADD ||
                                *amount==(std::numeric_limits<core::i64>::min)()) return refuse("预约金额无效");
                            change.value=kernel::PropertyValue(-*amount);
                            observing.Record(change.entity,change.field_id,"refund",change.value,true);
                        }
                        if (!allowed(release,ev.reason)) return refuse(std::move(ev.reason));
                    }
                    ev.state=snap.request.requested_state;
                    return ev;
                }
                if (spec.Timed()) {
                    const auto due=snap.started_time ? spec.Due(*snap.started_time) : std::nullopt;
                    if (!due || snap.time<*due) return refuse("尚未到达行动结束时间");
                }
            } else {
                if (spec.Timed() && !spec.Due(snap.time)) return refuse("行动结束时间超出世界时域");
                if (spec.require_target && !snap.request.target.IsValid()) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "target_required";
                    return ev;
                }
                if (spec.cost_field_id != 0 && !spec.cost_expr.empty()) {
                    std::int64_t cost = bridge->ResolveExpr(spec.cost_expr, snap.request.parameters, spec.param_hint);
                    const std::int64_t avail = sub_detail::ReadSnapI64(snap, snap.request.actor, spec.cost_field_id).value_or(0);
                    if (cost <= 0 || avail < cost) {
                        ev.state = kernel::ActionState::REJECTED;
                        ev.reason = spec.reject_reason;
                        return ev;
                    }
                    const auto spent=spec.spent_at_start;
                    if (spent<0 || spent>cost) return refuse("启动消耗不能超过总扣款");
                    const auto held=cost-spent;
                    const auto charge=[&](core::i64 amount,const char* kind,std::vector<kernel::StateMutation>& changes) {
                        if (!amount) return;
                        observing.Record(snap.request.actor,spec.cost_field_id,kind,kernel::PropertyValue(-amount),true);
                        changes.push_back({snap.request.actor,spec.cost_field_id,kernel::MutationOp::ADD,kernel::PropertyValue(-amount)});
                    };
                    charge(spent,"spend",ev.mutations);
                    charge(held,"reserve",ev.reservation_mutations);
                    if (!allowed({{snap.request.actor,spec.cost_field_id,kernel::MutationOp::ADD,kernel::PropertyValue(-cost)}},
                                 ev.reason)) return refuse(std::move(ev.reason));
                } else if (!allowed({},ev.reason)) return refuse(std::move(ev.reason));
                ev.state = (snap.request.requested_state == kernel::ActionState::PREPARED ||
                            snap.request.requested_state == kernel::ActionState::WAITING)
                               ? snap.request.requested_state
                               : kernel::ActionState::RUNNING;
                return ev;
            }
        } else {
            // Immediate action preconditions
            if (spec.require_target && !snap.request.target.IsValid()) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "target_required";
                return ev;
            }
            if (spec.cost_field_id != 0 && !spec.cost_expr.empty()) {
                const std::int64_t cost = bridge->ResolveExpr(spec.cost_expr, snap.request.parameters, spec.param_hint);
                const std::int64_t avail = sub_detail::ReadSnapI64(snap, snap.request.actor, spec.cost_field_id).value_or(0);
                if (cost <= 0 || avail < cost) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = spec.reject_reason;
                    return ev;
                }
            }
        }

        // Execute declarative operations
        std::map<std::pair<kernel::PersistentIdentity, core::u32>, std::int64_t> staged_add;
        const auto accumulate = [&](kernel::PersistentIdentity entity, core::u32 field, core::i64 amount) {
            auto& delta = staged_add[{entity, field}];
            if ((amount > 0 && delta > (std::numeric_limits<core::i64>::max)() - amount) ||
                (amount < 0 && delta < (std::numeric_limits<core::i64>::min)() - amount)) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "integer_delta_overflow";
                return false;
            }
            delta += amount;
            return true;
        };
        chronology::Moment local_times(spec.timeline.get(),snap.time);
        for (const auto& op : spec.ops) {
            ++observing.ordinal;
            const auto due=op.schedule.Matches(local_times,snap.time);
            if (!due) {
                ev.state=kernel::ActionState::REJECTED;
                ev.reason="法则时间域不可用 "+op.schedule.domain;
                return ev;
            }
            if (!*due) continue;
            core::i64 amt{};
            if (op.op == "cycle" || op.op == "when") {
                if (!sub_detail::ParseI64Text(op.amount_expr, amt) ||
                    (op.op == "cycle" ? op.threshold <= 0 : op.secondary_field_id == 0)) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "invalid_integer_law";
                    return ev;
                }
            } else if (!op.literal) amt = bridge->ResolveExpr(op.amount_expr, snap.request.parameters, spec.param_hint);

            if (op.op == "transfer_to_target") {
                if (!snap.request.actor.IsValid() || !snap.request.target.IsValid()) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "target_required";
                    return ev;
                }
                const std::int64_t src_v = sub_detail::ReadSnapI64(snap, snap.request.actor, op.field_id).value_or(0);
                if (amt <= 0 || src_v < amt) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = spec.reject_reason;
                    return ev;
                }
                const core::u32 dst_fid = op.secondary_field_id != 0 ? op.secondary_field_id : op.field_id;
                observing.Record(snap.request.actor,op.field_id,op.op,kernel::PropertyValue(-amt),true,{},0,&op);
                observing.Record(snap.request.target,dst_fid,op.op,kernel::PropertyValue(amt),true,snap.request.actor,op.field_id,&op);
                ev.mutations.push_back({snap.request.actor, op.field_id, kernel::MutationOp::ADD, kernel::PropertyValue(-amt)});
                ev.mutations.push_back({snap.request.target, dst_fid, kernel::MutationOp::ADD, kernel::PropertyValue(amt)});
                continue;
            }

            if (op.op == "create_relation") {
                if (!snap.request.actor.IsValid() || !snap.request.target.IsValid()) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "target_required";
                    return ev;
                }
                const auto tid = bridge->FindRelationTypeId(op.relation_type);
                if (!tid.has_value()) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "unknown_relation_type";
                    return ev;
                }
                kernel::RelationEffect reff;
                reff.kind = kernel::RelationEffectKind::CREATE;
                reff.spec.type = kernel::RelationTypeKey{*tid, 1};
                reff.spec.endpoints = {{1, snap.request.actor}, {2, snap.request.target}};
                reff.spec.begin = snap.time;
                if (!snap.request.parameters.empty()) {
                    reff.spec.attributes.emplace(1, kernel::PropertyValue(snap.request.parameters));
                }
                ev.relation_effects.push_back(std::move(reff));
                continue;
            }

            if (op.op == "graph_flow" && op.selector.starts_with("relation_edges:")) {
                const auto rname = op.selector.substr(15u);
                const auto tid = bridge->FindRelationTypeId(rname);
                if (tid.has_value() && snap.relations.IsPresent() && snap.relations.Get() != nullptr) {
                    std::set<core::u64> downstream_touched;
                    for (const auto& [id, fact] : snap.relations.Get()->facts) {
                        if (kernel::RelationModel::Query(*snap.relations.Get(),id,snap.time).status!=kernel::RelationQueryStatus::ACTIVE) continue;
                        if (fact.spec.type.type_id != *tid) continue;
                        kernel::PersistentIdentity from_e{}, to_e{};
                        for (const auto& ep : fact.spec.endpoints) {
                            if (ep.role_id == 1) from_e = ep.entity;
                            if (ep.role_id == 2) to_e = ep.entity;
                        }
                        if (!from_e.IsValid() || !to_e.IsValid() || !snap.entities.contains(to_e)) continue;
                        // Propagate from source edges where upstream meets threshold and downstream hasn't already received from upstream chain root
                        const std::int64_t up_val = sub_detail::ReadSnapI64(snap, from_e, op.field_id).value_or(0);
                        if (up_val > op.threshold && !downstream_touched.contains(from_e.value)) {
                            if (!accumulate(to_e, op.field_id, amt)) return ev;
                            observing.Record(to_e,op.field_id,op.op,kernel::PropertyValue(amt),true,from_e,op.field_id,&op);
                            if (op.secondary_field_id != 0 && amt > 0) {
                                if (!accumulate(to_e, op.secondary_field_id, 1)) return ev;
                                observing.Record(to_e,op.secondary_field_id,op.op,kernel::PropertyValue(core::i64{1}),true,from_e,op.field_id,&op);
                            }
                            downstream_touched.insert(to_e.value);
                        }
                    }
                }
                continue;
            }

            const auto targets = bridge->ResolveTargets(op.selector, snap);
            for (const auto& ent : targets) {
                if (!snap.ReadField(ent,op.field_id)) {
                    if (op.selector.starts_with("category:")) continue;
                    ev.state=kernel::ActionState::REJECTED;
                    ev.reason="对象没有法则所需的属性";
                    return ev;
                }
                if (op.op == "cycle" || op.op == "when") {
                    const auto field = snap.ReadField(ent, op.op == "cycle" ? op.field_id : op.secondary_field_id);
                    const auto* value = field ? std::get_if<core::i64>(&field->StorageValue()) : nullptr;
                    if (!value) {
                        ev.state = kernel::ActionState::REJECTED;
                        ev.reason = "integer_law_requires_integer_field";
                        return ev;
                    }
                    if (op.op == "when") {
                        const auto selected=*value>=op.threshold?amt:op.false_val;
                        if (!accumulate(ent,op.field_id,selected)) return ev;
                        observing.Record(ent,op.field_id,op.op,kernel::PropertyValue(selected),true,ent,op.secondary_field_id,&op);
                    } else {
                        // Reduce both operands before addition so even signed boundary values wrap exactly.
                        const auto period = op.threshold;
                        const auto residue = [period](core::i64 v) {
                            const auto r = v % period;
                            return r < 0 ? r + period : r;
                        };
                        const auto x = residue(*value), step = residue(amt);
                        const auto next = x >= period - step ? x - (period - step) : x + step;
                        observing.Record(ent,op.field_id,op.op,kernel::PropertyValue(next),false,{},0,&op);
                        ev.mutations.push_back({ent, op.field_id, kernel::MutationOp::SET, kernel::PropertyValue(next)});
                    }
                } else if (op.op == "conditional_set") {
                    const core::u32 check_fid = op.secondary_field_id != 0 ? op.secondary_field_id : op.field_id;
                    const auto cur = sub_detail::ReadSnapI64(snap, ent, check_fid);
                    if (!cur.has_value()) continue;
                    ev.mutations.push_back({
                        ent, op.field_id, kernel::MutationOp::SET,
                        kernel::PropertyValue(core::i64{*cur > op.threshold ? op.true_val : op.false_val})});
                    observing.Record(ent,op.field_id,op.op,ev.mutations.back().value,false,ent,check_fid,&op);
                } else if (op.op == "set_bool") {
                    ev.mutations.push_back({
                        ent, op.field_id, kernel::MutationOp::SET, kernel::PropertyValue(op.bool_val)});
                    observing.Record(ent,op.field_id,op.op,ev.mutations.back().value,false,{},0,&op);
                } else if (op.op == "set") {
                    kernel::PropertyValue value{amt};
                    if (op.literal) {
                        const auto current=snap.ReadField(ent,op.field_id);
                        if (!current) {
                            ev.state=kernel::ActionState::REJECTED;
                            ev.reason="目标对象没有该属性";
                            return ev;
                        }
                        const auto& storage=current->StorageValue();
                        const auto* kind=std::holds_alternative<bool>(storage) ? "bool" :
                            std::holds_alternative<core::f64>(storage) ? "real" :
                            std::holds_alternative<std::string>(storage) ? "text" : "int";
                        if (!sub_detail::JsonToProp(kind,*op.literal,value) || value.Kind()!=current->Kind()) {
                            ev.state=kernel::ActionState::REJECTED;
                            ev.reason="行动赋值与属性类型不一致";
                            return ev;
                        }
                    }
                    observing.Record(ent,op.field_id,op.op,value,false,{},0,&op);
                    ev.mutations.push_back({ent,op.field_id,kernel::MutationOp::SET,std::move(value)});
                } else if (op.op == "add") {
                    const auto cur = sub_detail::ReadSnapI64(snap, ent, op.field_id);
                    if (op.min_guard.has_value()) {
                        if (!cur.has_value() || *cur < *op.min_guard) continue;
                    } else if (op.selector.starts_with("category:") && !cur.has_value()) {
                        continue;
                    }
                    if (!accumulate(ent, op.field_id, amt)) return ev;
                    observing.Record(ent,op.field_id,op.op,kernel::PropertyValue(amt),true,{},0,&op);
                }
            }
        }

        for (const auto& [ef, delta] : staged_add) {
            if (delta != 0) {
                ev.mutations.push_back({ef.first, ef.second, kernel::MutationOp::ADD, kernel::PropertyValue(core::i64{delta})});
            }
        }

        if (spec.advance_time_delta > 0) {
            if (snap.time>(std::numeric_limits<kernel::WorldTime>::max)()-spec.advance_time_delta) {
                kernel::ActionEvaluation rejected;
                rejected.state=kernel::ActionState::REJECTED;
                rejected.reason="世界时钟超出当前时域的范围";
                return rejected;
            }
            ev.resulting_time = snap.time + spec.advance_time_delta;
        }
        for (auto& effect:ev.relation_effects)
            if (effect.kind==kernel::RelationEffectKind::CREATE) effect.spec.begin=ev.resulting_time.value_or(snap.time);
        if (!spec.arguments.Empty() && !spec.arguments.Assign(snap,named,ev,ev.reason)) {
            ev.state=kernel::ActionState::REJECTED;
            return ev;
        }
        if (observing.target) for (const auto& port:spec.arguments.ports) {
            if (!port.field) continue;
            const auto owner=port.entity?kernel::PersistentIdentity{port.entity}:
                port.subject=="actor"?snap.request.actor:snap.request.target;
            observing.Record(owner,port.field,"argument",named.at(port.id),port.add,{},0,nullptr,port.id);
        }
        computation::ActionFrame computations(snap,spec.timeline.get(),&named);
        if (spec.calculation) {
            std::string error;
            auto& trace=bridge->model_trace;
            if (!computations.Run(*spec.calculation->program,snap.request.actor.value,ev,error,trace ? &*trace : nullptr)) {
                kernel::ActionEvaluation rejected;
                rejected.state = kernel::ActionState::REJECTED;
                rejected.reason = std::move(error);
                return rejected;
            }
        }
        if ((!spec.links.empty() && !spec.ProjectRelations(snap,ev,ev.reason)) ||
            (!spec.population_changes.empty() && !population::Project(spec.population_changes,spec.IsAdvance(),*bridge,snap,computations,local_times,ev,
                bridge->model_trace ? &*bridge->model_trace : nullptr,ev.reason)) ||
            !bridge->WithinBounds(snap,ev.mutations,ev.reason)) {
            kernel::ActionEvaluation rejected;
            rejected.state=kernel::ActionState::REJECTED;
            rejected.reason=std::move(ev.reason);
            return rejected;
        }
        ev.state=kernel::ActionState::COMPLETED;
        if (bridge->semantics) {
            kernel::ActionEvaluation denied;
            if (!computation::Permits(*bridge->semantics,snap,ev,bridge->Categories(),denied.reason,bridge->timeline.get(),boundary)) {
                denied.state=kernel::ActionState::REJECTED;
                return denied;
            }
        }
        return ev;
    };
    return def;
}

// ============================================================================
// 3. Detailed Causal Event Audit Ledger
// ============================================================================

struct HostFieldChangeDetail {
    core::u64 entity_id{0};
    std::string entity_name{};
    core::u32 field_id{0};
    std::string field_name{};
    std::string field_label{};
    core::Value before{};
    core::Value after{};
    bool is_reservation{false};
    std::string prior_kind{};

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "entity_id", sub_detail::DecU64(entity_id));
        core::common_detail::PutField(o, "entity_name", core::Value{entity_name});
        core::common_detail::PutField(o, "field_id", sub_detail::DecU64(field_id));
        core::common_detail::PutField(o, "field_name", core::Value{field_name});
        core::common_detail::PutField(o, "field_label", core::Value{field_label});
        core::common_detail::PutField(o, "before", before);
        core::common_detail::PutField(o, "after", after);
        core::common_detail::PutField(o, "is_reservation", core::Value{is_reservation});
        if (!prior_kind.empty()) o.emplace_back("prior_kind",core::Value(prior_kind));
        return core::common_detail::MakeObject(std::move(o));
    }
};

struct HostRelationChangeDetail {
    std::string kind{};
    core::u64 relation_id{0};
    std::string type_name{};
    std::string type_label{};
    core::u64 from_entity{0};
    core::u64 to_entity{0};
    std::string note{};
    std::optional<kernel::WorldTime> effective_time{};
    std::optional<kernel::WorldTime> planned_end{};

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object o;
        core::common_detail::PutField(o, "kind", core::Value{kind});
        core::common_detail::PutField(o, "relation_id", sub_detail::DecU64(relation_id));
        core::common_detail::PutField(o, "type_name", core::Value{type_name});
        core::common_detail::PutField(o, "type_label", core::Value{type_label});
        core::common_detail::PutField(o, "from_entity", sub_detail::DecU64(from_entity));
        core::common_detail::PutField(o, "to_entity", sub_detail::DecU64(to_entity));
        core::common_detail::PutField(o, "note", core::Value{note});
        if (effective_time) o.emplace_back("effective_time",sub_detail::DecI64(*effective_time));
        if (planned_end) o.emplace_back("until",sub_detail::DecI64(*planned_end));
        return core::common_detail::MakeObject(std::move(o));
    }
};

struct HostEventAuditRecord {
    core::u64 revision{0};
    kernel::WorldTime world_time{0};
    core::u64 action_id{0};
    core::u64 rule_id{0};
    std::string rule_title{};
    core::u64 actor_id{0};
    core::u64 target_id{0};
    std::string principal_subject{};
    std::string summary{};
    std::vector<HostFieldChangeDetail> field_changes{};
    std::vector<HostRelationChangeDetail> relation_changes{};
    core::Value::Array computations;
    std::string prior_revision;
    kernel::WorldTime prior_time{};
    core::Value::Array population_changes{};
    core::Value::Array membership{};
    core::Value participation{};
    core::Value::Array evaluations{};
    bool reversible{};
    [[nodiscard]] static bool Read(const core::Value& saved,HostEventAuditRecord& record);

    [[nodiscard]] core::Value Describe(bool details) const {
        core::Value::Object fields{{"revision",core::Value(std::to_string(revision))},
            {"prior_revision",core::Value(prior_revision)},{"world_time",sub_detail::DecI64(world_time)},
            {"prior_time",sub_detail::DecI64(prior_time)},{"action_id",core::Value(std::to_string(action_id))},
            {"rule_id",core::Value(std::to_string(rule_id))},{"rule_title",core::Value(rule_title)},
            {"actor_id",core::Value(std::to_string(actor_id))},{"target_id",core::Value(std::to_string(target_id))},
            {"summary",core::Value(summary)},{"fields_changed",sub_detail::DecU64(field_changes.size())},
            {"relations_changed",sub_detail::DecU64(relation_changes.size())},
            {"computations",sub_detail::DecU64(computations.size())},{"objects_changed",sub_detail::DecU64(population_changes.size())}};
        if (!evaluations.empty()) {
            fields.emplace_back("task_inputs",sub_detail::DecU64(evaluations.size()));
            if (details) fields.emplace_back("evaluations",core::Value(evaluations));
        }
        if (std::holds_alternative<core::Value::Object>(participation.data)) {
            if (details) fields.emplace_back("participation",participation);
            else {
                core::Value::Object selection;
                for (const auto* key:{"role_id","title","directive","source","control","state","turn"})
                    if (const auto* v=core::Member(participation,key)) selection.emplace_back(key,*v);
                fields.emplace_back("participation",core::Value(std::move(selection)));
            }
        }
        if (details) {
            fields.emplace_back("field_changes",core::common_detail::ToValueArray(field_changes));
            fields.emplace_back("relation_changes",core::common_detail::ToValueArray(relation_changes));
            fields.emplace_back("model_trace",core::Value(computations));
            fields.emplace_back("population_changes",core::Value(population_changes));
            fields.emplace_back("membership",core::Value(membership));
            fields.emplace_back("reversible",core::Value(reversible));
        }
        return core::Value(std::move(fields));
    }
};

// ============================================================================
// Instance cognition, identity and event delivery

struct HostWorldDomainSubsystems {
    sensory::SubscriptionDeliveryService delivery{};
    std::map<std::string, sensory::SubscriptionSpec> subscriptions_meta{};
    std::map<std::string, sensory::CursorState> cursors_meta{};

    std::map<core::u64, narrative::EpistemicBeliefStore> actor_beliefs{};
    std::map<core::u64, narrative::DynamicAgentMemoryStore> actor_memories{};
    struct ScopedCognition {
        narrative::EpistemicBeliefStore beliefs;
        narrative::DynamicAgentMemoryStore memories;
    };
    std::map<std::string,ScopedCognition> role_cognition;
    std::uint64_t next_memory_id{1};

    narrative::ActorControlHandoffService control_handoff{};

    void RecordWorldEventToDelivery(
        core::u64 rev,
        const std::string& action_str,
        const std::string& visible_summary,
        const std::string& hidden_reason,
        bool known_to_public = true
    ) {
        sensory::DeliveryEventRecord ev;
        if (rev) (void)delivery.SyncFromWorldRuntime(rev-1);
        ev.position=delivery.NextPosition();
        ev.delivery_id="deliv-"+std::to_string(ev.position);
        ev.action_id = action_str;
        ev.projection_revision = rev;
        ev.epistemic_knowledge = known_to_public ? "KNOWN" : "UNKNOWN";
        ev.visible_summary = visible_summary;
        ev.hidden_author_reason = hidden_reason;
        delivery.AppendAdoptedEvent(std::move(ev));
    }

    [[nodiscard]] core::Value SerializeCognitionPersistence(bool include_control=true) const {
        core::Value::Object b_obj;
        for (const auto& [aid, store] : actor_beliefs) {
            core::common_detail::PutField(b_obj, std::to_string(aid), core::Value{store.SerializeToJson()});
        }
        core::Value::Object m_obj;
        for (const auto& [aid, store] : actor_memories) {
            core::common_detail::PutField(m_obj, std::to_string(aid), core::Value{store.SerializeToJson()});
        }
        core::Value::Object out;
        core::common_detail::PutField(out, "beliefs", core::common_detail::MakeObject(std::move(b_obj)));
        core::common_detail::PutField(out, "memories", core::common_detail::MakeObject(std::move(m_obj)));
        core::common_detail::PutField(out, "next_memory_id", sub_detail::DecU64(next_memory_id));
        if (!role_cognition.empty()) {
            core::Value::Object roles;
            for (const auto& [id,stores]:role_cognition) {
                roles.emplace_back(id,core::Value(core::Value::Object{
                    {"beliefs",core::Value(stores.beliefs.SerializeToJson())},
                    {"memories",core::Value(stores.memories.SerializeToJson())}}));
            }
            core::common_detail::PutField(out,"roles",core::Value(std::move(roles)));
        }
        if (include_control) core::common_detail::PutField(out, "control", control_handoff.SnapshotToValue());
        return core::common_detail::MakeObject(std::move(out));
    }

    void CopyCognition(const HostWorldDomainSubsystems& source) {
        actor_beliefs=source.actor_beliefs;
        actor_memories=source.actor_memories;
        role_cognition=source.role_cognition;
        next_memory_id=source.next_memory_id;
    }

    void TakeCognition(HostWorldDomainSubsystems& source) noexcept {
        actor_beliefs.swap(source.actor_beliefs);
        actor_memories.swap(source.actor_memories);
        role_cognition.swap(source.role_cognition);
        std::swap(next_memory_id,source.next_memory_id);
    }

    bool RestoreCognitionPersistence(const core::Value& doc) {
        if (!std::holds_alternative<core::Value::Object>(doc.data)) return false;
        decltype(actor_beliefs) beliefs;
        decltype(actor_memories) memories;
        decltype(role_cognition) roles;
        core::u64 sequence=1;
        if (core::Member(doc,"next_memory_id") && (!sub_detail::ReadU64Json(doc,"next_memory_id",sequence) || !sequence))
            return false;
        const auto read=[&](const char* field,auto& records) {
            const auto* part=core::Member(doc,field);
            if (!part) return true;
            const auto* entries=std::get_if<core::Value::Object>(&part->data);
            if (!entries) return false;
            for (const auto& [key,payload]:*entries) {
                core::u64 id{};
                const auto* value=std::get_if<std::string>(&payload.data);
                if (!value || !core::ParseJsonInteger(key,id) || !id || records.contains(id) ||
                    !records[id].DeserializeFromJson(*value)) return false;
            }
            return true;
        };
        if (!read("beliefs",beliefs) || !read("memories",memories)) return false;
        if (const auto* payload=core::Member(doc,"roles")) {
            const auto* rows=std::get_if<core::Value::Object>(&payload->data);
            if (!rows) return false;
            for (const auto& [id,row]:*rows) {
                if (id.empty() || roles.contains(id)) return false;
                const auto* b=core::Member(row,"beliefs");
                const auto* m=core::Member(row,"memories");
                const auto* claims=b?std::get_if<std::string>(&b->data):nullptr;
                const auto* events=m?std::get_if<std::string>(&m->data):nullptr;
                if (!claims || !events || !roles[id].beliefs.DeserializeFromJson(*claims) ||
                    !roles[id].memories.DeserializeFromJson(*events)) return false;
            }
        }
        actor_beliefs.swap(beliefs);
        actor_memories.swap(memories);
        role_cognition.swap(roles);
        next_memory_id=sequence;
        return true;
    }
};

// ============================================================================
// 6. World definition
// ============================================================================

struct BlueprintSeedEntity {
    kernel::PersistentIdentity id{};
    std::string name{};
    std::string category{};
    std::int32_t grid_x{2};
    std::int32_t grid_y{2};
    std::map<core::u32, kernel::PropertyValue> fields{};
};

struct BlueprintSeedRelation {
    kernel::PersistentIdentity from{};
    kernel::PersistentIdentity to{};
    core::u64 type_id{1};
    std::string note{};
    RelationTerm term{};
};

struct BlueprintDescriptor {
    package::native::Dependencies native_extensions;
    std::shared_ptr<const computation::Semantics> semantics{};
    std::shared_ptr<const blueprint_play::Definition> gameplay{};
    core::Value::Array views{};
    core::Value application{};
    std::string id{};
    std::string title{};
    std::string domain{};
    std::string domain_label{};
    std::string summary{};
    std::vector<HostCategorySpec> categories{};
    std::vector<HostRelationTypeSpec> relation_types{};
    std::vector<HostFieldSchemaSpec> fields{};
    std::vector<HostRuleSpec> rules{};
    std::vector<BlueprintSeedEntity> entities{};
    std::vector<BlueprintSeedRelation> relations{};
};


} // namespace worldloom::apps
