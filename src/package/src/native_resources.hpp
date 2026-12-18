#pragma once
#include <worldloom/package/native_extensions.hpp>
#include <worldloom/sdk/v1/resources.hpp>

namespace worldloom::package::native {
struct ResourcePack;
[[nodiscard]] bool AttachResources(const Release& release,std::shared_ptr<ResourcePack>& pack,
                                    std::vector<Service>& imports,std::string& error);
} // namespace worldloom::package::native
