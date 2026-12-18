#pragma once
#include <worldloom/sdk/v1/studio.hpp>

#include "authoring_package.hpp"
#include "host_app.hpp"

namespace worldloom::apps {

inline const StudioExtension* Editor(const package::native::Dependencies& binding,std::string_view id) {
    if (!binding || id.empty()) return nullptr;
    const auto* editor=binding->Find<StudioExtension>("studio",id);
    return editor && editor->id==id?editor:nullptr;
}
inline const StudioExtension* Editor(const package::LoadedWorldPackage* package) {
    return package?Editor(package->native_extensions,package->extension):nullptr;
}
inline const StudioExtension* Editor(const RuntimeWorld& world) {
    return world.generic_shared?Editor(world.native_extensions,world.generic_shared->extension):nullptr;
}

} // namespace worldloom::apps
