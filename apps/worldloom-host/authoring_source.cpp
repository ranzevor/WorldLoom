#include "authoring_source.hpp"

#include "authoring_blueprint.hpp"
#include "authoring_trial.hpp"
#include "authoring_pipeline.hpp"
#include "studio_extension.hpp"
#include <worldloom/sdk/v1/opening.hpp>
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>
#include <set>
#include <type_traits>
#include <string_view>
#include <utility>

namespace worldloom::apps::authoring_source {
namespace {
using namespace core;
using sub_detail::DecI64;
using sub_detail::DecU64;
using sub_detail::ReadI64Json;
using sub_detail::ReadU64Json;
using package::AuthoringWorkbenchService;
using package::WorldPackageLoader;

using namespace opening_value;

bool Same(const Value& a, const Value& b) {
    std::string left,right;
    return SerializeCanonicalJson(a,left)==JsonError::NONE && SerializeCanonicalJson(b,right)==JsonError::NONE &&
           left==right;
}

bool Integer(std::string_view text, i64& value) {
    if (text.empty()) return false;
    const auto end=text.data()+text.size();
    const auto parsed=std::from_chars(text.data(),end,value);
    return parsed.ec==std::errc{} && parsed.ptr==end;
}

std::optional<package::CommonDraftRecord> Published(const AuthoringWorkbenchService& workbench,
                                                    const CommonVersionRef& release) {
    const auto published=workbench.Release(release);
    if (!published) return std::nullopt;
    return workbench.GetStoredDraftRevision(published->draft);
}

bool PackageOrigin(const HostedWorldSession& world, const WorldPackageLoader& loader,
                   Value& content, std::string& error) {
    const auto* pkg=loader.FindPackage(world.package_id,world.package_content_id);
    if (!pkg || !pkg->lock_verified || pkg->content_digest!=world.package_content_id ||
        pkg->version_text.empty() || !world.dependency_lock ||
        !std::holds_alternative<Value::Object>(world.package_params.data))
        return Fail(error,"缺少此世界的精确包版本、实例参数或依赖锁");
    authoring_pipeline::PackageDraft draft{pkg,world.package_params,*world.dependency_lock};
    if (world.generic_shared && std::holds_alternative<Value::Object>(world.generic_shared->instance_parameters.data))
        draft.params=world.generic_shared->instance_parameters;
    content=Value(Value::Object{{"title",Value(world.title)},{"package_source",draft.Source()}});
    return true;
}

bool Validate(const HostedWorldSession& world, const WorldPackageLoader& loader, const Value& content,
              std::string& error) {
    if (!std::holds_alternative<Value::Object>(content.data) || Member(content,"instance_edits"))
        return Fail(error,"未找到可使用的开局定义");
    if (world.definition_session || !world.package_id.empty()) {
        package::CommonDraftRecord record;
        record.content.value=content;
        authoring_pipeline::PackageDraft draft;
        if (!draft.Read(record,loader,error)) return false;
        if (!world.dependency_lock || draft.dependency_lock!=*world.dependency_lock ||
            draft.definition->package_id!=world.package_id || draft.definition->content_digest!=world.package_content_id)
            return Fail(error,"当前安装的世界包版本或依赖与开局不一致");
        if (!Same(draft.params,world.package_params)) {
            // Old direct instances may have used the generator's resolved seed.
            Value direct;
            if (!PackageOrigin(world,loader,direct,error)) return false;
            const auto* source=Member(direct,"package_source");
            const auto* params=source ? Member(*source,"params") : nullptr;
            if (!params || !Same(draft.params,*params)) return Fail(error,"当前世界包参数与开局不一致");
        }
        return true;
    }
    if (Member(content,"package_source"))
        return Fail(error,"当前蓝图和开局的世界类型不一致");
    return authoring_pipeline::ReadBlueprint(world.template_id,content,world.domain!="scalar-authored",error).has_value();
}

template<class T>
Value Records(const std::vector<T>& source) {
    Value::Array rows;
    rows.reserve(source.size());
    for (const auto& item : source) rows.push_back(item.ToValue());
    return Value(std::move(rows));
}

Value Entities(const BlueprintDescriptor& blueprint) {
    Value::Array rows;
    for (const auto& entity : blueprint.entities) {
        Value::Object fields;
        for (const auto& spec : blueprint.fields) {
            const auto it=entity.fields.find(spec.field_id);
            if (it!=entity.fields.end()) fields.emplace_back(spec.name,authoring_pipeline::EditorValue(it->second));
        }
        rows.emplace_back(Value::Object{{"id",DecU64(entity.id.value)},{"name",Value(entity.name)},
            {"category",Value(entity.category)},{"grid_x",DecI64(entity.grid_x)},{"grid_y",DecI64(entity.grid_y)},
            {"fields",Value(std::move(fields))}});
    }
    return Value(std::move(rows));
}

Value BlueprintContent(const BlueprintDescriptor& bp) {
    Value::Array links;
    for (const auto& link : bp.relations) {
        Value::Object row{{"from_entity",DecU64(link.from.value)},{"to_entity",DecU64(link.to.value)},
            {"type_id",DecU64(link.type_id)},{"note",Value(link.note)}};
        link.term.Write(row);
        links.emplace_back(std::move(row));
    }
    Value::Object fields{{"title",Value(bp.title)},{"summary",Value(bp.summary)},
        {"domain",Value(bp.domain)},{"domain_label",Value(bp.domain_label)},
        {"categories",Records(bp.categories)},{"relation_types",Records(bp.relation_types)},
        {"fields",Records(bp.fields)},{"rules",Records(bp.rules)},{"entities",Entities(bp)},
        {"relations",Value(std::move(links))}};
    if (bp.native_extensions) bp.native_extensions->Write(fields);
    if (!bp.views.empty()) fields.emplace_back("views",Value(bp.views));
    if (std::holds_alternative<Value::Object>(bp.application.data)) fields.emplace_back("application",bp.application);
    if (bp.gameplay) fields.emplace_back("gameplay",bp.gameplay->source);
    if (bp.semantics) {
        fields.emplace_back("semantics",bp.semantics->source);
        fields.emplace_back("semantics_lock",bp.semantics->lock);
    }
    return Value(std::move(fields));
}

// Earlier studio interfaces registered schema and rules independently of the
// published seed. These declarations have no simulation state. Reuse them for
// the adopted opening, but take every initial entity value from the seed.
bool CurrentDefinition(const HostedWorldSession& world,Value& content,std::string& error) {
    if (world.definition_session || !world.package_id.empty()) return true;
    auto seed=authoring_pipeline::ReadBlueprint(world.template_id,content,world.domain!="scalar-authored",error);
    if (!seed) return false;
    bool changed=false;
    const auto merge=[&](const char* name,auto& rows,const auto& registered,auto id) {
        bool touched=false;
        std::set<typename std::decay_t<decltype(registered)>::key_type> present;
        for (auto& row:rows) {
            const auto key=id(row);
            present.insert(key);
            const auto found=registered.find(key);
            if (found!=registered.end() && !Same(row.ToValue(),found->second.ToValue())) {
                row=found->second;
                touched=true;
            }
        }
        for (const auto& [key,row]:registered) if (!present.contains(key)) {
            rows.push_back(row);
            touched=true;
        }
        if (touched) {
            Put(content,name,Records(rows));
            changed=true;
        }
        return touched;
    };
    merge("categories",seed->categories,world.categories,[](const auto& row){return row.id;});
    merge("relation_types",seed->relation_types,world.relation_types,[](const auto& row){return row.type_id;});
    if (merge("fields",seed->fields,world.field_defs,[](const auto& row){return row.field_id;}))
        Put(content,"entities",Entities(*seed));

    const auto rules=[](const auto& list) {
        Value::Array values;
        for (const auto& rule:list) if (rule.rule_id!=AuthorMutationRule) values.push_back(rule.ToValue());
        return Value(std::move(values));
    };
    auto registered=rules(world.rules);
    if (!Same(rules(seed->rules),registered)) {
        Put(content,"rules",std::move(registered));
        changed=true;
    }
    return !changed || authoring_pipeline::ReadBlueprint(world.template_id,content,
                                                       world.domain!="scalar-authored",error).has_value();
}

bool PatchField(Value& content, const BlueprintDescriptor& bp, const Value& edit, std::string& error) {
    u64 actor{},id{};
    const auto* value=Member(edit,"value");
    if (!value || !ReadU64Json(edit,"entity_id",actor) || !ReadU64Json(edit,"field_id",id))
        return Fail(error,"属性编辑缺少对象、属性或值");
    const auto entity=std::find_if(bp.entities.begin(),bp.entities.end(),[&](const auto& item){return item.id.value==actor;});
    const auto spec=std::find_if(bp.fields.begin(),bp.fields.end(),[&](const auto& item){return item.field_id==id;});
    if (entity==bp.entities.end() || spec==bp.fields.end())
        return Fail(error,"开局中没有对应的对象或属性");
    Value replacement=*value;
    if (spec->kind=="int") {
        i64 amount{};
        if (!ReadI64Json(edit,"value",amount)) return Fail(error,"开局属性需要整数");
        replacement=DecI64(amount);
    }
    if (!Field(content,"entities")) Put(content,"entities",Entities(bp));
    auto& rows=std::get<Value::Array>(Field(content,"entities")->data);
    auto& seed=rows.at(static_cast<std::size_t>(entity-bp.entities.begin()));
    auto* fields=Field(seed,"fields");
    if (!fields) fields=&Put(seed,"fields",Value(Value::Object{}));
    if (auto* entries=std::get_if<Value::Array>(&fields->data)) {
        for (auto& row : *entries) {
            u64 field{};
            if (ReadU64Json(row,"field_id",field) && field==id) {
                Put(row,"value",std::move(replacement));
                return true;
            }
        }
        entries->emplace_back(Value::Object{{"field_id",DecU64(id)},{"value",std::move(replacement)}});
        return true;
    }
    if (std::holds_alternative<Value::Object>(fields->data)) {
        const auto numeric=std::to_string(id);
        Put(*fields,Field(*fields,numeric) ? numeric : spec->name,std::move(replacement));
        return true;
    }
    return Fail(error,"开局属性的位置已变化");
}

bool PatchAmount(Value& content, const BlueprintDescriptor& bp, const Value& edit, std::string& error) {
    u64 rule_id{},index{};
    i64 amount{},prior{};
    if (!ReadU64Json(edit,"rule_id",rule_id) || !ReadU64Json(edit,"op_index",index) ||
        !ReadI64Json(edit,"amount",amount)) return Fail(error,"法则编辑缺少编号、操作序号或常量");
    const auto rule=std::find_if(bp.rules.begin(),bp.rules.end(),[&](const auto& r){return r.rule_id==rule_id;});
    if (rule==bp.rules.end() || rule_id==AuthorMutationRule || (rule->mode!="immediate" && !rule->Timed()) ||
        rule->engine_kind!="declarative" || index>=rule->ops.size()) return Fail(error,"开局中没有对应的即时法则");
    const auto i=static_cast<std::size_t>(index);
    const auto& op=rule->ops[i];
    if (!Integer(op.amount_expr,prior) ||
        (op.op!="set" && op.op!="add" && op.op!="when" && op.op!="cycle") ||
        (op.op=="cycle" && (op.threshold<=0 || amount%op.threshold==0)))
        return Fail(error,"这项操作不能改为指定的常量");
    if (!Field(content,"rules")) Put(content,"rules",Records(bp.rules));
    auto& rows=std::get<Value::Array>(Field(content,"rules")->data);
    auto& row=rows.at(static_cast<std::size_t>(rule-bp.rules.begin()));
    auto* ops=Field(row,"ops");
    if (!ops) return Fail(error,"开局法则缺少操作");
    Put(std::get<Value::Array>(ops->data).at(i),"amount_expr",Value(std::to_string(amount)));
    return true;
}

bool PatchPackage(Value& source, const Value& edit, std::string& error) {
    const auto extension=Text(source,"extension");
    if (!extension.empty()) {
        package::native::Dependencies binding;
        if (!package::native::Local()->Resolve(source,binding,error)) return false;
        const auto* editor=Editor(binding,extension);
        return editor?editor->patch(source,edit,error):Fail(error,"缺少作品编辑扩展 "+extension);
    }
    auto* opening=Field(source,"opening");
    if (Text(edit,"kind")=="objects") {
        if (!opening) opening=&Put(source,"opening",Value(Value::Object{}));
        auto* edits=Field(*opening,"objects");
        if (!edits) edits=&Put(*opening,"objects",Value(Value::Array{}));
        auto* rows=std::get_if<Value::Array>(&edits->data);
        if (!rows || rows->size()>=4096 || !Member(edit,"values") || !Member(edit,"links"))
            return Fail(error,"无法写入对象开局操作");
        rows->emplace_back(Value::Object{{"kind",Value("objects")},{"values",*Member(edit,"values")},
            {"links",*Member(edit,"links")}});
        return true;
    }
    return Fail(error,"未识别的开局编辑");
}

bool PackageProposal(const Value& content, const Value& source, Value& proposal, std::string& error) {
    const auto* params=Member(source,"params");
    const auto* opening=Member(source,"opening");
    const auto title=Text(content,"title"), id=Text(source,"package_id");
    if (!params || !std::holds_alternative<Value::Object>(params->data) || id.empty() || title.empty() ||
        (opening && !std::holds_alternative<Value::Object>(opening->data)))
        return Fail(error,"世界包缺少可编辑的标题、参数或开局");
    const auto extension=Text(source,"extension");
    package::native::Dependencies binding;
    if (!package::native::Local()->Resolve(source,binding,error)) return false;
    const auto* editor=Editor(binding,extension);
    if (!extension.empty() && !editor) return Fail(error,"缺少作品编辑扩展 "+extension);
    const auto base=editor?editor->defaults():Value(Value::Object{{"objects",Value(Value::Array{})}});
    Value projected=base;
    Put(projected,"kind",Value("package"));
    Put(projected,"package_id",Value(id));
    Put(projected,"title",Value(title));
    Put(projected,"params",*params);
    Put(projected,"summary",Value(title));
    if (opening) for (const auto& [key,value]:std::get<Value::Object>(opening->data)) {
        if (key=="intent") continue;
        if (key=="kind" || key=="package_id" || key=="params" || key=="title")
            return Fail(error,"开局字段与作品元数据冲突 "+key);
        Put(projected,key,value);
    }
    proposal=std::move(projected);
    return true;
}

bool AppendLaws(const HostRuleSpec& rule, Value::Array& laws, std::string& error) {
    const bool step=rule.IsAdvance();
    if (rule.engine_kind!="declarative" || (rule.mode!="immediate" && !rule.Timed()) || (rule.ops.empty() && !rule.calculation && rule.links.empty() && rule.population_changes.empty() && !rule.arguments.Writes() && !rule.arguments.communication && !rule.advance_time_delta && !rule.Timed() && !step))
        return Fail(error,"工作台无法无损表示法则「"+rule.title+"」");
    for (const auto& op:rule.ops) {
        const auto& name=step ? op.label : rule.title;
        if (name.empty()) return Fail(error,"自动法则缺少独立的名称");
        i64 entity=1,amount{};
        const bool variable=op.amount_expr=="$param";
        if (op.selector.starts_with("entity:")) {
            if (!Integer(std::string_view(op.selector).substr(7),entity))
                return Fail(error,"无法识别法则的固定作用对象");
        } else if (op.selector!="actor" && op.selector!="target")
            return Fail(error,"工作台无法保留法则「"+name+"」的作用范围");
        if (!op.literal && !variable && !Integer(op.amount_expr,amount))
            return Fail(error,"工作台无法保留法则「"+name+"」的数值表达式");
        Value::Object law{{"name",Value(name)},{"trigger",Value(step ? "step" : "action")},
            {"field",DecU64(op.field_id)},{"op",Value(op.op)},
            {"amount",op.literal ? *op.literal : DecI64(amount)}};
        if (!op.schedule.Default()) law.emplace_back("schedule",op.schedule.ToValue());
        if (op.op=="cycle") law.emplace_back("period",DecI64(op.threshold));
        if (op.op=="when") {
            law.emplace_back("source",DecU64(op.secondary_field_id));
            law.emplace_back("threshold",DecI64(op.threshold));
            law.emplace_back("otherwise",DecI64(op.false_val));
        }
        if (op.selector=="actor" || op.selector=="target") law.emplace_back("selector",Value(op.selector));
        else law.emplace_back("entity",DecI64(entity));
        if (variable) law.emplace_back("use_parameter",Value(true));
        laws.emplace_back(std::move(law));
    }
    return true;
}

bool BlueprintProposal(const Value& content, Value& proposal, std::string& error) {
    const auto parsed=authoring_pipeline::ReadBlueprint("opening",content,true,error);
    if (!parsed) return false;
    const auto& bp=*parsed;
    Value::Array fields,entities,links,laws;
    for (const auto& field : bp.fields) {
        if (field.field_id!=fields.size()+1)
            return Fail(error,"工作台提案仅支持从 1 连续编号的属性");
        Value::Object row{{"name",Value(field.name)},{"unit",Value(field.unit)}};
        if (field.kind!="int") row.emplace_back("kind",Value(field.kind));
        if (field.visibility!="public") row.emplace_back("visibility",Value(field.visibility));
        if (field.label!=field.name) row.emplace_back("label",Value(field.label));
        if (!field.semantic.empty()) row.emplace_back("semantic",Value(field.semantic));
        if (field.min_val) row.emplace_back("min_val",sub_detail::DecF64(*field.min_val));
        if (field.max_val) row.emplace_back("max_val",sub_detail::DecF64(*field.max_val));
        fields.emplace_back(std::move(row));
    }
    for (const auto& entity : bp.entities) {
        Value::Array values;
        for (const auto& field : bp.fields) {
            const auto found=entity.fields.find(field.field_id);
            if (found==entity.fields.end()) values.emplace_back();
            else values.push_back(authoring_pipeline::EditorValue(found->second));
        }
        Value::Object row{{"name",Value(entity.name)},{"values",Value(std::move(values))}};
        if (entity.category!="entity") row.emplace_back("category",Value(entity.category));
        entities.emplace_back(std::move(row));
    }
    for (const auto& link : bp.relations) {
        Value::Object row{{"from",DecU64(link.from.value)},{"to",DecU64(link.to.value)},{"label",Value(link.note)}};
        link.term.Write(row);
        links.emplace_back(std::move(row));
    }
    for (const auto& rule : bp.rules) if (!AppendLaws(rule,laws,error)) return false;
    Value::Object result{{"kind",Value("blueprint")},{"title",Value(bp.title)},{"summary",Value(bp.summary)},
        {"fields",Value(std::move(fields))},{"entities",Value(std::move(entities))},
        {"links",Value(std::move(links))},{"laws",Value(std::move(laws))}};
    for (const auto& type:bp.relation_types) if (type.type_id==1 && !type.attributes.empty())
        result.emplace_back("relation_fields",RelationField::Write(type.attributes));
    if (bp.native_extensions) result.emplace_back("native_extensions",bp.native_extensions->declared);
    if (!bp.views.empty()) result.emplace_back("views",Value(bp.views));
    if (std::holds_alternative<Value::Object>(bp.application.data)) result.emplace_back("application",bp.application);
    if (bp.gameplay) result.emplace_back("gameplay",bp.gameplay->source);
    if (bp.semantics) result.emplace_back("semantics",bp.semantics->source);
    Value::Array actions;
    for (const auto& rule:bp.rules) {
        const bool step=rule.IsAdvance();
        Value::Object action;
        auto& target=step ? result : action;
        if (rule.calculation) target.emplace_back("computation",rule.calculation->graph);
        if (!rule.population_changes.empty()) target.emplace_back("population",population::Source(rule.population_changes));
        if (!rule.links.empty()) {
            Value::Array changes;
            for (const auto& edge:rule.links) changes.push_back(edge.source);
            target.emplace_back(step ? "step_links" : "links",Value(std::move(changes)));
        }
        if (step) {
            Value::Object clock{{"rule_id",DecU64(rule.rule_id)},{"name",Value(rule.name)},
                {"title",Value(rule.title)},{"delta",DecI64(rule.advance_time_delta)}};
            if (rule.interval_ms) clock.emplace_back("interval_ms",DecU64(rule.interval_ms));
            if (rule.timeline) clock.emplace_back("domains",rule.timeline->Definition());
            result.emplace_back("clock",Value(std::move(clock)));
        }
        if (!step && !rule.arguments.Empty()) action.emplace_back("arguments",rule.arguments.definition);
        if (!step && rule.arguments.communication) action.emplace_back("communication",rule.arguments.communication->source);
        if (!step && rule.advance_time_delta) action.emplace_back("elapsed",DecI64(rule.advance_time_delta));
        if (!step && rule.Timed()) {
            action.emplace_back("duration",DecI64(rule.duration));
            action.emplace_back("cancellable",Value(rule.cancellable));
            if (rule.cost_field_id) {
                i64 amount{};
                if (!Integer(rule.cost_expr,amount) || amount<1) return Fail(error,"持续行动预约需要正整数");
                Value::Object cost{{"field",DecU64(rule.cost_field_id)},{"amount",DecI64(amount)}};
                if (rule.spent_at_start) cost.emplace_back("spent",DecI64(rule.spent_at_start));
                action.emplace_back("reserve",Value(std::move(cost)));
            }
        }
        if (!step) {
            action.emplace_back("rule_id",DecU64(rule.rule_id));
            action.emplace_back("name",Value(rule.title));
            actions.emplace_back(std::move(action));
        }
    }
    if (!actions.empty()) result.emplace_back("actions",Value(std::move(actions)));

    // Recompile the candidate before offering an editable copy. This catches
    // changes to IDs, layout, visibility, grouped actions and field constraints.
    Value candidate(std::move(result)),rebuilt;
    if (!authoring_blueprint::Compile(candidate,rebuilt,error)) return false;
    if (!Same(BlueprintContent(bp),rebuilt))
        return Fail(error,"这份蓝图的对象布局、属性或法则无法无损转换为可编辑提案");
    proposal=std::move(candidate);
    return true;
}

} // namespace

bool ResolveOriginal(const HostedWorldSession& world, const AuthoringWorkbenchService& workbench,
                     const WorldPackageLoader& loader, Value& content, std::string& error) {
    error.clear();
    Value source;
    if (world.workbench_release_ref) {
        const auto pinned=Published(workbench,*world.workbench_release_ref);
        if (!pinned) return Fail(error,"找不到原发行版绑定的草稿修订，无法恢复开局");
        if (!pinned->dependencies.empty()) return Fail(error,"原发行版含有无法独立还原的蓝图依赖");
        source=pinned->content.value;
    } else if (!world.package_id.empty() || world.definition_session) {
        if (!PackageOrigin(world,loader,source,error)) return false;
    } else return Fail(error,"没有保存此实例的原始开局或发行版，无法从游玩进度还原开局");
    if (!Validate(world,loader,source,error)) return false;
    content=std::move(source);
    return true;
}

bool ResolveWorld(const HostedWorldSession& world, const AuthoringWorkbenchService& workbench,
                  const WorldPackageLoader& loader, Value& content, std::string& error) {
    error.clear();
    const auto incomplete=[&] {
        return Fail(error,"旧实例未完整记录已确认的开局编辑。可以选择原始开局，后续编辑和游玩进度不会带入");
    };
    if (!std::holds_alternative<std::monostate>(world.authored_opening.data)) {
        if (Member(world.authored_opening,"opening_unavailable")) return incomplete();
        if (!Validate(world,loader,world.authored_opening,error)) return false;
        content=world.authored_opening;
        if (!world.title.empty()) Put(content,"title",Value(world.title));
        return CurrentDefinition(world,content,error);
    }
    // A historical closed trial does not distinguish adoption from discard.
    // Its contents cannot prove which edits belong to the opening.
    const CommonResourceRef ref{workbench.Authority(),"world_draft",
        "instance-edits-"+std::to_string(world.numeric_world_id)+"-"+std::to_string(world.numeric_branch_id)};
    if (const auto stored=workbench.GetStoredDraft(ref)) {
        const auto* record=Member(stored->content.value,"instance_edits");
        bool original{};
        if (!record || !common_detail::ReadBool(*record,"original_opening",original) || !original)
            return incomplete();
    }
    if (!world.parent_branch.empty()) return incomplete();
    if (!ResolveOriginal(world,workbench,loader,content,error)) return false;
    if (!world.title.empty()) Put(content,"title",Value(world.title));
    return CurrentDefinition(world,content,error);
}

bool ApplyEdits(Value& content, const Value::Array& edits, std::string& error) {
    error.clear();
    if (edits.empty()) return true;
    if (!std::holds_alternative<Value::Object>(content.data) || Member(content,"instance_edits") ||
        Member(content,"opening_unavailable")) return Fail(error,"缺少可应用编辑的开局定义");
    Value next=content;
    const auto last=std::find_if(edits.rbegin(),edits.rend(),[](const Value& edit) {
        return Text(edit,"kind")=="definition";
    });
    if (last!=edits.rend()) {
        if (Member(content,"package_source") || !authoring::CompileDefinition(*last,next,error)) return false;
        if (const auto* intent=Member(content,"intent")) Put(next,"intent",*intent);
        if (last.base()!=edits.end() && !ApplyEdits(next,Value::Array(last.base(),edits.end()),error)) return false;
        content=std::move(next);
        return true;
    }
    if (auto* source=Field(next,"package_source")) {
        if (!std::holds_alternative<Value::Object>(source->data)) return Fail(error,"世界包来源无效");
        for (const auto& edit : edits) if (!PatchPackage(*source,edit,error)) return false;
    } else {
        const auto blueprint=authoring_pipeline::ReadBlueprint("opening",next,true,error);
        if (!blueprint) return false;
        const package::native::Scope native_scope(blueprint->native_extensions);
        for (const auto& edit : edits) {
            const auto kind=Text(edit,"kind");
            if (kind=="field") {
                if (Text(edit,"scope")=="instance") continue;
                if (!PatchField(next,*blueprint,edit,error)) return false;
            } else if (kind=="rule_amount") {
                if (!PatchAmount(next,*blueprint,edit,error)) return false;
            } else if (kind=="computation" || kind=="clock") {
                const auto* value=Member(edit,"value");
                auto* rules=Field(next,"rules");
                if (!value || !rules) return Fail(error,"开局缺少法则或明确编辑");
                auto& rows=std::get<Value::Array>(rules->data);
                const auto it=std::find_if(rows.begin(),rows.end(),[](const auto& row) {
                    return Text(row,"activation")=="advance";
                });
                HostRuleSpec rule=HostRuleSpec::Advance(HostRuleSpec::Allocate(blueprint->rules),"advance","推进一步");
                if (it!=rows.end() && !HostRuleSpec::FromValue(*it,rule))
                    return Fail(error,"开局的推进法则不可读");
                if (kind=="clock" ? !rule.SetInterval(*value,error) : !rule.BindComputation(*value,error)) return false;
                if (it==rows.end()) rows.insert(rows.begin(),rule.ToValue());
                else *it=rule.ToValue();
            } else return Fail(error,"蓝图开局仅接受明确的属性、法则、时钟和模型编辑");
        }
        if (!authoring_pipeline::ReadBlueprint("opening",next,true,error)) return false;
    }
    content=std::move(next);
    return true;
}

bool ToProposal(const Value& content, Value& proposal, std::string& error) {
    error.clear();
    const auto* entries=std::get_if<Value::Object>(&content.data);
    if (!entries || Member(content,"instance_edits") || Member(content,"opening_unavailable"))
        return Fail(error,"没有完整的作者开局可供编辑");
    const auto* source=Member(content,"package_source");
    for (const auto& [key,value] : *entries) {
        if (key=="title" || key=="source_world_key" || key=="intent") continue;
        if ((key=="definitions" || key=="entities") && value==Value(Value::Array{})) continue;
        if (source ? key=="package_source" :
            (key=="domain" || key=="domain_label" || key=="summary" ||
             key=="categories" || key=="relation_types" || key=="entities" || key=="fields" ||
             key=="rules" || key=="relations" || key=="gameplay" || key=="application" || key=="views" || key=="native_extensions" || key=="native_lock" || key=="semantics" || key=="semantics_lock")) continue;
        return Fail(error,"工作台提案无法无损保留字段 "+key);
    }
    return source ? PackageProposal(content,*source,proposal,error) : BlueprintProposal(content,proposal,error);
}

} // namespace worldloom::apps::authoring_source
