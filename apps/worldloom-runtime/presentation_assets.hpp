#pragma once

#include <worldloom/sdk/v1/play.hpp>
#include <worldloom/core/common_schema.hpp>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/package/native_extensions.hpp>

namespace worldloom::apps::presentation {
namespace native=package::native;
inline constexpr std::string_view base="extensions/";
inline constexpr std::string_view objects="engine_generic.js";

inline std::string Entry(const PlayExtension& adapter,const core::Value& renderer,const native::Dependencies& bound) {
    std::string id;
    if (!bound || !core::common_detail::ReadString(renderer,"presenter",id)) return {};
    const auto* owner=bound->Owner("play",adapter.id);
    const auto found=adapter.presenters.find(id);
    if (!owner || found==adapter.presenters.end()) return {};
    const auto* files=core::Member(owner->manifest,"client");
    if (!files || !core::Member(*files,found->second)) return {};
    return std::string(base)+owner->Route()+"/"+found->second;
}

// Only the extensions bound to this work can advertise entry points.
inline core::Value Surfaces(const native::Dependencies& bound) {
    core::Value::Array available;
    if (bound) for (const auto& module:bound->releases) {
        const auto* files=core::Member(module.manifest,"client");
        const auto* rows=core::Member(module.manifest,"surfaces");
        const auto* table=rows?std::get_if<core::Value::Object>(&rows->data):nullptr;
        if (!files || !table) continue;
        for (const auto& [name,record]:*table) {
            std::string path,api;
            if (!core::common_detail::ReadString(record,"api",api) || api!="worldloom.surface/1" ||
                !core::common_detail::ReadString(record,"module",path) || !core::Member(*files,path) ||
                path.find("..")!=path.npos || !path.ends_with(".js")) continue;
            available.emplace_back(core::Value::Object{{"extension",core::Value(module.Route())},
                {"api",core::Value(api)},{"id",core::Value(name)},{"module",core::Value(path)}});
        }
    }
    return core::Value(std::move(available));
}

inline std::vector<std::string> Editors(const native::Catalog& catalog) {
    std::vector<std::string> entries;
    for (const auto& module:catalog.AssetOwners()) {
        const auto* files=core::Member(module.manifest,"editor");
        if (files && core::Member(*files,"index.js")) entries.push_back(module.Route());
    }
    return entries;
}

inline void Mount(external::WorldHttpWsServer& server,const std::filesystem::path& client,bool editors,
                  std::shared_ptr<native::Catalog> catalog,native::Dependencies selected={}) {
    const auto attach=[&](const char* prefix,const char* group) {
        server.AddAssetSource(prefix,[catalog,selected,group,editors](std::string_view path,std::string& bytes) {
            const auto slash=path.find('/');
            if (slash==path.npos) return false;
            const auto route=path.substr(0,slash),name=path.substr(slash+1);
            if (editors) {
                for (const auto& module:catalog->AssetOwners()) {
                    if (module.Route()==route) return module.ReadAsset(group,name,bytes);
                }
            } else if (selected) {
                for (const auto& module:selected->releases)
                    if (module.Route()==route) return module.ReadAsset(group,name,bytes);
            }
            return false;
        });
    };
    attach("/play/extensions/","client");
    if (editors) attach("/editors/","editor");
    server.AddStaticMount("/play",client);
}
} // namespace worldloom::apps::presentation
