#pragma once
#include <worldloom/sdk/v1/pages.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/native_api.hpp>
#include <filesystem>
#include <functional>
#include <set>

namespace worldloom::apps::computation {struct LayerAccess;}

namespace worldloom::apps::pages {
void Open(std::filesystem::path writable,std::filesystem::path packaged={});
package::native::Service Service() noexcept;
bool Apply(std::string_view root,std::span<const sdk::PageDelta> changes,std::string& next,std::string& error);
bool Merge(std::string_view common,std::string_view local,std::string_view shared,std::string& next,std::string& error);
bool Read(const kernel::WorldSnapshot& snapshot,const core::Value& query,const computation::LayerAccess* visible,
          core::Value& result,std::string& error,std::string* binary);
core::Value Roots(const kernel::WorldSnapshot& snapshot);
void Collect(const core::Value& manifest,const std::function<void(const std::string&,std::string_view,const std::filesystem::path&)>& add);
} // namespace worldloom::apps::pages
