#pragma once
#include <worldloom/sdk/v1/calculation.hpp>

#include <worldloom/core/types.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/package/native_extensions.hpp>

#include <span>
#include <string>

namespace worldloom::apps::computation {

[[nodiscard]] const Provider* ResolveProvider(const core::Value& row,std::string& implementation,
    package::native::Dependencies& owner,std::string& error);
[[nodiscard]] bool AcceptsDependencies(const core::Value& entry,const package::native::Dependencies& work);
void IncludeDependencies(core::Value::Object& entry,const core::Value& model,const package::native::Dependencies& work);
[[nodiscard]] core::Value::Array InstalledProviders();
} // namespace worldloom::apps::computation
