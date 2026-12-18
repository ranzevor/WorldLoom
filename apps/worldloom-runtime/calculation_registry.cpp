#include "calculation_registry.hpp"
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <set>

namespace worldloom::apps::computation {
namespace {
using core::Value;
namespace native=package::native;
std::string Text(const Value& value,const char* key) {
    const auto* raw=core::Member(value,key);
    const auto* text=raw?std::get_if<std::string>(&raw->data):nullptr;
    return text?*text:std::string{};
}
const Value::Array& Models(const native::Release& release) {
    static const Value::Array empty;
    const auto* rows=core::Member(release.manifest,"calculations");
    const auto* entries=rows?std::get_if<Value::Array>(&rows->data):nullptr;
    return entries?*entries:empty;
}
std::string Implementation(const native::Release& release,std::string_view key) {
    return release.identity.first+"@"+release.identity.second+"/"+std::string(key);
}
bool Same(const Value& proposed,const Value& definition) {
    std::string a,b;
    return core::SerializeCanonicalJson(proposed,a)==core::JsonError::NONE &&
        core::SerializeCanonicalJson(definition,b)==core::JsonError::NONE && a==b;
}
} // namespace

const Provider* ResolveProvider(const Value& row,std::string& implementation,
                                 native::Dependencies& owner,std::string& error) {
    const auto key=Text(row,"provider");
    const auto* work=native::Scope::Current();
    owner=work?*work:nullptr;
    const auto* module=owner?owner->Owner("calculation",key):nullptr;
    if (!module) {
        error="作品的 native_extensions 没有声明提供计算能力的扩展 "+key;
        return nullptr;
    }
    const auto* provider=owner->Find<Provider>("calculation",key);
    const auto* input=core::Member(row,"inputs");
    const auto* ports=input?std::get_if<Value::Array>(&input->data):nullptr;
    if (!provider || !ports || provider->arity!=ports->size() ||
        (Text(row,"profile")=="typed"?!provider->scalar:!provider->evaluate)) {
        error="计算扩展的端口或调用接口不匹配 "+key;
        return nullptr;
    }
    const auto& models=Models(*module);
    if (std::count_if(models.begin(),models.end(),[&](const auto& spec){return Text(spec,"provider")==key;})!=1 ||
        !std::any_of(models.begin(),models.end(),[&](const auto& spec){return Same(row,spec);})) {
        error="计算定义与扩展清单不符 "+key;
        return nullptr;
    }
    implementation=Implementation(*module,key);
    return provider;
}

bool AcceptsDependencies(const Value& entry,const native::Dependencies& work) {
    const auto* requirements=core::Member(entry,"native_extensions");
    if (!requirements) return true;
    std::vector<native::Key> keys;
    std::string issue;
    if (!native::ReadRequirements(requirements,keys,issue)) return false;
    return std::all_of(keys.begin(),keys.end(),[&](const auto& key){
        return work && std::any_of(work->releases.begin(),work->releases.end(),[&](const auto& release){
            return release.identity==key;
        });
    });
}

void IncludeDependencies(Value::Object& entry,const Value& model,const native::Dependencies& work) {
    if (!work) return;
    std::set<native::Key> keys;
    const auto collect=[&](auto&& self,const Value& value)->void {
        if (const auto* owner=work->Owner("calculation",Text(value,"provider"))) keys.insert(owner->identity);
        if (const auto* models=core::Member(value,"models"))
            if (const auto* rows=std::get_if<Value::Array>(&models->data))
                for (const auto& row:*rows) self(self,row);
        if (const auto* entries=core::Member(value,"nodes"))
            if (const auto* nodes=std::get_if<Value::Array>(&entries->data))
                for (const auto& node:*nodes) if (const auto* child=core::Member(node,"model")) self(self,*child);
    };
    collect(collect,model);
    if (!keys.empty()) entry.emplace_back("native_extensions",native::Requirements(
        std::vector<native::Key>(keys.begin(),keys.end())));
}

Value::Array InstalledProviders() {
    Value::Array result;
    for (const auto& release:native::Local()->Installed()) {
        for (const auto& item:Models(release)) {
            const auto key=Text(item,"provider");
            if (!release.Provides("calculation",key)) continue;
            const auto* profile=Text(item,"profile")=="typed"?"worldloom.native.typed/1":"worldloom.native.i32/1";
            std::string digest;
            if (core::CanonicalJsonSha256Hex(Value(Value::Array{Value(profile),item,Value(Implementation(release,key))}),digest)!=
                core::JsonError::NONE) continue;
            result.emplace_back(Value::Object{{"model",item},{"content_id",Value(digest)},
                {"project",Value(Text(release.manifest,"title"))},
                {"native_extensions",native::Requirements({release.identity})}});
        }
    }
    return result;
}
} // namespace worldloom::apps::computation
