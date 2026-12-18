#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json_schema.hpp>
#include <worldloom/core/sha256.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::package {

// Provider identities are principals able to claim work through the service.
// The contract pins the data exchange independently of any executable model.
class ProviderContract {
    using Value=core::Value;
    using Object=Value::Object;
    core::JsonSchema request_,result_;
    std::set<std::string> providers_;

    static bool Error(std::string& message,std::string text) {
        message=std::move(text);
        return false;
    }
    static bool Check(const core::JsonSchema& schema,const Value& item,std::string& message) {
        core::SchemaViolation violation;
        if (schema.Validate(item,&violation)) return true;
        return Error(message,violation.instance_path+" "+violation.keyword+" "+violation.message);
    }

public:
    core::CommonVersionRef reference;
    core::CommonScope scope;
    core::CommonPrincipalRef owner;
    std::string category,description;
    bool enabled{true};
    core::u64 revision{1};

    bool Declare(const core::CommonPrincipalRef& actor,const core::CommonScope& access,const Value& input,std::string& error) {
        std::string name,version;
        const auto* request=core::Member(input,"input_schema");
        const auto* output=core::Member(input,"output_schema");
        const auto* raw=core::Member(input,"providers");
        const auto* subjects=raw ? std::get_if<Value::Array>(&raw->data) : nullptr;
        if (!core::common_detail::ReadString(input,"capability_id",name) || name.empty() || !core::ValidUtf8(name,128) ||
            !core::common_detail::ReadString(input,"version",version) || version.empty() || !core::ValidUtf8(version,64) ||
            !core::common_detail::ReadString(input,"task_category",category) || category.empty() || !core::ValidUtf8(category,128) ||
            !core::common_detail::ReadString(input,"description",description) || description.empty() ||
            !core::ValidUtf8(description,1024) || !subjects || subjects->empty() || subjects->size()>64)
            return Error(error,"提供者契约需要能力标识、版本、任务类别、说明和 1 至 64 个提供者身份");
        for (const auto& subject:*subjects) {
            const auto* id=std::get_if<std::string>(&subject.data);
            if (!id || id->find_first_not_of(" \t\r\n")==id->npos || !core::ValidUtf8(*id,256) ||
                id->starts_with("player:") || !providers_.insert(*id).second)
                return Error(error,"请指定不重复的提供者身份");
        }
        if (!request || !output || !std::holds_alternative<Object>(request->data) ||
            !std::holds_alternative<Object>(output->data) || !core::Member(*request,"type") || !core::Member(*output,"type"))
            return Error(error,"输入和结果需要声明明确的 JSON 类型");
        if (!core::JsonSchema::Create(*request,request_,&error) || !core::JsonSchema::Create(*output,result_,&error)) return false;
        owner=actor;
        scope=access;
        reference={{actor.authority,"provider_contract",name},version,{}};
        std::string canonical;
        if (core::SerializeCanonicalJson(Definition(),canonical)!=core::JsonError::NONE) return Error(error,"无法固定提供者契约");
        reference.content_id=core::Sha256::HashPrefixedHex(canonical);
        return true;
    }

    Value Definition() const {
        Value::Array providers;
        for (const auto& id:providers_) providers.emplace_back(id);
        return Value(Object{{"capability_id",Value(reference.resource.id)},{"version",Value(reference.version)},
            {"task_category",Value(category)},{"description",Value(description)},{"scope",scope.ToValue()},
            {"owner",owner.ToValue()},{"providers",Value(std::move(providers))},
            {"input_schema",*request_.Root()},{"output_schema",*result_.Root()}});
    }
    Value ToValue() const {
        auto row=Definition();
        auto& fields=std::get<Object>(row.data);
        fields.emplace_back("model_ref",reference.ToValue());
        fields.emplace_back("enabled",Value(enabled));
        fields.emplace_back("revision",Value(core::FormatRevisionU64(revision)));
        return row;
    }
    bool Load(const std::string& authority,const Value& row) {
        core::CommonScope area;
        core::CommonPrincipalRef actor;
        core::CommonVersionRef identity;
        std::string rev,error;
        return core::common_detail::ReadStruct(row,"owner",actor) && actor.authority==authority &&
            core::common_detail::ReadStruct(row,"scope",area) && area.project.authority==authority &&
            core::common_detail::ReadStruct(row,"model_ref",identity) &&
            core::common_detail::ReadString(row,"revision",rev) && core::ParseRevisionU64(rev,revision) && revision &&
            core::common_detail::ReadBool(row,"enabled",enabled) && Declare(actor,area,row,error) && reference==identity;
    }

    bool Covers(const core::CommonScope& area) const {
        return scope.project==area.project && (!scope.world || scope.world==area.world) &&
            (!scope.instance || scope.instance==area.instance) && (!scope.branch || scope.branch==area.branch) &&
            (!scope.application_binding || scope.application_binding==area.application_binding);
    }
    bool Allows(const core::CommonPrincipalRef& actor) const {
        return actor.authority==reference.resource.authority && providers_.contains(actor.subject);
    }
    bool Input(const Value& value,std::string& error) const {return Check(request_,value,error);}
    bool Output(const Value& value,std::string& error) const {return Check(result_,value,error);}
};

} // namespace worldloom::package
