#pragma once

#include "authoring_schema.hpp"
#include "../worldloom-runtime/world_session.hpp"

#include <worldloom/core/service_operations.hpp>
#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <string>
#include <utility>

namespace worldloom::apps::authoring {

// Addresses refer to the authored opening, never to the state reached in a trial.
// Values remain in the returned proposal so a large model is only transported once.
class DefinitionDelta {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    Array changes_,path_;
    const Value* origin_{};
    static constexpr std::size_t limit=1024;

    static Value Position(std::size_t i) {return sub_detail::DecU64(i+1);}

    static std::string Name(const Value& row) {
        for (const auto* key:{"name","title","id","label","field","kind"}) {
            const auto key_text=authoring_schema::Str(row,key);
            if (!key_text.empty() && core::ValidUtf8(key_text,128)) return key_text;
        }
        return {};
    }

    static bool Atomic(const Array& path) {
        if (path.empty()) return false;
        const auto* name=std::get_if<std::string>(&path.back().data);
        if (!name) return false;
        return *name=="inputs" || *name=="tests" || *name=="coefficients" || *name=="nodes" ||
            *name=="points" || *name=="expected" || *name=="dependencies" || *name=="channels" ||
            *name=="seats" || *name=="path" || *name=="entities" || *name=="fields" || *name=="laws";
    }

    static bool Aligned(const Array& before,const Array& after) {
        for (std::size_t i=0;i<(std::min)(before.size(),after.size());++i) {
            const auto& left=before[i];
            const auto& right=after[i];
            const auto id=authoring_schema::Str(left,"id");
            if (!id.empty() && id!=authoring_schema::Str(right,"id")) return false;
            if (before.size()!=after.size() && Name(left)!=Name(right)) return false;
        }
        return true;
    }

    void Record(const char* kind,const Value* prior,const std::string& caption,bool append=false) {
        Object item{{"op",Value(kind)},{"path",Value(path_)}};
        if (origin_) {
            if (prior) item.emplace_back("expected",Value(Stamp(*prior)));
            std::string anchor;
            (void)Navigate(*origin_,path_,&anchor);
            if (!anchor.empty()) item.emplace_back("anchor",Value(anchor));
            changes_.emplace_back(std::move(item));
            return;
        }
        if (!caption.empty()) item.emplace_back("title",Value(caption));
        if (append) {
            item.emplace_back("source_path",Value(path_));
            auto& patch=std::get<Array>(item[1].second.data);
            patch.pop_back();
        }
        if (prior) {
            if (const auto* array=std::get_if<Array>(&prior->data)) item.emplace_back("previous_size",sub_detail::DecU64(array->size()));
            else if (const auto* object=std::get_if<Object>(&prior->data)) item.emplace_back("previous_size",sub_detail::DecU64(object->size()));
            else if (const auto* text=std::get_if<std::string>(&prior->data);text && text->size()>512)
                item.emplace_back("previous_bytes",sub_detail::DecU64(text->size()));
            else item.emplace_back("previous",*prior);
        } else item.emplace_back("created",Value(true));
        changes_.emplace_back(std::move(item));
    }

    void Walk(const Value* before,const Value* after,const std::string& parent) {
        if (before && after && *before==*after) return;
        const auto caption=Name(after?*after:*before);
        const auto& title=caption.empty()?parent:caption;
        if (!after) {Record("remove",before,title);return;}
        if (!before || path_.size()>=24) {Record("set",before,title);return;}
        const auto start=changes_.size();
        if (const auto* old_fields=std::get_if<Object>(&before->data);old_fields && std::holds_alternative<Object>(after->data)) {
            const auto& fields=std::get<Object>(after->data);
            std::map<std::string,std::pair<const Value*,const Value*>> parts;
            for (const auto& [key,item]:*old_fields) parts[key].first=&item;
            for (const auto& [key,item]:fields) parts[key].second=&item;
            for (const auto& [key,pair]:parts) {
                path_.emplace_back(key);
                Walk(pair.first,pair.second,title);
                path_.pop_back();
                if (!path_.empty() && changes_.size()>limit) break;
            }
        } else if (const auto* left=std::get_if<Array>(&before->data);left && std::holds_alternative<Array>(after->data)) {
            const auto& right=std::get<Array>(after->data);
            if ((left->size()!=right.size() && (origin_ || Atomic(path_))) || !Aligned(*left,right)) {
                Record("set",before,title);
                return;
            }
            for (std::size_t i=0;i<right.size() && changes_.size()<=limit;++i) {
                path_.push_back(Position(i));
                if (i<left->size()) Walk(&(*left)[i],&right[i],title);
                else Record("append",nullptr,Name(right[i]),true);
                path_.pop_back();
            }
            for (std::size_t n=left->size();n>right.size() && changes_.size()<=limit;--n) {
                path_.push_back(Position(n-1));
                Walk(&(*left)[n-1],nullptr,title);
                path_.pop_back();
            }
        } else Record("set",before,title);
        if (!path_.empty() && changes_.size()>limit) {
            changes_.resize(start);
            Record("set",before,title);
        }
    }

    static std::string Stamp(const Value& value) {
        std::string digest;
        if (core::CanonicalJsonSha256Hex(value,digest,nullptr,runtime_detail::HostJsonLimits())!=core::JsonError::NONE)
            return {};
        return digest;
    }

    static std::string Layout(const Value& proposal) {
        using authoring_schema::OpeningSubject;
        using authoring_schema::Str;
        Array order;
        for (const auto* key:{"kind","package_id","version","content_id"}) order.emplace_back(Str(proposal,key));
        for (const auto* section:{"fields","entities","relation_fields"}) {
            Array names;
            for (const auto& row:OpeningSubject::Members(proposal,section))
                names.emplace_back(Array{Value(Str(row,"name")),Value(Str(row,"kind"))});
            order.emplace_back(std::move(names));
        }
        Array members;
        for (const auto& change:OpeningSubject::Members(proposal,"population"))
            for (const auto& entry:OpeningSubject::Members(change,"roster"))
                if (const auto* id=core::Member(entry,"id")) members.emplace_back(Array{*id,Value(Str(entry,"name"))});
        order.emplace_back(std::move(members));
        std::set<std::string> seen;
        for (const auto* section:{"laws","actions"})
            for (const auto& row:OpeningSubject::Members(proposal,section)) {
                if (section==std::string_view("laws") && Str(row,"trigger")!="action") continue;
                auto name=Str(row,"name");
                if (seen.insert(name).second) order.emplace_back(std::move(name));
            }
        return Stamp(Value(std::move(order)));
    }

    static const Value* Navigate(const Value& root,const Array& path,std::string* anchor=nullptr) {
        const auto* item=&root;
        Array trail;
        for (const auto& step:path) {
            if (!item) return nullptr;
            if (const auto* key=std::get_if<std::string>(&step.data)) item=core::Member(*item,*key);
            else {
                const auto* list=std::get_if<Array>(&item->data);
                const auto* n=std::get_if<core::Decimal>(&step.data);
                core::u64 pos{};
                if (!list || !n || !core::ParseJsonInteger(n->text,pos) || !pos || pos>list->size()) return nullptr;
                item=&(*list)[static_cast<std::size_t>(pos-1)];
                if (!anchor) continue;
                Object identity;
                for (const auto* field:{"id","name","rule_id","actor_id","trigger","entity","field","from","to","label"}) {
                    const auto* v=core::Member(*item,field);
                    if (v && (std::holds_alternative<core::Decimal>(v->data) || std::holds_alternative<std::string>(v->data)))
                        identity.emplace_back(field,*v);
                }
                if (identity.empty()) identity.emplace_back("length",sub_detail::DecU64(list->size()));
                trail.emplace_back(std::move(identity));
            }
        }
        if (anchor && !trail.empty()) *anchor=Stamp(Value(std::move(trail)));
        return item;
    }

    static bool Replace(Value& proposal,const Array& path,const Value* next) {
        Value* item=&proposal;
        for (std::size_t i=0;i<path.size();++i) {
            const bool last=i+1==path.size();
            if (const auto* key=std::get_if<std::string>(&path[i].data)) {
                auto* fields=std::get_if<Object>(&item->data);
                if (!fields) return false;
                auto it=std::find_if(fields->begin(),fields->end(),[&](const auto& field){return field.first==*key;});
                if (last) {
                    if (!next) {
                        if (it!=fields->end()) fields->erase(it);
                    } else if (it==fields->end()) fields->emplace_back(*key,*next);
                    else it->second=*next;
                    return true;
                }
                if (it==fields->end()) return false;
                item=&it->second;
            } else {
                auto* list=std::get_if<Array>(&item->data);
                const auto* n=std::get_if<core::Decimal>(&path[i].data);
                core::u64 pos{};
                if (!list || !n || !core::ParseJsonInteger(n->text,pos) || !pos || pos>list->size()) return false;
                item=&(*list)[static_cast<std::size_t>(pos-1)];
                if (last) {
                    if (!next) return false;
                    *item=*next;
                    return true;
                }
            }
        }
        return false;
    }

    static void Explain(Object& conflict,const char* key,const Value* value) {
        if (!value) return;
        const auto encoded=authoring_schema::Json(*value);
        if (!encoded.empty() && encoded.size()<=2048) conflict.emplace_back(key,*value);
        else {
            Object info{{"name",Value(Name(*value))},{"bytes",sub_detail::DecU64(encoded.size())}};
            if (const auto* list=std::get_if<Array>(&value->data)) info.emplace_back("size",sub_detail::DecU64(list->size()));
            conflict.emplace_back(std::string(key)+"_detail",Value(std::move(info)));
        }
    }

public:
    static Value Preconditions(const Value& before,const Value& offered) {
        DefinitionDelta delta;
        delta.origin_=&before;
        delta.Walk(&before,&offered,{});
        if (delta.changes_.size()>limit) {
            delta.changes_.clear();
            for (const auto& [name,field]:std::get<Object>(before.data)) {
                const auto* current=core::Member(offered,name);
                if (current && *current==field) continue;
                delta.path_={Value(name)};
                delta.Record(current?"set":"remove",&field,{});
            }
            for (const auto& [name,_]:std::get<Object>(offered.data)) if (!core::Member(before,name)) {
                delta.path_={Value(name)};
                delta.Record("set",nullptr,{});
            }
        }
        return Value(Object{{"layout",Value(Layout(before))},{"edits",Value(std::move(delta.changes_))}});
    }

    static bool Reconcile(const Value& terms,const Value& current,const Value& offered,
                          const Value* decisions,Value& proposal,Array& conflicts,
                          core::u64& retained,std::string& error) {
        using authoring_schema::Str;
        const auto* changes=core::Member(terms,"edits");
        const auto* list=changes?std::get_if<Array>(&changes->data):nullptr;
        const auto fail=[&](std::string text){error=std::move(text);return false;};
        if (!list || Str(terms,"layout").empty() || !std::holds_alternative<Object>(current.data))
            return fail("提议缺少对应的编辑条件，请依据当前作品重新规划");
        const auto current_layout=Layout(current),offered_layout=Layout(offered);
        if (current_layout.empty() || offered_layout.empty()) return fail("无法定位当前作品的对象与行动");
        const bool changed=current_layout!=Str(terms,"layout") && current_layout!=offered_layout;
        std::map<core::u64,bool> choices;
        if (decisions) {
            const auto* rows=std::get_if<Array>(&decisions->data);
            if (!rows || rows->size()>list->size()) return fail("请按改动序号选择当前值或提议值");
            for (const auto& row:*rows) {
                core::u64 index{};
                const auto choice=Str(row,"choice");
                if (!sub_detail::ReadU64Json(row,"index",index) || !index || index>list->size() ||
                    (choice!="current" && choice!="offer") || !choices.emplace(index,choice=="offer").second)
                    return fail("同一改动只能选择一次，且必须对应提议中的序号");
            }
        }
        proposal=current;
        core::u64 index{};
        retained=0;
        for (const auto& entry:*list) {
            ++index;
            const auto& path=authoring_schema::OpeningSubject::Members(entry,"path");
            if (path.empty()) return fail("提议改动缺少位置");
            std::string current_anchor;
            const auto* now=Navigate(current,path,&current_anchor);
            const auto* then=Str(entry,"op")=="remove"?nullptr:Navigate(offered,path);
            if (!then && Str(entry,"op")!="remove") return fail("提议无法定位目标内容");
            if ((!now && !then) || (now && then && *now==*then)) continue;
            const bool structural=changed && path.front()!=Value("title") && path.front()!=Value("summary");
            const bool moved=Str(entry,"anchor")!=current_anchor;
            const auto* parent=path.size()>1?Navigate(current,Array(path.begin(),path.end()-1)):&current;
            const bool absent=!parent || !(std::holds_alternative<Object>(parent->data) || std::holds_alternative<Array>(parent->data));
            const bool available=!moved && !structural && !absent;
            const auto expected=Str(entry,"expected");
            if (available && (now?(!expected.empty() && Stamp(*now)==expected):!core::Member(entry,"expected"))) {
                if (!Replace(proposal,path,then)) return fail("当前结构无法定位提议中的改动");
                continue;
            }
            const auto choice=choices.find(index);
            if (choice==choices.end()) {
                Object conflict{{"index",sub_detail::DecU64(index)},{"path",Value(path)},
                    {"op",Value(Str(entry,"op"))},{"available",Value(available)},
                    {"reason",Value(structural?"对象、属性或行动的排列已改变":moved?"列表中的对象已更换":
                        absent?"上级设置已删除":"双方修改了同一处设置")}};
                Explain(conflict,"current",now);
                Explain(conflict,"offer",then);
                conflicts.emplace_back(std::move(conflict));
            } else {
                if (choice->second) {
                    if (!available || !Replace(proposal,path,then))
                        return fail("无法把原提议写入已移除或更换的对象，请重新规划");
                } else ++retained;
                choices.erase(choice);
            }
        }
        if (!choices.empty()) return fail("作品或冲突项已经改变，请重新读取提议");
        if (conflicts.empty()) {
            const auto layout=Layout(proposal);
            if (layout!=current_layout && layout!=offered_layout) return fail("请一起处理相互引用的对象、属性和行动");
        }
        return true;
    }

    static Value Describe(const Value& before,const Value& after) {
        DefinitionDelta delta;
        delta.Walk(&before,&after,{});
        if (delta.changes_.size()>limit) {
            delta.changes_.clear();
            std::map<std::string,std::pair<const Value*,const Value*>> sections;
            for (const auto& [key,item]:std::get<Object>(before.data)) sections[key].first=&item;
            for (const auto& [key,item]:std::get<Object>(after.data)) sections[key].second=&item;
            for (const auto& [key,pair]:sections) {
                if (pair.first && pair.second && *pair.first==*pair.second) continue;
                delta.path_={Value(key)};
                delta.Record(pair.second?"set":"remove",pair.first,{});
            }
        }
        return Value(std::move(delta.changes_));
    }
};

} // namespace worldloom::apps::authoring
