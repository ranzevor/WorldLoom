#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/narrative/field_class_defaults.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::package {

// The workbench owns one ordered type catalog. Bases, traits and fields use
// the same definition identities and inheritance semantics as native worlds.
class AuthoringClasses {
    using Value=core::Value;
    using Object=Value::Object;
    using Ref=kernel::VersionRef;
    struct Version {
        std::string name;
        Ref ref;
        core::CommonResourceRef operation;
        Value declaration;
    };
    std::unique_ptr<kernel::DefinitionCatalog> catalog_;
    Ref schema_,semantics_;
    std::vector<Version> ordered_;
    std::map<Ref,std::size_t> versions_;

    static bool Failure(std::string& reason,const kernel::DefinitionDiagnostic& issue) {
        reason=issue.location.empty() ? issue.message : issue.location+" · "+issue.message;
        if (reason.empty()) reason="无法登记这个类型版本";
        return false;
    }
    bool Initialize(const std::string& authority,std::string& reason) {
        if (catalog_) return true;
        auto catalog=std::make_unique<kernel::DefinitionCatalog>();
        kernel::DefinitionDiagnostic diagnostic;
        if (narrative::InstallFieldClassDefaultsSchema(*catalog,{authority,"schema","field-class"},
                catalog->Snapshot().Revision(),schema_,&diagnostic)!=kernel::DefinitionError::NONE)
            return Failure(reason,diagnostic);
        const auto text=narrative::kFieldClassDefaultsSchema;
        const auto bytes=std::span(reinterpret_cast<const std::uint8_t*>(text.data()),text.size());
        semantics_={{authority,"semantics","field-class"},"2",kernel::definition_detail::Digest(bytes)};
        if (catalog->RegisterArtifact(semantics_,bytes,catalog->Snapshot().Revision(),{},&diagnostic)!=kernel::DefinitionError::NONE)
            return Failure(reason,diagnostic);
        catalog_=std::move(catalog);
        return true;
    }
    Value Describe(const Version& version) const {
        const auto entry=catalog_->Acquire(version.ref);
        const auto& body=entry.Record()->body;
        return Value(Object{{"class_name",Value(version.name)},{"reference",kernel::definition_detail::ToValue(version.ref)},
            {"definition",kernel::definition_detail::ToValue(body)}});
    }

public:
    [[nodiscard]] std::optional<Value> Publish(const std::string& authority,const Value& input,
            const core::CommonResourceRef& operation,std::string& reason) {
        const auto invalid=[&](std::string message)->std::optional<Value> {
            reason=std::move(message);
            return {};
        };
        std::string name,id,version;
        if (!narrative::field_class_detail::AllowedMembers(input,
                {"class_id","class_name","version","parents","fields","inherit_defaults"}) ||
            !core::common_detail::ReadString(input,"class_name",name) || name.find_first_not_of(" \t\r\n")==name.npos ||
            !core::ValidUtf8(name,48) || !core::common_detail::ReadString(input,"class_id",id) ||
            !core::common_detail::ReadString(input,"version",version) || id.empty() || version.empty() ||
            !kernel::definition_detail::Identifier(id) || !kernel::definition_detail::Identifier(version))
            return invalid("类型需要名称、独立标识和版本");
        const auto* fields=core::Member(input,"fields");
        if (!fields || !std::holds_alternative<Value::Array>(fields->data)) return invalid("请声明类型的本地属性列表");
        const auto* inherited=core::Member(input,"inherit_defaults");
        const kernel::ResourceRef identity{authority,"definition",id};
        if (!Initialize(authority,reason)) return {};
        kernel::DefinitionBody body{schema_,semantics_,Value(Object{
            {"identity",kernel::definition_detail::ToValue(identity)},{"fields",*fields},
            {"inherit_defaults",inherited ? *inherited : Value(Value::Array{})}}),{}};
        if (const auto* raw=core::Member(input,"parents")) {
            const auto* rows=std::get_if<Value::Array>(&raw->data);
            if (!rows) return invalid("父类和特征需要按优先次序排列");
            for (const auto& row:*rows) {
                auto& dependency=body.dependencies.emplace_back();
                const auto* ref=core::Member(row,"reference");
                if (!narrative::field_class_detail::AllowedMembers(row,{"role","reference"}) ||
                    !core::common_detail::ReadString(row,"role",dependency.role) ||
                    !ref || !kernel::definition_detail::Parse(*ref,dependency.reference) ||
                    !versions_.contains(dependency.reference))
                    return invalid("请为每个 parent 或 trait 选择已登记的准确版本");
            }
        }
        kernel::CompiledDefinition candidate;
        kernel::DefinitionDiagnostic diagnostic;
        if (catalog_->Compile(body,candidate,&diagnostic)!=kernel::DefinitionError::NONE) {
            Failure(reason,diagnostic);
            return {};
        }
        const Ref ref{identity,version,candidate.content_id};
        if (const auto it=versions_.find(ref);it!=versions_.end()) {
            const auto& prior=ordered_[it->second];
            if (prior.name!=name) return invalid("当前版本已有不同的名称");
            return Describe(prior);
        }
        kernel::DefinitionLease installed;
        const kernel::ResourceRef origin{operation.authority,operation.kind,operation.id};
        if (catalog_->Register(candidate,identity,version,origin,catalog_->Snapshot().Revision(),installed,&diagnostic)
             !=kernel::DefinitionError::NONE) {
            Failure(reason,diagnostic);
            return {};
        }
        ordered_.push_back({name,ref,operation,input});
        versions_.emplace(ref,ordered_.size()-1);
        return Describe(ordered_.back());
    }

    [[nodiscard]] Value List() const {
        Value::Array rows;
        rows.reserve(ordered_.size());
        for (const auto& version:ordered_) rows.push_back(Describe(version));
        return Value(std::move(rows));
    }

    [[nodiscard]] std::optional<Value> Read(const Value& input,bool one,std::string& reason) const {
        if (one) {
            Ref ref;
            const auto* key=core::Member(input,"reference");
            if (key && kernel::definition_detail::Parse(*key,ref)) {
                const auto found=versions_.find(ref);
                if (found!=versions_.end()) return Describe(ordered_[found->second]);
            }
            reason="无此类型版本";
            return {};
        }
        std::string id,cursor;
        core::u64 offset{},size=50;
        const auto* limit=core::Member(input,"limit");
        const auto* number=limit ? std::get_if<core::Decimal>(&limit->data) : nullptr;
        if ((core::Member(input,"class_id") && !core::common_detail::ReadString(input,"class_id",id)) ||
            (core::Member(input,"cursor") && (!core::common_detail::ReadString(input,"cursor",cursor) ||
                !core::ParseRevisionU64(cursor,offset) || offset>ordered_.size())) ||
            (limit && (!number || !core::ParseJsonInteger(number->text,size) || !size || size>256))) {
            reason="请提供类型标识、有效的目录游标和 1 至 256 的数量";
            return {};
        }
        Value::Array items;
        Object page;
        for (auto i=static_cast<std::size_t>(offset);i<ordered_.size();++i) {
            const auto& row=ordered_[i];
            if (!id.empty() && row.ref.resource.id!=id) continue;
            if (items.size()==size) {page.emplace_back("next_cursor",Value(std::to_string(i)));break;}
            items.emplace_back(Object{{"class_name",Value(row.name)},{"reference",kernel::definition_detail::ToValue(row.ref)}});
        }
        page.emplace_back("items",Value(std::move(items)));
        return Value(std::move(page));
    }

    [[nodiscard]] Value Save() const {
        Value::Array records;
        for (const auto& row:ordered_) records.emplace_back(Object{
            {"operation",row.operation.ToValue()},{"declaration",row.declaration},
            {"reference",kernel::definition_detail::ToValue(row.ref)}});
        return Value(std::move(records));
    }

    [[nodiscard]] bool Load(const std::string& authority,const Value& value) {
        const auto* rows=std::get_if<Value::Array>(&value.data);
        if (!rows) return false;
        AuthoringClasses result;
        for (const auto& row:*rows) {
            const auto* source=core::Member(row,"declaration");
            const auto* ref=core::Member(row,"reference");
            core::CommonResourceRef operation;
            if (!source || !ref || !core::common_detail::ReadStruct(row,"operation",operation)) return false;
            std::string reason;
            const auto stored=result.Publish(authority,*source,operation,reason);
            Ref actual;
            if (!stored || !kernel::definition_detail::Parse(*ref,actual) || actual!=result.ordered_.back().ref) return false;
        }
        *this=std::move(result);
        return true;
    }
};

} // namespace worldloom::package
