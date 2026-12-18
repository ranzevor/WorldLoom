#pragma once

#include "authoring_schema.hpp"
#include "../worldloom-runtime/world_session.hpp"
#include "authoring_source.hpp"
#include "authoring_plan.hpp"
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <iterator>
#include <map>
#include <set>

namespace worldloom::apps::authoring {

class GraphicLibrary {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    using Slots=std::map<std::string,Value>;
    using Names=std::set<std::string>;
    using Index=std::size_t;

    static std::string Name(const Value& item,std::string_view key) {
        std::string text;
        (void)core::common_detail::ReadString(item,key,text);
        return text;
    }
    static const Array& Rows(const Value& item,std::string_view name) {
        static const Array empty;
        const auto* raw=core::Member(item,name);
        const auto* rows=raw?std::get_if<Array>(&raw->data):nullptr;
        return rows?*rows:empty;
    }
    static bool Field(const Value& id,Index& n) {
        const auto* text=std::get_if<std::string>(&id.data);
        const auto* number=std::get_if<core::Decimal>(&id.data);
        if (!number && !text) return false;
        core::u64 value{};
        if (!core::ParseJsonInteger(text?*text:number->text,value) || !value || value>128) return false;
        n=static_cast<Index>(value);
        return true;
    }
    static Value FieldNumber(Index n) {return sub_detail::DecU64(n);}
    static Value Terms(const Names& names) {
        Array items;
        for (const auto& name:names) items.emplace_back(name);
        return Value(std::move(items));
    }
    static bool Visit(Value& item,const auto& bind) {
        if (auto* nodes=std::get_if<Array>(&item.data)) {
            for (auto& node:*nodes) if (!Visit(node,bind)) return false;
        } else if (auto* fields=std::get_if<Object>(&item.data)) {
            for (auto& [key,part]:*fields) {
                if (key=="field" || key=="reading" || key=="relation" || key=="category") {
                    if (!bind(key,part)) return false;
                } else if (!Visit(part,bind)) return false;
            }
        }
        return true;
    }
    static std::string Kind(const Value& row) {
        auto result=Name(row,"kind");
        return result.empty()?"int":result;
    }

public:
    static Array FromDrafts(const Value& state) {
        Array library;
        Names seen;
        for (const auto& record:Rows(state,"drafts")) {
            const auto* draft=core::Member(record,"draft");
            const auto* content=core::Member(record,"content");
            const auto* world=content?core::Member(*content,"value"):nullptr;
            if (!world || !draft || !core::Member(*world,"views") || core::Member(*world,"instance_edits")) continue;
            Value proposal;
            std::string issue;
            if (!authoring_source::ToProposal(*world,proposal,issue)) continue;
            const auto& fields=Rows(proposal,"fields");
            for (const auto& view:Rows(proposal,"views")) for (const auto& panel:Rows(view,"panels")) {
                const auto* source=core::Member(panel,"graphics");
                if (Name(panel,"type")!="marks" || !source) continue;
                auto drawing=*source;
                Names categories,relations;
                std::set<Index> used;
                if (!Visit(drawing,[&](const auto& name,const Value& ref) {
                    if (name=="relation" || name=="category") {
                        const auto* value=std::get_if<std::string>(&ref.data);
                        if (!value) return false;
                        (name=="relation"?relations:categories).insert(*value);
                        return true;
                    }
                    Index n{};
                    if (!Field(ref,n) || n>fields.size()) return false;
                    used.insert(n);
                    return true;
                })) continue;
                Array inputs;
                for (const auto n:used) {
                    const auto& field=fields[n-1];
                    inputs.emplace_back(Object{{"id",FieldNumber(n)},{"name",Value(Name(field,"name"))},
                        {"kind",Value(Kind(field))},{"unit",Value(Name(field,"unit"))},{"semantic",Value(Name(field,"semantic"))}});
                }
                Value artifact(Object{{"graphics",std::move(drawing)},{"fields",Value(std::move(inputs))},
                    {"categories",Terms(categories)},{"relations",Terms(relations)}});
                const auto bytes=authoring_schema::Json(artifact);
                if (bytes.empty()) continue;
                const auto id=core::Sha256::HashPrefixedHex(bytes);
                if (!seen.insert(id).second) continue;
                auto& row=std::get<Object>(artifact.data);
                std::string title=Name(panel,"title");
                if (title.empty()) title=Name(view,"title");
                row.emplace_back("title",Value(title));
                row.emplace_back("project",Value(Name(proposal,"title")));
                row.emplace_back("draft",*draft);
                row.emplace_back("content_id",Value(id));
                library.push_back(std::move(artifact));
            }
        }
        return library;
    }

    static bool Resolve(const Value& binding,const Value& target,const Array& library,
                        Value& drawing,Value& sources,std::string& error) {
        const auto fail=[&](std::string reason){error=std::move(reason);return false;};
        const auto content=Name(binding,"content_id");
        const auto asset=std::find_if(library.begin(),library.end(),[&](const auto& item){return Name(item,"content_id")==content;});
        if (asset==library.end()) return fail("指定的自绘场景修订不可用，请重新选择");
        drawing=*core::Member(*asset,"graphics");
        const auto& fields=Rows(target,"fields");
        const auto* mapped=core::Member(binding,"fields");
        const auto* categories=core::Member(binding,"categories");
        const auto* relations=core::Member(binding,"relations");
        const auto dictionary=[](const Value* value){return !value || std::holds_alternative<Object>(value->data);};
        if (!dictionary(mapped) || !dictionary(categories) || !dictionary(relations)) return fail("请按原编号或名称提供映射");
        Slots joins;
        Object pins;
        for (const auto& input:Rows(*asset,"fields")) {
            Index index{};
            if (!Field(*core::Member(input,"id"),index)) return fail("场景属性编号无效");
            const auto key=std::to_string(index);
            const auto name=Name(input,"name"),unit=Name(input,"unit"),meaning=Name(input,"semantic");
            const auto* chosen=mapped?core::Member(*mapped,key):nullptr;
            Index selected{};
            if (chosen && !Field(*chosen,selected)) return fail("请按原编号为「"+name+"」指定目标属性号");
            Index found{};
            for (Index n=1;n<=fields.size();++n) {
                const auto& field=fields[n-1];
                if (Name(field,"visibility")=="author_only" || Kind(field)!=Kind(input) || Name(field,"unit")!=unit) continue;
                if (chosen ? selected!=n : (!meaning.empty()?Name(field,"semantic")!=meaning:Name(field,"name")!=name)) continue;
                if (found) return fail("多项属性都可以接入「"+name+"」，请指定目标属性号");
                found=n;
            }
            if (!found) return fail("请为「"+name+"」选择类型与单位一致的可见属性");
            joins.emplace(key,FieldNumber(found));
            pins.emplace_back(key,FieldNumber(found));
        }
        sources=Value(std::move(pins));
        Names category_names,relation_names;
        if (!Visit(drawing,[&](const auto& key,Value& ref) {
            if (key=="category" || key=="relation") {
                auto& text=std::get<std::string>(ref.data);
                (key=="category"?category_names:relation_names).insert(text);
                const auto* names=key=="category"?categories:relations;
                const auto* replacement=names?core::Member(*names,text):nullptr;
                if (!replacement) return true;
                const auto* next=std::get_if<std::string>(&replacement->data);
                if (!next || next->find_first_not_of(" \r\n\t")==std::string::npos) return false;
                text=*next;
                return true;
            }
            Index n{};
            if (!Field(ref,n)) return false;
            const auto target_id=joins.find(std::to_string(n));
            if (target_id==joins.end()) return false;
            ref=target_id->second;
            return true;
        })) return fail("场景中的属性、分类或关系没有可用的映射");
        const auto subset=[](const Value* dict,const auto& allowed) {
            if (dict) for (const auto& entry:std::get<Object>(dict->data)) if (!allowed.contains(entry.first)) return false;
            return true;
        };
        return (subset(mapped,joins) && subset(categories,category_names) && subset(relations,relation_names)) ||
            fail("映射包含当前场景未使用的端口");
    }

    static bool Assemble(const Value& binding,ComputationPlan& plan,const Array& library,std::string& error) {
        Value drawing,sources;
        if (!Resolve(binding,plan.proposal,library,drawing,sources,error)) return false;
        const auto board=Name(binding,"board");
        auto* definition=std::get_if<Object>(&plan.proposal.data);
        if (!definition || board.empty() || Name(plan.proposal,"kind")!="blueprint") {
            error="自绘面板需要指定世界视图标识";
            return false;
        }
        if (!core::Member(plan.proposal,"views")) definition->emplace_back("views",Value(Array{}));
        for (auto& [key,record]:*definition) if (key=="views") {
            auto* boards=std::get_if<Array>(&record.data);
            if (!boards) break;
            auto item=std::find_if(boards->begin(),boards->end(),[&](const auto& view){return Name(view,"id")==board;});
            if (item==boards->end()) {
                const auto title=Name(binding,"board_title");
                if (title.empty()) {error="创建新视图时请给出 board_title";return false;}
                boards->emplace_back(Object{{"id",Value(board)},{"title",Value(title)},{"panels",Value(Array{})}});
                item=std::prev(boards->end());
            }
            auto* props=std::get_if<Object>(&item->data);
            if (!props) break;
            for (auto& [k,list]:*props) if (k=="panels") {
                auto* panels=std::get_if<Array>(&list.data);
                if (!panels) break;
                Object panel{{"type",Value("marks")},{"graphics",std::move(drawing)}};
                if (const auto* title=core::Member(binding,"title")) panel.emplace_back("title",*title);
                panels->emplace_back(std::move(panel));
                plan.operations.emplace_back(Object{{"kind",Value("visual")},{"summary",Value("自绘场景接入「"+Name(*item,"title")+"」")},
                    {"details",Value(Object{{"binding",binding},{"fields",std::move(sources)}})}});
                return true;
            }
        }
        error="视图不是可编辑的面板列表";
        return false;
    }
};

} // namespace worldloom::apps::authoring
