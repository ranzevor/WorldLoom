#pragma once
#include "typed_expression.hpp"
#include <worldloom/core/common_schema.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace worldloom::apps {

class ActionArguments {
    using Scalar=kernel::PropertyValue;
    using Value=core::Value;
    using u64=core::u64;
    using i64=core::i64;
    using u32=core::u32;

    static std::string Text(const Value& item,const char* key) {
        std::string value;
        (void)core::common_detail::ReadString(item,key,value);
        return value;
    }
    static bool Integer(const Value& item,const char* key,u64& n) {
        const auto* raw=core::Member(item,key);
        if (!raw) return false;
        if (const auto* number=std::get_if<core::Decimal>(&raw->data))
            return core::ParseJsonInteger(number->text,n);
        if (const auto* value=std::get_if<std::string>(&raw->data)) return core::ParseJsonInteger(*value,n);
        return false;
    }
    static bool Fail(std::string& issue,std::string text) {
        issue=std::move(text);
        return false;
    }
    static bool Named(std::string_view name) {
        return !name.empty() && name.find_first_of(" \t\r\n:")==name.npos && core::ValidUtf8(name,64);
    }
    static bool Number(const Scalar& entry,double& n) {
        if (const auto* integer=std::get_if<i64>(&entry.StorageValue())) n=static_cast<double>(*integer);
        else if (const auto* real=std::get_if<double>(&entry.StorageValue())) n=*real;
        else return false;
        return true;
    }
public:
    using Values=std::map<std::string,Scalar>;
    struct Port {
        std::string id,label,kind,subject,unit,semantic;
        u64 entity{},length{1024};
        u32 field{};
        bool add{};
        std::optional<double> low,high;
        std::optional<Scalar> initial;
        std::vector<Scalar> options,samples;

        bool Numeric() const noexcept {return kind=="int" || kind=="real";}
        bool Convert(const Value& raw,Scalar& result,bool constrained=true) const {
            if (!computation::typed::FromJson(raw,result)) return false;
            const auto& value=result.StorageValue();
            if (Numeric()) {
                double number{};
                if (!Number(result,number) || (low && number<*low) || (high && number>*high)) return false;
                if (kind=="int" && !std::holds_alternative<i64>(value)) return false;
                if (kind=="real") result=Scalar(number);
            } else if (kind=="bool") {
                if (!std::holds_alternative<bool>(value)) return false;
            } else {
                const auto* text=std::get_if<std::string>(&value);
                if (!text || !core::ValidUtf8(*text,static_cast<std::size_t>(length))) return false;
            }
            return !constrained || options.empty() || std::find(options.begin(),options.end(),result)!=options.end();
        }

        bool Read(const Value& row,std::string& issue) {
            id=Text(row,"id");
            kind=Text(row,"kind");
            label=Text(row,"label");
            unit=Text(row,"unit");
            semantic=Text(row,"semantic");
            if (!core::ValidUtf8(unit,128) || !core::ValidUtf8(semantic,128) ||
                (core::Member(row,"unit") && unit.empty()) || (core::Member(row,"semantic") && semantic.empty()))
                return Fail(issue,"输入的语义和单位需要非空文本");
            if (label.empty()) label=id;
            if (!Named(id) || !core::ValidUtf8(label,128) || (!Numeric() && kind!="text" && kind!="bool"))
                return Fail(issue,"行动输入需要标识、名称和有效类型");
            if (core::Member(row,"max_bytes") && (kind!="text" || !Integer(row,"max_bytes",length) || !length || length>1024))
                return Fail(issue,"文字输入上限应为 1 至 1024 字节");
            for (const auto* key:{"min","max"}) if (const auto* value=core::Member(row,key)) {
                Scalar scalar;
                double n{};
                if (!Numeric() || !computation::typed::FromJson(*value,scalar) || !Number(scalar,n) ||
                    (kind=="int" && !std::holds_alternative<i64>(scalar.StorageValue())))
                    return Fail(issue,label+" 的取值范围与类型不相符");
                if (std::string_view(key)=="min") low=n;
                else high=n;
            }
            if (low && high && *low>*high) return Fail(issue,label+" 的最小值大于最大值");
            const auto choices=[&](const char* key,std::vector<Scalar>& domain,bool constrained) {
                const auto* raw=core::Member(row,key);
                if (!raw) return true;
                const auto* list=std::get_if<Value::Array>(&raw->data);
                if (!list || list->empty() || list->size()>128) return false;
                for (const auto& item:*list) {
                    Scalar value;
                    if (!Convert(item,value,constrained) || std::find(domain.begin(),domain.end(),value)!=domain.end()) return false;
                    domain.push_back(std::move(value));
                }
                return true;
            };
            if (!choices("options",options,false) || !choices("samples",samples,true))
                return Fail(issue,label+" 的可选值或候选值有重复或超出取值范围");
            if (const auto* value=core::Member(row,"default");value && !Convert(*value,initial.emplace()))
                return Fail(issue,label+" 的默认值超出允许范围");
            if (const auto* target=core::Member(row,"write")) {
                u64 number{};
                subject=Text(*target,"to");
                if (subject!="actor" && subject!="target") {
                    if (!Integer(*target,"to",entity) || !entity) return Fail(issue,label+" 需要指定接收对象");
                    subject="entity:"+std::to_string(entity);
                }
                if (!Integer(*target,"field",number) || !number || !std::in_range<u32>(number))
                    return Fail(issue,label+" 缺少接收属性");
                field=static_cast<u32>(number);
                const auto op=Text(*target,"op");
                add=op=="add";
                if ((add && !Numeric()) || (!add && !op.empty() && op!="set")) return Fail(issue,"只有数值属性可以使用增量");
            }
            return true;
        }
    };
    struct Communication {
        std::string message,claim,kind;
        bool targeted{};
        Value source;
        bool Uses(std::string_view name) const {
            return !name.empty() && (message==name || claim==name);
        }
    };
    std::optional<Communication> communication;

    bool ReadCommunication(const Value& spec,bool& targeted,std::string& issue) {
        const auto* fields=std::get_if<Value::Object>(&spec.data);
        const auto audience=Text(spec,"audience");
        if (!fields || (audience!="named" && audience!="target")) return Fail(issue,"请指定消息接收方式 named 或 target");
        Communication channel;
        channel.message=Text(spec,"message");
        channel.claim=Text(spec,"claim");
        if (channel.message==channel.claim || fields->size()!=1u+(!channel.message.empty()?1u:0u)+(!channel.claim.empty()?1u:0u))
            return Fail(issue,"请为对白或声称选择独立的行动输入");
        bool message=channel.message.empty();
        for (const auto& port:ports) {
            if (port.id==channel.message && port.kind=="text") message=true;
            if (port.id==channel.claim) channel.kind=port.kind;
        }
        if (!message || (!channel.claim.empty() && channel.kind.empty()))
            return Fail(issue,"对白需要文本参数，声称需要已定义的具名参数");
        channel.source=spec;
        channel.targeted=audience=="target";
        if (channel.targeted) targeted=true;
        communication=std::move(channel);
        return true;
    }
    std::vector<Port> ports;
    Value definition;
    bool Empty() const noexcept {return ports.empty();}
    Value Describe() const {
        auto visible=definition;
        if (auto* list=std::get_if<Value::Array>(&visible.data)) for (auto& item:*list)
            std::erase_if(std::get<Value::Object>(item.data),[](const auto& field){return field.first=="write";});
        return visible;
    }
    bool Writes() const noexcept {return std::any_of(ports.begin(),ports.end(),[](const auto& port){return port.field!=0;});}

    bool Read(const Value& source,bool& targeted,std::string& issue) {
        const auto* rows=std::get_if<Value::Array>(&source.data);
        if (!rows || rows->empty() || rows->size()>16) return Fail(issue,"每项行动可声明 1 至 16 个具名输入");
        std::set<std::string> keys;
        std::set<std::pair<std::string,u32>> outputs;
        ports.clear();
        communication.reset();
        for (const auto& row:*rows) {
            auto& port=ports.emplace_back();
            if (!port.Read(row,issue)) return false;
            if (!keys.insert(port.id).second) return Fail(issue,"行动参数标识重复 "+port.id);
            if (port.field && !outputs.emplace(port.subject,port.field).second)
                return Fail(issue,"多个行动参数同时写入同一属性");
            if (port.subject=="target") targeted=true;
        }
        definition=source;
        return true;
    }

    bool Resolve(const Value* supplied,Values& values,std::string& issue,
                 const std::set<std::string>* dynamic=nullptr) const {
        const auto* entries=supplied?std::get_if<Value::Object>(&supplied->data):nullptr;
        if (supplied && !entries) return Fail(issue,"请按名称提供各项行动输入");
        if (entries) for (const auto& [key,_]:*entries)
            if (std::none_of(ports.begin(),ports.end(),[&](const Port& port){return port.id==key;}))
                return Fail(issue,"此行动没有参数 "+key);
        for (const auto& port:ports) {
            const auto* raw=supplied?core::Member(*supplied,port.id):nullptr;
            if (dynamic && dynamic->contains(port.id)) {
                if (raw) return Fail(issue,"不能同时指定 "+port.label+" 的常量和记忆来源");
                continue;
            }
            Scalar value;
            if (!raw) {
                if (!port.initial) return Fail(issue,"请填写"+port.label);
                value=*port.initial;
            } else if (!port.Convert(*raw,value)) return Fail(issue,"参数「"+port.label+"」的类型或取值无效");
            values.emplace(port.id,std::move(value));
        }
        return true;
    }

    bool Decode(std::string_view encoded,Values& values,std::string& issue) const {
        Value raw;
        if (encoded.empty()) return Resolve(nullptr,values,issue);
        if (encoded.size()>131072 || core::ParseJson(encoded,raw)!=core::JsonError::NONE)
            return Fail(issue,"无法读取具名行动参数");
        return Resolve(&raw,values,issue);
    }

    bool Encode(const Value* supplied,std::string& encoded,std::string& issue) const {
        Values values;
        const auto* text=supplied?std::get_if<std::string>(&supplied->data):nullptr;
        if (!(text?Decode(*text,values,issue):Resolve(supplied,values,issue))) return false;
        Value::Object members;
        for (const auto& [key,value]:values) members.emplace_back(key,computation::typed::ToJson(value));
        if (core::SerializeCanonicalJson(Value(std::move(members)),encoded)!=core::JsonError::NONE)
            return Fail(issue,"无法记录具名行动参数");
        return true;
    }

    bool Assign(const kernel::ActionSnapshot& boundary,const Values& values,kernel::ActionEvaluation& effects,
                std::string& error) const {
        for (const auto& port:ports) {
            if (!port.field) continue;
            const auto target=port.entity?kernel::PersistentIdentity{port.entity}:port.subject=="actor"?
                boundary.request.actor:boundary.request.target;
            const auto prior=boundary.ReadField(target,port.field);
            const auto& result=values.at(port.id);
            if (!prior || prior->Kind()!=result.Kind()) return Fail(error,"输入「"+port.label+"」没有匹配的接收属性");
            if (std::any_of(effects.mutations.begin(),effects.mutations.end(),[&](const auto& mutation){
                return mutation.entity==target && mutation.field_id==port.field;
            })) return Fail(error,"行动输入与其他效果同时写入同一属性");
            effects.mutations.push_back({target,port.field,port.add?kernel::MutationOp::ADD:kernel::MutationOp::SET,result});
        }
        return true;
    }

    // Enumerate finite domains exactly when possible. For larger products,
    // interleave each port's alternatives before filling in combinations.
    std::vector<std::string> Domain(const std::map<std::string,std::vector<Scalar>>& hints,
                                    bool& sampled,const Values& bound_values={}) const {
        constexpr std::size_t bound=256;
        std::vector<std::vector<Value>> choices;
        std::size_t product=1,width=1;
        for (const auto& port:ports) {
            auto& rows=choices.emplace_back();
            const auto push=[&](const Scalar& source) {
                const auto item=computation::typed::ToJson(source);
                Scalar accepted;
                if (port.Convert(item,accepted) && std::find(rows.begin(),rows.end(),item)==rows.end()) rows.push_back(item);
            };
            if (const auto chosen=bound_values.find(port.id);chosen!=bound_values.end()) {
                push(chosen->second);
                if (rows.empty()) return {};
                continue;
            }
            if (port.initial) push(*port.initial);
            if (const auto found=hints.find(port.id);found!=hints.end()) for (const auto& hint:found->second) push(hint);
            for (const auto& sample:port.samples) push(sample);
            if (!port.options.empty()) for (const auto& value:port.options) push(value);
            else if (port.kind=="bool") {push(Scalar(false));push(Scalar(true));}
            else if (port.Numeric()) {
                if (port.low && port.high && port.kind=="int" && *port.high-*port.low<128.) {
                    for (auto i=static_cast<i64>(*port.low);i<=static_cast<i64>(*port.high);++i) push(Scalar(i));
                } else {
                    sampled=true;
                    const auto number=[&](double n) {
                        if (port.kind=="int" && std::abs(n)<=9007199254740991.)
                            push(Scalar(static_cast<i64>(std::floor(n))));
                        else if (std::isfinite(n)) push(Scalar(n));
                    };
                    if (port.low) number(*port.low);
                    if (port.high) number(*port.high);
                    if (port.low && port.high) {
                        const double middle=(*port.low+*port.high)/2.;
                        number(middle);
                    }
                    if (!port.low && !port.high && port.samples.empty() && !port.initial) push(Scalar(i64{0}));
                }
            } else sampled=true;
            if (rows.empty()) return {};
            width=(std::max)(width,rows.size());
            product=(std::min)(bound+1,product*rows.size());
        }
        std::vector<std::string> result;
        std::set<std::string> signatures;
        const auto include=[&](std::size_t n,bool rotate){
            Value::Object record;
            for (std::size_t i=0;i<ports.size();++i) {
                record.emplace_back(ports[i].id,choices[i][n%choices[i].size()]);
                if (!rotate) n/=choices[i].size();
            }
            std::string encoded;
            if (core::SerializeCanonicalJson(Value(std::move(record)),encoded)==core::JsonError::NONE &&
                signatures.insert(encoded).second) result.push_back(std::move(encoded));
        };
        if (product>bound) {
            sampled=true;
            for (std::size_t i=0;i<width && result.size()<bound;++i) include(i,true);
        }
        for (std::size_t i=0;i<product && result.size()<bound;++i) include(i,false);
        return result;
    }
};

} // namespace worldloom::apps
