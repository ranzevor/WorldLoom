#include <worldloom/core/operation_progress.hpp>
#include "authoring_pipeline.hpp"
#include "authoring_package.hpp"
#include "authoring_trial.hpp"
#include "authoring_schema.hpp"
#include "studio_support.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace worldloom::apps::authoring_pipeline {

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;

namespace {

Value Number(u64 value) {
    return value > 9007199254740991ULL ? Value{std::to_string(value)} : sub_detail::DecU64(value);
}

Value SignedNumber(i64 value) {
    return value < -9007199254740991LL || value > 9007199254740991LL
        ? Value{std::to_string(value)} : sub_detail::DecI64(value);
}

} // namespace

Value EditorValue(const PropertyValue& property) { return ClientValue(property); }

Value EditorRule(const HostRuleSpec& rule) {
    auto value = rule.ToValue();
    for (auto& [key, data] : std::get<Value::Object>(value.data))
        if (key == "rule_id") data = Number(rule.rule_id);
    return value;
}

Value Entities(const HostedWorldSession& session, const WorldSnapshot& snapshot,const std::set<core::u64>* selected) {
    Value::Array entities;
    const auto append=[&](const auto& row) {
        const auto& [id,entity]=row;
        const auto label = session.entity_labels.find(id);
        const auto* meta = label != session.entity_labels.end() ? &label->second : nullptr;
        const bool generated=!session.definition_session && population::Generated(entity);
        if ((generated && population::Retired(entity)) || (!generated && meta && meta->retired)) return;
        Value::Object fields;
        for (const auto& [fid, property] : entity.fields) {
            if (generated && population::Internal(fid)) continue;
            const auto fd = session.field_defs.find(fid);
            fields.emplace_back(fd != session.field_defs.end() ? fd->second.name : std::to_string(fid),
                                EditorValue(property));
        }
        entities.emplace_back(Value::Object{
            {"id", Number(id.value)},
            {"name", Value{generated?population::Text(entity,population::label_field):meta ? meta->name : "Entity #" + std::to_string(id.value)}},
            {"category",Value{generated?population::Text(entity,population::category_field):meta ? meta->category : "entity"}},
            {"generated",Value(generated)},
            {"grid_x", sub_detail::DecI64(meta ? meta->grid_x : 2)},
            {"grid_y", sub_detail::DecI64(meta ? meta->grid_y : 2)},
            {"fields", Value{std::move(fields)}}});
        if (generated) std::get<Value::Object>(entities.back().data).emplace_back("birth_id",Value(population::BirthId(entity)));
    };
    if (selected) {
        entities.reserve(selected->size());
        for (const auto id:*selected) {
            const auto at=snapshot.entities.find(PersistentIdentity{id});
            if (at!=snapshot.entities.end()) append(*at);
        }
    } else for (const auto& row:snapshot.entities) append(row);
    return Value{std::move(entities)};
}

namespace {

bool Invalid(std::string& error, std::string message) {
    error = std::move(message);
    return false;
}

bool NumberText(const Value& v) {
    if (std::holds_alternative<Decimal>(v.data)) return true;
    const auto* text = std::get_if<std::string>(&v.data);
    std::string normalized;
    return text && NormalizeNumber(*text, normalized) == ValueError::NONE;
}

// Optional members in the host decoders have defaults. Reject supplied values that
// would be replaced by a default or narrowed to a different integer.
bool CheckMembers(const Value& raw, const Value& decoded, std::string& error) {
    const auto* object = std::get_if<Value::Object>(&raw.data);
    if (!object) return Invalid(error, "需要对象");
    for (const auto& [key, v] : *object) {
        const auto* parsed = Member(decoded, key);
        if (!parsed) {
            u64 id{};
            if (key == "min_guard" || key == "min_val" || key == "max_val" ||
                (key == "secondary_field_id" && (!sub_detail::ReadU64Json(raw, key, id) || id != 0)))
                return Invalid(error, key + " 无效");
            continue;
        }
        if (std::holds_alternative<Decimal>(parsed->data)) {
            if (!NumberText(v)) return Invalid(error, key + " 需要数值");
            if (key == "min_val" || key == "max_val") {
                double n{};
                if (!sub_detail::ReadF64Json(raw, key, n)) return Invalid(error, key + " 需要有限数值");
                continue;
            }
            u64 unsigned_value{}, expected_unsigned{};
            i64 signed_value{}, expected_signed{};
            if ((sub_detail::ReadU64Json(raw, key, unsigned_value) &&
                 sub_detail::ReadU64Json(decoded, key, expected_unsigned) && unsigned_value == expected_unsigned) ||
                (sub_detail::ReadI64Json(raw, key, signed_value) &&
                 sub_detail::ReadI64Json(decoded, key, expected_signed) && signed_value == expected_signed)) continue;
            return Invalid(error, key + " 需要范围内的整数");
        }
        if (v.data.index() != parsed->data.index()) return Invalid(error, key + " 类型不符");
    }
    return true;
}

template<class Entry, class Decode>
bool ReadSection(const Value& content, const char* name, std::vector<Entry>& entries,
                 std::string& error, Decode decode) {
    const auto* value = Member(content, name);
    if (!value) return true;
    const auto* rows = std::get_if<Value::Array>(&value->data);
    if (!rows) return Invalid(error, std::string(name) + " 需要数组");
    entries.clear();
    entries.reserve(rows->size());
    for (const auto& row : *rows) {
        Entry entry;
        if (!std::holds_alternative<Value::Object>(row.data) || !decode(row, entry)) {
            return Invalid(error, std::string(name) + "[" + std::to_string(entries.size()) + "] " +
                                  (error.empty() ? "条目无效" : error));
        }
        entries.push_back(std::move(entry));
    }
    return true;
}

bool ValidExpression(std::string_view expression) {
    if (expression == "$param" || expression == "-$param") return true;
    if (expression.starts_with("$policy:")) {
        expression.remove_prefix(8);
        const auto colon = expression.find(':');
        if (colon == 0 || expression.empty()) return false;
        if (colon == std::string_view::npos) return true;
        expression.remove_prefix(colon + 1);
    }
    i64 value{};
    return sub_detail::ParseI64Text(expression, value);
}

using FieldKinds = std::map<u32, std::string>;
using RelationTypes = std::map<u64, HostRelationTypeSpec>;

bool CheckRule(const Value& row, const HostRuleSpec& rule, const FieldKinds& fields,
               const RelationTypes& relations, std::string& error) {
    if (!CheckMembers(row, rule.ToValue(), error)) return false;
    if (rule.mode != "immediate" && rule.mode != "long") return Invalid(error, "mode 无效");
    if ((rule.rule_id == AuthorMutationRule) != (rule.engine_kind == "author_mutate") ||
        (rule.engine_kind != "author_mutate" && rule.engine_kind != "declarative"))
        return Invalid(error, "engine_kind 与法则编号不匹配");
    if (rule.cost_field_id && !fields.contains(rule.cost_field_id))
        return Invalid(error, "法则引用了未声明的字段");
    if (!rule.cost_expr.empty() && !ValidExpression(rule.cost_expr)) return Invalid(error, "cost_expr 无效");
    if (!rule.links.empty()) {
        const auto type=relations.find(1);
        if (type==relations.end()) return Invalid(error,"关系变化缺少类型声明");
        kernel::RelationState form;
        form.options=BuildSessionRelationOptions(relations);
        for (const auto& link:rule.links) {
            kernel::RelationFactSpec shape;
            shape.type={1,1};
            if (!link.term.Assign(&form,shape,error)) return false;
            for (const auto& transfer:link.transfers) {
                const auto& options=type->second.attributes;
                const auto entry=std::find_if(options.begin(),options.end(),[&](const auto& field){return field.name==transfer.name;});
                if (entry==options.end() || !fields.contains(transfer.field) || fields.at(transfer.field)!=entry->kind ||
                    (transfer.accumulate && entry->kind!="int" && entry->kind!="real"))
                    return Invalid(error,"关系写入的来源类型无效 "+transfer.name);
            }
        }
    }
    const auto* ops = Member(row, "ops");
    if (!ops) return true;
    const auto* items = std::get_if<Value::Array>(&ops->data);
    if (!items || items->size() != rule.ops.size()) return Invalid(error, "ops 包含无效操作");
    for (std::size_t i = 0; i < items->size(); ++i) {
        const auto& op = rule.ops[i];
        const auto& raw = (*items)[i];
        const auto path = "ops[" + std::to_string(i) + "] ";
        if (!CheckMembers(raw, op.ToValue(), error)) return Invalid(error, path + error);
        if (!Member(raw, "op") || (op.op != "add" && op.op != "set" && op.op != "cycle" && op.op != "when" && op.op != "set_bool" &&
            op.op != "conditional_set" && op.op != "transfer_to_target" && op.op != "graph_flow" && op.op != "create_relation"))
            return Invalid(error, path + "操作类型无效");
        if (op.op == "create_relation" || op.op == "graph_flow") {
            if (op.op == "graph_flow" && !op.selector.starts_with("relation_edges:"))
                return Invalid(error, path + "需要关系选择器");
            const auto target = op.op == "create_relation" ? op.relation_type : op.selector.substr(15);
            u64 id{};
            if ((!ParseJsonInteger(target, id) || !relations.contains(id)) &&
                std::none_of(relations.begin(), relations.end(), [&](const auto& rel) { return rel.second.name == target; }))
                return Invalid(error, path + "关系类型未声明");
            if (op.op == "create_relation") continue;
        } else if (op.op != "transfer_to_target") {
            const std::string_view selector = op.selector;
            i64 id{};
            if (selector != "actor" && selector != "target" && selector != "target_or_actor" &&
                !(selector.starts_with("entity:") && ParseJsonInteger(selector.substr(7), id) && id > 0) &&
                !(selector.starts_with("category:") && selector.size() > 9) &&
                !(selector.starts_with("target_or_first_category:") && selector.size() > 25))
                return Invalid(error, path + "对象选择器无效");
        }
        if (!fields.contains(op.field_id) || (op.secondary_field_id && !fields.contains(op.secondary_field_id)))
            return Invalid(error, path + "字段未声明");
        if (op.literal) {
            const auto& kind=fields.at(op.field_id);
            const auto& data=op.literal->data;
            PropertyValue value;
            if (op.op!="set" || (kind=="text" && !std::holds_alternative<std::string>(data)) ||
                (kind=="bool" && !std::holds_alternative<bool>(data)) ||
                ((kind=="int" || kind=="real") && !std::holds_alternative<Decimal>(data)) ||
                !sub_detail::JsonToProp(kind,*op.literal,value)) return Invalid(error,path+"赋值类型无效");
            continue;
        }
        if (op.op == "cycle" || op.op == "when") {
            i64 amount{};
            if (fields.at(op.field_id) != "int" || !sub_detail::ParseI64Text(op.amount_expr, amount))
                return Invalid(error, path + "需要整数属性和整数增量");
            if (op.op == "cycle" && op.threshold <= 0)
                return Invalid(error, path + "周期必须大于零");
            if (op.op == "when" && (!op.secondary_field_id || fields.at(op.secondary_field_id) != "int"))
                return Invalid(error, path + "条件需要已声明的整数来源属性");
        }
        if (op.op != "set_bool" && op.op != "conditional_set" && !ValidExpression(op.amount_expr))
            return Invalid(error, path + "amount_expr 无效");
    }
    return true;
}

bool ReadEntityFields(const Value& values, const FieldKinds& kinds, const std::map<std::string, u32>& names,
                      BlueprintSeedEntity& entity, std::string& error) {
    const auto put = [&](u32 id, const Value& value) {
        const auto field = kinds.find(id);
        const auto path = "fields." + std::to_string(id);
        if (field == kinds.end()) return Invalid(error, path + " 未声明");
        PropertyValue property;
        const auto& kind = field->second;
        if ((kind == "real" && !NumberText(value)) || (kind == "text" && !std::holds_alternative<std::string>(value.data)) ||
            !sub_detail::JsonToProp(kind, value, property)) return Invalid(error, path + " 需要 " + kind + " 类型");
        if (!entity.fields.emplace(id, std::move(property)).second) return Invalid(error, path + " 重复赋值");
        return true;
    };
    if (const auto* object = std::get_if<Value::Object>(&values.data)) {
        for (const auto& [name, value] : *object) {
            u64 id{};
            if (const auto it = names.find(name); it != names.end()) id = it->second;
            else if (!ParseJsonInteger(name, id) || id > (std::numeric_limits<u32>::max)())
                return Invalid(error, "fields." + name + " 未声明");
            if (!put(static_cast<u32>(id), value)) return false;
        }
        return true;
    }
    const auto* entries = std::get_if<Value::Array>(&values.data);
    if (!entries) return Invalid(error, "fields 需要对象或数组");
    for (const auto& item : *entries) {
        u64 fid{};
        const auto* value = Member(item, "value");
        if (!value || !sub_detail::ReadU64Json(item, "field_id", fid) || fid > (std::numeric_limits<u32>::max)())
            return Invalid(error, "fields 需要有效的 field_id 和 value");
        const auto id = static_cast<u32>(fid);
        if (!put(id, *value)) return false;
        std::string text;
        if ((Member(item, "kind") && (!common_detail::ReadString(item, "kind", text) || kinds.at(id) != text)) ||
            (Member(item, "name") && (!common_detail::ReadString(item, "name", text) || !names.contains(text) || names.at(text) != id)))
            return Invalid(error, "fields." + std::to_string(id) + " 名称或类型与定义不一致");
    }
    return true;
}

} // namespace

std::optional<BlueprintDescriptor> ReadBlueprint(
        std::string_view fallback_id, const Value& content, bool relations_semantics,
        std::string& error) {
    error.clear();
    const auto read_text = [](const Value& row, const char* key, std::string& out) {
        return !Member(row, key) || common_detail::ReadString(row, key, out);
    };
    if (!std::holds_alternative<Value::Object>(content.data)) {
        error="草稿需要世界定义对象";
        return std::nullopt;
    }
    BlueprintDescriptor bp;
    if (!package::native::Local()->Resolve(content,bp.native_extensions,error)) return std::nullopt;
    const package::native::Scope native_scope(bp.native_extensions);
    bp.id=std::string(fallback_id);
    bp.domain=relations_semantics ? "relations-authored" : "scalar-authored";
    bp.domain_label=relations_semantics ? "关系世界" : "标量世界";
    for (const auto& [_,category]:DefaultCategories()) bp.categories.push_back(category);
    if (relations_semantics)
        for (const auto& [_,type]:DefaultRelationTypes()) bp.relation_types.push_back(type);
    if (!read_text(content, "title", bp.title) || !read_text(content, "domain", bp.domain) ||
        !read_text(content, "domain_label", bp.domain_label) || !read_text(content, "summary", bp.summary)) {
        error = "蓝图名称、领域和摘要需要文本";
        return std::nullopt;
    }

    std::set<std::string> categories, type_names;
    std::set<u64> types, rules;
    std::set<u32> fields;
    std::map<std::string, u32> names;
    if (!ReadSection(content, "categories", bp.categories, error, [&](const Value& row, HostCategorySpec& item) {
            return HostCategorySpec::FromValue(row, item) && CheckMembers(row, item.ToValue(), error) &&
                (categories.insert(item.id).second || Invalid(error, "类别编号重复"));
        }) ||
        !ReadSection(content, "relation_types", bp.relation_types, error, [&](const Value& row, HostRelationTypeSpec& item) {
            return HostRelationTypeSpec::FromValue(row, item) && CheckMembers(row, item.ToValue(), error) &&
                ((types.insert(item.type_id).second && type_names.insert(item.name).second) || Invalid(error, "关系类型重复"));
        }) ||
        !ReadSection(content, "fields", bp.fields, error, [&](const Value& row, HostFieldSchemaSpec& item) {
            if (!HostFieldSchemaSpec::FromValue(row, item) || !CheckMembers(row, item.ToValue(), error)) return false;
            if (item.kind != "int" && item.kind != "real" && item.kind != "bool" && item.kind != "text")
                return Invalid(error, "kind 无效");
            if (item.visibility != "public" && item.visibility != "affiliated" && item.visibility != "author_only")
                return Invalid(error, "visibility 无效");
            if (item.min_val && item.max_val && *item.min_val > *item.max_val) return Invalid(error, "字段范围无效");
            return fields.insert(item.field_id).second || Invalid(error, "字段编号重复");
        })) return std::nullopt;

    FieldKinds kinds;
    for (const auto& field : bp.fields) {
        if (!names.emplace(field.name, field.field_id).second) {
            error = "fields 字段名称重复 " + field.name;
            return std::nullopt;
        }
        if (population::Internal(field.field_id)) {error="属性编号在对象生命周期保留区内";return std::nullopt;}
        kinds.insert_or_assign(field.field_id, field.kind);
    }
    RelationTypes relations;
    for (const auto& type : bp.relation_types) relations.insert_or_assign(type.type_id, type);
    if (!ReadSection(content, "rules", bp.rules, error, [&](const Value& row, HostRuleSpec& rule) {
            return HostRuleSpec::FromValue(row, rule) && CheckRule(row, rule, kinds, relations, error) &&
                (rules.insert(rule.rule_id).second || Invalid(error, "法则编号重复"));
        })) return std::nullopt;

    if (relations.size() > BuildSessionRelationOptions({}).limits.max_type_declarations) {
        error = "relation_types 数量超出运行时支持范围";
        return std::nullopt;
    }

    std::set<u64> ids;
    u64 next_id = 1;
    if (!ReadSection(content, "entities", bp.entities, error, [&](const Value& row, BlueprintSeedEntity& item) {
            u64 id = next_id;
            const auto* key = Member(row, "id") ? "id" : "entity_id";
            if ((Member(row, key) && !sub_detail::ReadU64Json(row, key, id)) || !id || !ids.insert(id).second)
                return Invalid(error, "实体编号无效或重复");
            if (id >= next_id && id != (std::numeric_limits<u64>::max)()) next_id = id + 1;
            item.id = PersistentIdentity{id};
            item.name = "Entity #" + std::to_string(id);
            item.category = "entity";
            i64 x = static_cast<i64>((id * 3u) % 14u + 1u);
            i64 y = static_cast<i64>((id * 5u) % 14u + 1u);
            if (!read_text(row, "name", item.name) || !read_text(row, "category", item.category) ||
                (Member(row, "grid_x") && !sub_detail::ReadI64Json(row, "grid_x", x)) ||
                (Member(row, "grid_y") && !sub_detail::ReadI64Json(row, "grid_y", y)) ||
                !std::in_range<std::int32_t>(x) || !std::in_range<std::int32_t>(y))
                return Invalid(error, "实体名称、类别或坐标无效");
            item.grid_x = static_cast<std::int32_t>(x);
            item.grid_y = static_cast<std::int32_t>(y);
            const auto* values = Member(row, "fields");
            return !values || ReadEntityFields(*values, kinds, names, item, error);
        })) return std::nullopt;
    if (!Member(content, "entities"))
        for (const auto& entity : bp.entities) ids.insert(entity.id.value);
    for (const auto& entity : bp.entities) {
        for (const auto& field : bp.fields) {
            const auto entry=entity.fields.find(field.field_id);
            if (entry!=entity.fields.end() && !field.Accepts(entry->second)) {
                error="对象「"+entity.name+"」的「"+field.name+"」初值不符合属性类型或范围";
                return std::nullopt;
            }
        }
    }
    const auto unavailable=[&](std::string reason)->std::optional<BlueprintDescriptor> {
        error=std::move(reason);
        return std::nullopt;
    };
    auto subjects=ids;
    for (const auto& rule:bp.rules) for (const auto& batch:rule.population_changes) {
        if (!batch.opening.empty() && batch.object.IsValid() && !subjects.contains(batch.object.value))
            return unavailable("开局批次需要的来源尚未产生 "+batch.opening);
        for (const auto& [_,slot]:batch.roster) if (!subjects.insert(slot.id).second)
            return unavailable("开局身份已经使用 "+std::to_string(slot.id));
    }
    std::map<core::u32,HostFieldSchemaSpec> properties;
    for (const auto& field:bp.fields) properties.emplace(field.field_id,field);
    std::shared_ptr<const chronology::Timeline> timeline;
    bool scheduled=false;
    for (const auto& rule:bp.rules) if (rule.IsAdvance()) {
        if (scheduled) return unavailable("一个运行时只能绑定一条时钟入口，其他过程请用时间域与调度条件");
        scheduled=true;
        timeline=rule.timeline;
    }
    for (auto& rule:bp.rules) {
        if (!rule.IsAdvance() && rule.timeline) {
            if (!timeline || timeline->Identity()!=rule.timeline->Identity())
                return unavailable("行动引用的时间域与当前开局不同");
            rule.timeline=timeline;
        }
        if (!rule.CheckComputation(properties,subjects,error)) return std::nullopt;
    }

    std::map<std::string,const population::Change*> cohorts;
    std::map<std::pair<core::u64,core::u32>,std::string> accounts;
    for (const auto& rule:bp.rules) {
        std::set<std::string> used;
        for (const auto& change:rule.population_changes) if (change.pool) {
            const auto& pool=*change.pool;
            if (change.opening.empty() && !used.insert(pool.id).second) return unavailable("同一条法则只能结算一次群体 "+pool.id);
            const auto [pos,inserted]=cohorts.emplace(pool.id,&change);
            if (!inserted && (pos->second->object!=change.object || pos->second->kind!=change.kind ||
                !pool.Compatible(*pos->second->pool))) return unavailable("同一群体必须使用相同的来源、类别、剩余数量与资源对应关系");
            const auto source=std::find_if(bp.entities.begin(),bp.entities.end(),[&](const auto& e){return e.id==change.object;});
            if (source==bp.entities.end()) return unavailable("按需展开缺少来源对象");
            const auto balance=[&](core::u32 field,bool own) {
                const auto it=source->fields.find(field);
                if (it==source->fields.end()) return false;
                const auto* initial=std::get_if<core::i64>(&it->second.StorageValue());
                if (!initial || *initial<0 || *initial>9007199254740991ll) return false;
                if (!own) return true;
                const auto entry=accounts.emplace(std::make_pair(source->id.value,field),pool.id);
                return entry.second || entry.first->second==pool.id;
            };
            if (!balance(pool.remaining,true) || !balance(pool.demand,false))
                return unavailable("请在来源对象上指定非负的展开需求，剩余数量需由本群体独占");
            for (const auto& resource:pool.resources) {
                if (!balance(resource.aggregate,true)) return unavailable("每项群体库存须有非负初值且由本群体独占");
                const auto slot=std::find_if(bp.fields.begin(),bp.fields.end(),[&](const auto& entry){return entry.field_id==resource.individual;});
                if (slot==bp.fields.end() || !slot->Accepts(kernel::PropertyValue(core::i64{0})))
                    return unavailable("个体资源须能在收回时清零");
            }
        }
    }
    kernel::RelationState relation_form;
    relation_form.options=BuildSessionRelationOptions(relations);
    for (const auto& rule:bp.rules) for (const auto& change:rule.population_changes) {
        if (change.relation.empty()) continue;
        kernel::RelationFactSpec edge;
        edge.type={1,1};
        if (!change.term.Assign(&relation_form,edge,error)) return std::nullopt;
        if (Member(change.source,"cost_property")) {
            std::string name;
            (void)common_detail::ReadString(change.source,"cost_property",name);
            const auto* field=RelationField::Find(&relation_form,edge.type,name);
            if (!field || field->kind!=kernel::PropertyValueKind::SIGNED_INTEGER) {
                error="分配成本需要整数类型的关系属性 "+name;
                return std::nullopt;
            }
        }
    }
    if (!ReadSection(content, "relations", bp.relations, error, [&](const Value& row, BlueprintSeedRelation& item) {
            const auto endpoint = [&](const char* key, const char* alias, PersistentIdentity& id) {
                return sub_detail::ReadU64Json(row, Member(row, key) ? key : alias, id.value) && subjects.contains(id.value);
            };
            if (!endpoint("from_entity", "from", item.from) || !endpoint("to_entity", "to", item.to))
                return Invalid(error, "关系需要两个已存在的实体端点");
            if (Member(row, "type_id") && !sub_detail::ReadU64Json(row, "type_id", item.type_id))
                return Invalid(error, "type_id 无效");
            if (Member(row, "type_name") || Member(row, "relation_type")) {
                std::string name;
                if (!common_detail::ReadString(row, Member(row, "type_name") ? "type_name" : "relation_type", name))
                    return Invalid(error, "关系类型名称无效");
                const auto type = std::find_if(bp.relation_types.begin(), bp.relation_types.end(),
                                               [&](const auto& t) { return t.name == name; });
                if (type == bp.relation_types.end() || (Member(row, "type_id") && type->type_id != item.type_id))
                    return Invalid(error, "关系类型未声明或编号不匹配");
                item.type_id = type->type_id;
            }
            const auto type = relations.find(item.type_id);
            if (type == relations.end()) return Invalid(error, "关系类型未声明");
            if (item.from == item.to && !type->second.allow_self_loop) return Invalid(error, "此关系不允许自环");
            kernel::RelationFactSpec fact;
            fact.type={item.type_id,1};
            return read_text(row, "note", item.note) && item.term.Read(row,error) && item.term.Assign(&relation_form,fact,error);
        })) return std::nullopt;
    if (Member(content,"semantics") || Member(content,"semantics_lock")) {
        HostRuleRuntimeBridge source;
        if (!source.LoadSemantics(content,error)) return std::nullopt;
        const auto step=std::find_if(bp.rules.begin(),bp.rules.end(),[](const auto& row){return row.IsAdvance();});
        std::map<core::u32,std::string> units;
        for (const auto& field:bp.fields) units.emplace(field.field_id,field.unit);
        if (source.semantics && !computation::CheckSemanticReferences(*source.semantics,kinds,subjects,error,
            step==bp.rules.end()?nullptr:step->timeline.get(),&units))
            return std::nullopt;
        bp.semantics=std::move(source.semantics);
    }
    if (!blueprint_play::Compile(Member(content,"gameplay"),bp,nullptr,error) ||
        !blueprint_play::BindApplication(Member(content,"application"),bp,nullptr,error) ||
        !blueprint_play::ReadViews(Member(content,"views"),bp,nullptr,error)) return std::nullopt;
    return bp;
}

Value PackageDraft::Source() const {
    Value::Object pins;
    for (const auto& [name, digest] : dependency_lock) pins.emplace_back(name, Value{digest});
    Value::Object result{{"package_id", Value{definition->package_id}}, {"version", Value{definition->version_text}},
                         {"content_id", Value{definition->content_digest}}, {"params", params},
                         {"dependency_lock", Value{std::move(pins)}}};
    if (!definition->extension.empty()) result.emplace_back("extension",Value(definition->extension));
    if (definition->native_extensions) definition->native_extensions->Write(result);
    if (std::holds_alternative<Value::Object>(opening.data)) result.emplace_back("opening", opening);
    return Value(std::move(result));
}

bool PackageDraft::Read(const CommonDraftRecord& draft, const WorldPackageLoader& loader, std::string& error) {
    const auto& content = draft.content.value;
    const auto* source = Member(content, "package_source");
    const auto* fields = source ? std::get_if<Value::Object>(&source->data) : nullptr;
    const auto* parameters = source ? Member(*source, "params") : nullptr;
    const auto* lock = source ? Member(*source, "dependency_lock") : nullptr;
    const auto* pins = lock ? std::get_if<Value::Object>(&lock->data) : nullptr;
    std::string id, version, digest;
    const auto* defaults = source ? Member(*source, "opening") : nullptr;
    std::string extension;
    const auto* selected=source?Member(*source,"extension"):nullptr;
    const bool native=source && Member(*source,"native_extensions") && Member(*source,"native_lock");
    if (!fields || fields->size() != (defaults ? 6u : 5u)+(selected?1u:0u)+(native?2u:0u) ||
        (selected && (!common_detail::ReadString(*source,"extension",extension) || extension.empty())) ||
        (defaults && !std::holds_alternative<Value::Object>(defaults->data)) ||
        !pins || !parameters || !std::holds_alternative<Value::Object>(parameters->data) ||
        !common_detail::ReadString(*source, "package_id", id) || id.empty() ||
        !common_detail::ReadString(*source, "version", version) || version.empty() ||
        !common_detail::ReadString(*source, "content_id", digest) || digest.empty()) {
        error = "世界包来源缺少版本、参数或依赖锁";
        return false;
    }
    definition = loader.FindPackage(id, digest);
    if (!definition || definition->extension!=extension || definition->version_text != version || definition->content_digest != digest || !definition->lock_verified) {
        error = "未找到匹配的已验证世界包 " + id + " " + version + " " + digest;
        return false;
    }
    if (bool(definition->native_extensions)!=native ||
        (native && (authoring_schema::Json(definition->native_extensions->declared)!=authoring_schema::Json(*Member(*source,"native_extensions")) ||
            authoring_schema::Json(definition->native_extensions->Lock())!=authoring_schema::Json(*Member(*source,"native_lock"))))) {
        error="作品依赖与已选世界包的扩展声明不一致";
        return false;
    }
    if (!draft.dependencies.empty()) {
        error = "世界包草稿不能叠加通用蓝图依赖";
        return false;
    }
    for (const auto& [key, value] : std::get<Value::Object>(content.data)) {
        if (key == "package_source") continue;
        if ((key == "title" || key == "source_world_key") && std::holds_alternative<std::string>(value.data)) continue;
        const auto* list = std::get_if<Value::Array>(&value.data);
        if ((key == "entities" || key == "definitions") && list && list->empty()) continue;
        error = "世界包草稿无法应用字段 " + key;
        return false;
    }
    opening = defaults ? *defaults : Value{};
    params = *parameters;
    dependency_lock.clear();
    for (const auto& [name, pin] : *pins) {
        const auto* text = std::get_if<std::string>(&pin.data);
        if (name.empty() || !text || text->empty()) {
            error = "世界包依赖锁无效";
            return false;
        }
        dependency_lock.emplace(name, *text);
    }
    return true;
}

bool PackageDraft::Prepare(const WorldPackageLoader& loader, WorldAddress address,
                           WorldPackageInstantiationResult& instance, std::string& error) const {
    instance = loader.InstantiatePackage(definition->package_id, address, params, {},
                                         definition->content_digest, &dependency_lock);
    if (instance.ok && instance.session && instance.session->MutableRuntime())
        return std::holds_alternative<std::monostate>(opening.data) ||
               authoring_package::ApplyOpening(instance, *definition, opening, error);
    error = instance.error_message.empty() ? "无法按已锁定的世界包定义创建实例" : instance.error_message;
    return false;
}

bool InteractiveRule(const HostedWorldSession& session,RuleId rule) {
    return session.Interactive(rule);
}

bool ReplayInputs(HostedWorldSession& session,const Value::Array& inputs,SubmitAction submit,
                  std::string& error,Value::Array* outcomes,TrialProgress progress,const std::atomic_bool* cancelled) {
    using namespace studio_detail;
    if (!session.ActiveRuntime()) {error="无法读取运行中的世界";return false;}
    const auto settle=[&](std::string& message) {
        return runtime_detail::SettleDue(session,message,[&](const WorldSnapshot& start,const WorldSnapshot& end,
                const ActiveLongAction& action,const ActionReceipt& receipt) {
            const auto& request=action.request;
            PlayerRuntime::RecordSnapshotTransitionLocked(session,start,end,receipt.action_id,request.rule_id,
                                                         request.actor,request.target,"world-clock",false);
        });
    };
    std::size_t sequence{};
    std::map<u64,ActionId> started;
    for (const auto& input:inputs) {
        if (cancelled && cancelled->load()) {error="已取消预览行动";return false;}
        const auto reject=[&](std::string reason) {
            error="第 "+std::to_string(sequence+1)+" 项行动 "+std::move(reason);
            return false;
        };
        const auto* args=std::get_if<Value::Object>(&input.data);
        const auto op=Member(input,"op") ? authoring_schema::Str(input,"op") : "act";
        const bool step=op=="step";
        if (!args) return reject("需要行动参数对象");
        if (op=="cancel") {
            u64 id{};
            u64 turn{};
            if (session.definition_session || args->size()!=2) return reject("取消操作需要行动编号或启动步骤");
            if (Member(input,"started_at")) {
                if (!sub_detail::ReadU64Json(input,"started_at",turn) || !started.contains(turn))
                    return reject("所指步骤没有启动可取消的持续行动");
                id=started.at(turn);
            } else if (!sub_detail::ReadU64Json(input,"action_id",id) || !id)
                return reject("取消行动需要有效的行动编号");
            const auto active=session.ActiveRuntime()->GetActiveLongAction(id);
            if (!active || !session.PendingRule(*active)) return reject("找不到持续行动");
            const auto initial=session.ActiveRuntime()->Snapshot();
            const auto rc=session.ActiveRuntime()->AdvanceLongAction(id,ActionState::CANCELLED,std::nullopt,session.next_action_req_seq++);
            if (!rc.Succeeded() || rc.state!=ActionState::CANCELLED) return reject(rc.reason);
            PlayerRuntime::RecordSnapshotTransitionLocked(session,initial,session.ActiveRuntime()->Snapshot(),id,
                active->request.rule_id,active->request.actor,active->request.target,"author",false);
            session.action_terms.erase(id);
            std::string reason;
            if (!settle(reason) || !blueprint_play::RunRoleTurns(session,reason,cancelled,false)) return reject(reason);
            if (outcomes) outcomes->emplace_back(Value::Object{{"op",Value(op)},{"action_id",Number(id)},
                {"state",Value("CANCELLED")},{"revision",Number(session.ActiveRuntime()->GetRevision())},
                {"world_time",SignedNumber(session.ActiveRuntime()->GetWorldTime())}});
            ++sequence;
            if (progress) progress(session,sequence);
            continue;
        }
        if (op!="act" && !step) return reject("需要 step、act 或 cancel");
        for (const auto& [key,_]:*args)
            if (key!="op" && (step || (key!="actor" && key!="actor_name" && key!="rule_id" && key!="action_name" && key!="target" && key!="target_name" && key!="parameters")))
                return reject("无法识别参数 "+key);
        auto& runtime=*session.ActiveRuntime();
        const auto prior_revision=runtime.GetRevision();
        if (step && session.definition_session) {
            std::string message;
            if (!authoring::StepPackage(session,message)) return reject(message.empty() ? "世界包未推进" : message);
            if (outcomes) outcomes->emplace_back(Value::Object{{"op",Value("step")},{"revision",Number(runtime.GetRevision())},
                {"world_time",SignedNumber(runtime.Snapshot().time)}});
            ++sequence;
            if (progress) progress(session,sequence);
            continue;
        }
        ActionRequest request;
        request.address=runtime.GetAddress();
        request.expected_revision=prior_revision;
        request.request_id=session.next_action_req_seq++;
        u64 rule{},actor{},target{};
        std::string action_name;
        if (step) {
            const auto* advance=session.AdvanceRule();
            if (!advance) return reject("这个作品没有定义自动推进");
            rule=advance->rule_id;
        } else {
            const auto resolve_entity=[&](const char* id,const char* alias,u64& value,bool required) {
                const bool exact=Member(input,id)!=nullptr;
                if (exact && (!sub_detail::ReadU64Json(input,id,value) || !value)) return false;
                if (!Member(input,alias)) return exact || !required;
                const auto name=authoring_schema::Str(input,alias);
                if (name.empty()) return false;
                u64 identity{};
                for (const auto& [key,label]:session.entity_labels) {
                    if (label.retired || label.name!=name || (exact && key.value!=value) || !runtime.HasEntity(key)) continue;
                    if (identity) return false;
                    identity=key.value;
                }
                if (!identity) return false;
                value=identity;
                return true;
            };
            if (!resolve_entity("actor","actor_name",actor,true) || !resolve_entity("target","target_name",target,false))
                return reject("行动者或目标未在场、名称重复或与给出的编号不符");
            const bool exact=Member(input,"rule_id")!=nullptr;
            if (exact && (!sub_detail::ReadU64Json(input,"rule_id",rule) || !rule || !std::in_range<RuleId>(rule)))
                return reject("行动编号无效");
            if (Member(input,"action_name")) {
                action_name=authoring_schema::Str(input,"action_name");
                if (action_name.empty()) return reject("请指定行动名称");
                u64 match{};
                const auto include=[&](RuleId id) {
                    if (exact && rule!=id) return true;
                    if (match && match!=id) return false;
                    match=id;
                    return true;
                };
                if (session.definition_session && !session.ObjectPackage()) {
                    const auto state=runtime.Snapshot();
                    const auto* owner=session.definition_session->OperationsFor(PersistentIdentity{actor},state);
                    if (owner) for (const auto& [id,operation]:owner->operations)
                        if (InteractiveRule(session,id) && operation.behavior.id==action_name && !include(id))
                            return reject("当前对象有多项同名行为，请指定编号");
                } else for (const auto& entry:session.rules) {
                    if (entry.IsAdvance() || !blueprint_play::IsPlayableAction(entry)) continue;
                    const auto& title=entry.engine_kind=="package"?entry.name:entry.title;
                    if (title==action_name && !include(entry.rule_id)) return reject("同名行动不止一项，请指定编号");
                }
                if (!match) return reject("没有匹配的行动 "+action_name);
                rule=match;
            } else if (!exact) return reject("需要行动编号或行动名称");
        }
        if (session.definition_session) {
            if (!session.ObjectPackage()) {
                const auto state=runtime.Snapshot();
                const auto* binding=session.definition_session->OperationsFor(PersistentIdentity{actor},state);
                if (!InteractiveRule(session,rule) || !binding || !binding->operations.contains(rule))
                    return reject("请从当前对象的可用行动中选择。定时法则由时钟推进，跨世界操作不进入独立运行");
                if (target && !state.HasEntity(PersistentIdentity{target})) return reject("目标对象当前不在场");
            }
        } else {
            const auto it=std::find_if(session.rules.begin(),session.rules.end(),[&](const auto& spec) {
                return spec.rule_id==rule && spec.rule_id!=AuthorMutationRule;
            });
            if (it==session.rules.end() || (it->mode!="immediate" && !it->Timed())) return reject("请选择作品声明的行动法则");
        }
        if (session.ObjectPackage()) {
            std::string issue;
            if (!runtime_detail::EncodeObjectAction(session,static_cast<RuleId>(rule),PersistentIdentity{target},
                    Member(input,"parameters"),request.parameters,issue)) return reject(std::move(issue));
        } else if (const auto* params=Member(input,"parameters")) {
            if (!common_detail::ReadString(input,"parameters",request.parameters))
                request.parameters=authoring_schema::Json(*params);
            if (session.definition_session) request.parameters=EncodePackageOpParams(request.parameters);
        }
        request.actor=PersistentIdentity{actor};
        request.target=PersistentIdentity{target};
        request.rule_id=static_cast<RuleId>(rule);
        std::optional<WorldSnapshot> start;
        if (session.UsesRoleActions() || session.definition_session) start=runtime.Snapshot();
        if (start) session.CaptureComputation(request.rule_id);
        const auto receipt=submit(session,request);
        if (!receipt.Succeeded() || (receipt.state!=ActionState::COMPLETED && receipt.state!=ActionState::RUNNING))
            return reject(receipt.reason.empty() ? "法则未能完成行动" : receipt.reason);
        if (receipt.state==ActionState::RUNNING) started.emplace(sequence+1,receipt.action_id);
        if (start) {
            const auto state=runtime.Snapshot();
            PlayerRuntime::RecordSnapshotTransitionLocked(session,*start,state,receipt.action_id,
                request.rule_id,request.actor,request.target,"author",receipt.state==ActionState::RUNNING);
            if (session.projection) session.projection->SyncFromSnapshot(state);
        }
        std::string reason;
        if (!settle(reason)) return reject(reason);
        if (session.UsesRoleActions() &&
            !blueprint_play::RunRoleTurns(session,reason,cancelled,session.Advances(rule))) return reject(reason);
        if (outcomes) outcomes->emplace_back(Value::Object{
            {"op",Value(op)},{"rule_id",Number(rule)},{"actor",Number(actor)},{"target",Number(target)},
            {"action_id",Number(receipt.action_id)},{"state",Value(runtime_detail::ActionStateName(receipt.state))},{"effects_applied",Value(receipt.effects_applied)},
            {"revision",Number(runtime.GetRevision())},{"world_time",SignedNumber(runtime.GetWorldTime())}});
        ++sequence;
        if (progress) progress(session,sequence);
    }
    return true;
}

bool RunTrial(HostedWorldSession& session,const CommonSnapshotRef& draft,const Value::Array& inputs,
              SubmitAction submit,Value& result,std::string& error,const std::atomic_bool* cancelled) {
    Value::Array steps,relations,rules;
    if (!ReplayInputs(session,inputs,std::move(submit),error,&steps,[&](const auto&,core::u64 used) {
        core::OperationProgress::Report("试运行行动",used,inputs.size());
    },cancelled)) return false;
    if (cancelled && cancelled->load()) {error="已取消预览";return false;}
    const auto snapshot=session.definition_session ? session.ActiveRuntime()->FilteredSnapshot(session.SnapshotFilter()) :
        session.ActiveRuntime()->Snapshot();
    if (const auto* store=snapshot.relations.Get()) {
        for (const auto& [id,fact]:store->facts) {
            if (RelationModel::Query(*store,id,snapshot.time).status!=RelationQueryStatus::ACTIVE) continue;
            Value::Array endpoints;
            Value::Object attributes;
            for (const auto& item:fact.spec.endpoints)
                endpoints.emplace_back(Value::Object{{"role",Number(item.role_id)},{"entity",Number(item.entity.value)}});
            for (const auto& [attribute,v]:fact.spec.attributes)
                attributes.emplace_back(std::to_string(attribute),EditorValue(v));
            Value::Object edge{{"id",Number(id.value)},{"type_id",Number(fact.spec.type.type_id)},
                {"endpoints",Value(std::move(endpoints))},{"attributes",Value(std::move(attributes))}};
            RelationTerm::Describe(edge,fact,snapshot.time,snapshot.relations.Get());
            relations.emplace_back(std::move(edge));
        }
    }
    if (!session.UsesRoleActions()) {
        std::set<const void*> classes;
        for (const auto& [id,_]:snapshot.entities) {
            const auto* owner=session.definition_session->OperationsFor(id,snapshot);
            if (!owner || !classes.insert(owner).second) continue;
            for (const auto& [rule,op]:owner->operations) if (InteractiveRule(session,rule)) rules.emplace_back(Value::Object{
                {"rule_id",Number(rule)},{"name",Value(op.behavior.id)},
                {"capability",Value(op.behavior.capability.resource.id)},{"model",Value(op.behavior.model.resource.id)}});
        }
    } else for (const auto& rule:session.rules) rules.push_back(EditorRule(rule));
    Value status(Value::Object{{"revision",Number(snapshot.revision)},{"world_time",SignedNumber(snapshot.time)},
        {"entity_count",Number(snapshot.entities.size())},{"relation_count",Number(relations.size())},
        {"rule_count",Number(rules.size())}});
    result=Value(Value::Object{{"draft",draft.ToValue()},{"steps",Value(std::move(steps))},{"pending",runtime_detail::PendingActions(session)},
        {"agents",blueprint_play::RoleActivity(session)},
        {"entities",Entities(session,snapshot)},{"relations",Value(std::move(relations))},{"rules",Value(std::move(rules))},
        {"status",std::move(status)},{"revision",Number(snapshot.revision)},{"world_time",SignedNumber(snapshot.time)},
        {"local_times",session.LocalTimes(snapshot.time)}});
    return true;
}

} // namespace worldloom::apps::authoring_pipeline
