#include "blueprint_play.hpp"
#include <worldloom/core/json_schema.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace worldloom::apps::blueprint_play {
namespace {
using namespace core;
using Obj=Value::Object;
using Arr=Value::Array;
using sub_detail::DecI64;

Value Record(Obj fields,std::initializer_list<const char*> keys={}) {
    Arr required;
    for (const auto* key:keys) required.emplace_back(key);
    return Value(Obj{{"type",Value("object")},{"properties",Value(std::move(fields))},
        {"required",Value(std::move(required))},{"additionalProperties",Value(false)}});
}
Value Dict(Value field) {
    return Value(Obj{{"type",Value("object")},{"additionalProperties",std::move(field)}});
}
Value List(Value field,i64 low,i64 high) {
    return Value(Obj{{"type",Value("array")},{"items",std::move(field)},{"minItems",DecI64(low)},{"maxItems",DecI64(high)}});
}
Value TextType(i64 size) {
    return Value(Obj{{"type",Value("string")},{"minLength",DecI64(1)},{"maxLength",DecI64(size)}});
}
Value Choice(std::initializer_list<const char*> keys) {
    Arr choices;
    for (const auto* key:keys) choices.emplace_back(key);
    return Value(Obj{{"type",Value("string")},{"enum",Value(std::move(choices))}});
}
Value Real(i64 low,i64 high) {
    return Value(Obj{{"type",Value("number")},{"minimum",DecI64(low)},
        {"maximum",DecI64(high)}});
}
const Arr& ArrayAt(const Value& value,const char* key) {
    static const Arr empty;
    const auto* found=Member(value,key);
    return found && std::holds_alternative<Arr>(found->data)?std::get<Arr>(found->data):empty;
}
const Obj& ObjectAt(const Value& value,const char* key) {
    static const Obj empty;
    const auto* found=Member(value,key);
    return found && std::holds_alternative<Obj>(found->data)?std::get<Obj>(found->data):empty;
}
std::string TextAt(const Value& value,const char* key) {
    std::string text;
    (void)common_detail::ReadString(value,key,text);
    return text;
}
bool Name(std::string_view value) {
    return !value.empty() && value.size()<=96 &&
        value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")==value.npos &&
        value!="__proto__" && value!="prototype" && value!="constructor";
}
bool Color(std::string_view value) {
    return (value.size()==7 || value.size()==9) && value.front()=='#' &&
        value.find_first_not_of("0123456789ABCDEFabcdef",1)==value.npos;
}

using Names=std::set<std::string>;
bool Term(const Value& node,const Names& names,unsigned depth,unsigned& budget) {
    if (!budget || depth>24) return false;
    --budget;
    if (std::holds_alternative<Decimal>(node.data)) return true;
    if (const auto* name=std::get_if<std::string>(&node.data)) return names.contains(*name);
    const auto* list=std::get_if<Arr>(&node.data);
    if (!list || list->empty()) return false;
    const auto* op=std::get_if<std::string>(&list->front().data);
    static const std::map<std::string,std::size_t> arity{
        {"abs",1},{"neg",1},{"sqrt",1},{"sin",1},{"cos",1},{"tan",1},{"asin",1},{"acos",1},
        {"atan",1},{"log",1},{"exp",1},{"tanh",1},{"floor",1},{"ceil",1},{"round",1},{"fract",1},
        {"+",2},{"-",2},{"*",2},{"/",2},{"%",2},{"min",2},{"max",2},{"pow",2},{"atan2",2},{"hypot",2},
        {"lt",2},{"le",2},{"eq",2},{"and",2},{"or",2},{"clamp",3},{"mix",3},{"smooth",3},{"if",3}};
    if (!op || !arity.contains(*op) || list->size()!=arity.at(*op)+1) return false;
    for (std::size_t i=1;i<list->size();++i) if (!Term((*list)[i],names,depth+1,budget)) return false;
    return true;
}
bool Program(const Value& spec, Names inputs,std::size_t low,std::size_t high) {
    inputs.insert("pi"); inputs.insert("tau");
    unsigned budget=768;
    for (const auto& row:ArrayAt(spec,"steps")) {
        const auto name=TextAt(row,"id");
        const auto* expr=Member(row,"value");
        if (!Name(name) || !expr || !Term(*expr,inputs,0,budget) || !inputs.insert(name).second) return false;
    }
    const auto& out=ArrayAt(spec,"out");
    if (out.size()<low || out.size()>high) return false;
    for (const auto& expr:out) if (!Term(expr,inputs,0,budget)) return false;
    return true;
}
bool Channels(const Value& spec,const std::map<u64,std::string>& fields) {
    const auto* mapping=Member(spec,"channels");
    if (!mapping) return true;
    for (const auto& [key,_]:ObjectAt(spec,"channels")) {
        u64 id{};
        if (!sub_detail::ReadU64Json(*mapping,key,id) || !fields.contains(id)) return false;
        const auto& type=fields.at(id);
        if (key!="layer" && key!="color" && type!="int" && type!="real") return false;
    }
    return true;
}
bool ReadNumber(const Value& value,const char* key,double& result) {
    return sub_detail::ReadF64Json(value,key,result) && std::isfinite(result);
}
} // namespace

core::Value ApplicationSchema() {
    const auto name=TextType(96),label=TextType(128),color=TextType(9);
    const auto flag=Value(Obj{{"type",Value("boolean")}}),number=Value(Obj{{"type",Value("number")}});
    const auto id=Value(Obj{{"type",Value("integer")},{"minimum",DecI64(1)}});
    const auto expr=Value(Obj{{"type",Value(Arr{Value("number"),Value("string"),Value("array")})}});
    const auto program=Record({{"steps",List(Record({{"id",name},{"value",expr}},{"id","value"}),0,96)},
        {"out",List(expr,2,4)}},{"out"});
    const auto projection=Record({{"domain",Choice({"angular","cartesian"})},{"width",number},{"height",number},
        {"forward",program},{"inverse",program}},{"domain","width","height","forward"});
    const auto colors=List(Record({{"value",number},{"color",color}},{"value","color"}),2,256);
    const auto surface=Record({{"palette",colors},{"inputs",Dict(name)},{"shader",program},
        {"sampling",Choice({"nearest","linear"})},{"opacity",number}});
    const auto drag=Choice({"surface","view","none"});
    const auto anchor=Choice({"selection","pointer","center","none"});
    const auto command=Choice({"fit","focus","clear","zoomIn","zoomOut","left","right","up","down","none"});
    const auto control=Record({{"mouse",drag},{"pen",drag},{"touch",drag},{"wheel",anchor},{"pinch",anchor},
        {"buttons",anchor},{"min",number},{"max",number},{"factor",number},{"speed",number},{"pan",number},
        {"sensitivity",number},{"tap",Choice({"select","probe","select-or-probe","none"})},
        {"doubleTap",command},{"keys",Dict(command)},{"constrain",flag},{"resetOrientation",flag},
        {"showControls",flag},{"showPicker",flag},{"showLayers",flag},{"showReadout",flag}});
    const auto appearance=Record({{"background",color},{"center",color},{"middle",color},{"rim",color},
        {"edge",color},{"halo",color},{"minor",color},{"major",color},{"point",color},{"focus",color},
        {"candidate",color},{"outline",color},{"label",color},{"focusLabel",color},{"labelFill",color},
        {"crosshair",color},{"text",color},{"labelSize",Real(6,96)},{"radius",Real(1,512)},
        {"minRadius",Real(0,512)},{"maxRadius",Real(1,1024)},{"radiusPower",number},{"labelRank",number},
        {"labelGain",number},{"latitudeStep",Real(1,180)},{"longitudeStep",Real(1,360)},
        {"grid",flag},{"labels",flag},{"markers",flag},{"links",flag},{"counts",flag},
        {"symbol",Choice({"point","square","diamond","triangle","ring"})},{"link",color},{"focusLink",color}});
    const auto channels=Record({{"x",id},{"y",id},{"z",id},{"longitude",id},{"latitude",id},{"layer",id},
        {"magnitude",id},{"color",id},{"minScale",id},{"priority",id}});
    const auto space=Record({{"id",name},{"title",label},{"projection",name},{"channels",channels},
        {"appearance",name},{"controls",name},{"layer",name},{"layers",List(name,0,64)},
        {"origin",Record({{"yaw",number},{"pitch",number},{"scale",number},{"x",number},{"y",number}})}},
        {"id","title","projection"});
    return Record({{"entry",name},{"shortcuts",Record({{"agent",TextType(48)}})},{"tools",List(name,0,64)},{"defaultSpace",name},{"defaultControls",name},
        {"defaultAppearance",name},{"projections",Dict(projection)},{"spaces",List(space,0,96)},
        {"appearances",Dict(appearance)},{"controls",Dict(control)},{"surfaces",Dict(surface)}});
}

bool BindApplication(const Value* source,BlueprintDescriptor& bp,const RuntimeWorld* current,std::string& error) {
    bp.application=Value{};
    if (!source) return true;
    const auto fail=[&](std::string why){error="应用定义 · "+why;return false;};
    static const auto schema=[] {
        JsonSchema result;std::string issue;
        if (!JsonSchema::Create(ApplicationSchema(),result,&issue)) throw std::logic_error(issue);
        return result;
    }();
    SchemaViolation issue;
    if (!schema.Validate(*source,&issue)) return fail(issue.instance_path+" "+issue.keyword);
    std::map<u64,std::string> fields;
    if (current) for (const auto& [id,field]:current->field_defs)
        if (field.visibility!="author_only") fields[id]=field.kind;
    for (const auto& field:bp.fields) if (field.visibility!="author_only") fields[field.field_id]=field.kind;
    std::map<std::string,std::pair<std::string,double>> layers;
    for (const auto& rule:bp.rules) if (rule.IsAdvance() && rule.calculation)
        for (const auto& layer:ArrayAt(rule.calculation->graph,"layers")) {
            double radius{};
            if (!ReadNumber(layer,"radius",radius)) return fail("图层半径不可读");
            layers.emplace(TextAt(layer,"id"),std::make_pair(TextAt(layer,"projection"),radius));
        }
    const auto has=[&](const char* group,const std::string& name) {
        const auto* entries=Member(*source,group);
        return name.empty() || (entries && Member(*entries,name));
    };
    for (const auto* group:{"appearances","controls","projections","surfaces"}) {
        const auto& table=ObjectAt(*source,group);
        if (table.size()>128) return fail(std::string(group)+" 条目过多");
        for (const auto& [key,_]:table) if (!Name(key)) return fail("无效标识 "+key);
    }
    if (!has("controls",TextAt(*source,"defaultControls")) ||
        !has("appearances",TextAt(*source,"defaultAppearance"))) return fail("默认交互或表现配置不存在");
    for (const auto& [key,profile]:ObjectAt(*source,"controls")) {
        double min=0.5,max=30,step=1.25,speed=1.15,pan=32,sensitivity=1;
        const auto read=[&](const char* field,double& n){return !Member(profile,field) || ReadNumber(profile,field,n);};
        if (!read("min",min) || !read("max",max) || !read("factor",step) || !read("speed",speed) ||
            !read("pan",pan) || !read("sensitivity",sensitivity) || min<=0 || min>1 || max<1 ||
            max>1048576 || step<=1 || step>100 || speed<=1 || speed>100 || pan<=0 || sensitivity<=0)
            return fail("缩放区间需覆盖全貌，放大步长与滚轮速度需大于一，平移与灵敏度需为正 "+key);
        for (const auto& [binding,_]:ObjectAt(profile,"keys"))
            if (binding.empty() || !ValidUtf8(binding,64)) return fail("按键绑定无效 "+key);
    }
    for (const auto& [key,profile]:ObjectAt(*source,"appearances")) {
        for (const auto& [slot,value]:std::get<Obj>(profile.data)) {
            const auto* text=std::get_if<std::string>(&value.data);
            if (text && slot!="symbol" && !Color(*text)) return fail("颜色需为 #RRGGBB 或 #RRGGBBAA "+key+"."+slot);
        }
        double low{},high{};
        if (ReadNumber(profile,"minRadius",low) && ReadNumber(profile,"maxRadius",high) && low>high)
            return fail("标记半径上下限倒置 "+key);
    }
    const Names core_projections{"globe","atlas","plane","volume"};
    for (const auto& [key,projection]:ObjectAt(*source,"projections")) {
        double width{},height{};
        if (core_projections.contains(key) || !ReadNumber(projection,"width",width) || !ReadNumber(projection,"height",height) ||
            width<=0 || height<=0 || !Program(*Member(projection,"forward"),{"lon","lat","yaw","pitch","x","y","z"},2,3))
            return fail("自定义投影需要独立名称、正尺寸和二维或三维输出 "+key);
        const auto* inverse=Member(projection,"inverse");
        if ((TextAt(projection,"domain")=="angular" && !inverse) ||
            (inverse && !Program(*inverse,{"x","y","yaw","pitch"},2,3))) return fail("投影的逆变换无效 "+key);
    }
    for (const auto& [id,style]:ObjectAt(*source,"surfaces")) {
        if (!layers.contains(id)) return fail("着色目标图层不存在 "+id);
        double prior=-(std::numeric_limits<double>::max)();
        for (const auto& stop:ArrayAt(style,"palette")) {
            double n{};
            if (!ReadNumber(stop,"value",n) || n<=prior || !Color(TextAt(stop,"color")))
                return fail("颜色节点需要有效色值并按数值升序排列 "+id);
            prior=n;
        }
        double alpha{};
        if (ReadNumber(style,"opacity",alpha) && (alpha<0 || alpha>1)) return fail("透明度需要在 0 至 1 之间 "+id);
        Names inputs{"v","u","value","low","high","r","g","b","a","dx","dy","edge","time"};
        if (ObjectAt(style,"inputs").size()>8) return fail("单个着色程序附加输入不能超过 8 个");
        for (const auto& [name,raw]:ObjectAt(style,"inputs")) {
            const auto& target=std::get<std::string>(raw.data);
            if (!Name(name) || !inputs.insert(name).second || name=="pi" || name=="tau" || target==id ||
                !layers.contains(target) || layers.at(target)!=layers.at(id)) return fail("着色输入需要同坐标图层与独立的输入名 "+id+"."+name);
        }
        const auto* shader=Member(style,"shader");
        if ((shader && !Program(*shader,std::move(inputs),3,4)) || (!shader && Member(style,"inputs")))
            return fail("着色表达式需要有效的输入、运算与 RGB 或 RGBA 输出 "+id);
    }
    Names names;
    for (const auto& space:ArrayAt(*source,"spaces")) {
        const auto id=TextAt(space,"id"),projection=TextAt(space,"projection");
        if (!Name(id) || !names.insert(id).second || id=="network" || id=="fields" ||
            (!core_projections.contains(projection) && !has("projections",projection)) ||
            !has("controls",TextAt(space,"controls")) || !has("appearances",TextAt(space,"appearance")))
            return fail("空间标识或能力引用无效 "+id);
        const auto* custom=Member(*source,"projections");
        const auto* provider=custom?Member(*custom,projection):nullptr;
        const bool angular=provider?TextAt(*provider,"domain")=="angular":projection=="globe" || projection=="atlas";
        const auto* map=Member(space,"channels");
        if (!Channels(space,fields) ||
            (map && (angular ? !Member(*map,"latitude") || !Member(*map,"longitude") :
                        !Member(*map,"x") || !Member(*map,"y") || (projection=="volume" && !Member(*map,"z")))))
            return fail("可见坐标通道不完整 "+id);
        Names available;
        for (const auto& raw:ArrayAt(space,"layers")) {
            const auto& layer=std::get<std::string>(raw.data);
            if (!layers.contains(layer) || !available.insert(layer).second ||
                (angular && layers.at(layer).first!="sphere")) return fail("空间引用了不匹配的图层 "+layer);
        }
        const auto layer=TextAt(space,"layer");
        if (!layer.empty() && (!layers.contains(layer) || (angular && layers.at(layer).first!="sphere") ||
            (Member(space,"layers") && !available.contains(layer)))) return fail("空间默认底图无效 "+id);
        if (!map && layer.empty() && available.empty()) return fail("空间缺少坐标通道或可显示的图层 "+id);
        if (const auto* origin=Member(space,"origin")) {
            double scale{};
            if (ReadNumber(*origin,"scale",scale) && scale<=0) return fail("初始倍率必须为正 "+id);
        }
    }
    if (Member(*source,"defaultSpace") && !names.contains(TextAt(*source,"defaultSpace"))) return fail("初始空间不存在");
    bp.application=*source;
    return true;
}

core::Value ApplicationFor(const RuntimeWorld& world,const Role* role,const Perception& sight) {
    if (!std::holds_alternative<Obj>(world.application.data)) return Value{};
    auto result=world.application;
    Names layers,spaces;
    if (const auto program=world.LayerProgram()) {
        const auto access=sight.Layers(world);
        const auto visible=computation::Layers(*program,&access);
        for (const auto& layer:std::get<Arr>(visible.data)) layers.insert(TextAt(layer,"id"));
    }
    for (auto& [name,entries]:std::get<Obj>(result.data)) {
        if (name=="surfaces") {
            std::erase_if(std::get<Obj>(entries.data),[&](const auto& item) {
                if (!layers.contains(item.first)) return true;
                for (const auto& [_,ref]:ObjectAt(item.second,"inputs"))
                    if (!layers.contains(std::get<std::string>(ref.data))) return true;
                return false;
            });
        } else if (name=="spaces") {
            auto& rows=std::get<Arr>(entries.data);
            for (auto& space:rows) {
                for (auto& [key,list]:std::get<Obj>(space.data)) {
                    if (key=="layers") std::erase_if(std::get<Arr>(list.data),[&](const auto& item){
                        return !layers.contains(std::get<std::string>(item.data));
                    });
                }
                std::erase_if(std::get<Obj>(space.data),[&](const auto& item){
                    return item.first=="layer" && !layers.contains(std::get<std::string>(item.second.data));
                });
            }
            std::erase_if(rows,[&](const Value& space) {
                const auto* channels=Member(space,"channels");
                if (!channels && !Member(space,"layer") && ArrayAt(space,"layers").empty()) return true;
                for (const auto& [key,_]:ObjectAt(space,"channels")) {
                    u64 id{};
                    if (!sub_detail::ReadU64Json(*channels,key,id) || !std::in_range<u32>(id)) return true;
                    const auto field=world.field_defs.find(static_cast<u32>(id));
                    if (field==world.field_defs.end() || !(field->second.visibility=="public"?sight.Field(field->first):
                        field->second.visibility=="affiliated" && role)) return true;
                }
                spaces.insert(TextAt(space,"id"));
                return false;
            });
        }
    }
    std::erase_if(std::get<Obj>(result.data),[&](const auto& item) {
        return item.first=="defaultSpace" && !spaces.contains(std::get<std::string>(item.second.data));
    });
    return result;
}
} // namespace worldloom::apps::blueprint_play
