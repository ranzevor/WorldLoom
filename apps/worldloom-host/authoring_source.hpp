#pragma once

#include "host_app.hpp"

namespace worldloom::apps::authoring_source {

// ResolveWorld includes confirmed edits. ResolveOriginal deliberately returns
// only the immutable release or the installed, pinned package's initial state.
[[nodiscard]] bool ResolveWorld(const HostedWorldSession& world,
    const package::AuthoringWorkbenchService& workbench, const package::WorldPackageLoader& loader,
    core::Value& content, std::string& error);
[[nodiscard]] bool ResolveOriginal(const HostedWorldSession& world,
    const package::AuthoringWorkbenchService& workbench, const package::WorldPackageLoader& loader,
    core::Value& content, std::string& error);
[[nodiscard]] bool ToProposal(const core::Value& content, core::Value& proposal, std::string& error);
[[nodiscard]] bool ApplyEdits(core::Value& content, const core::Value::Array& edits, std::string& error);

} // namespace worldloom::apps::authoring_source
