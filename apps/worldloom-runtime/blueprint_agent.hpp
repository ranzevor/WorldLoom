#pragma once

#include "player_runtime.hpp"

#include <string>

namespace worldloom::apps::blueprint_agent {

struct Role {
    std::string id;
    core::u64 actor{};
    bool agent_allowed{};

    [[nodiscard]] bool Joined() const { return !id.empty(); }
    [[nodiscard]] bool Matches(const core::Value& view, bool companion) const;
    [[nodiscard]] bool Seated(const RuntimeWorld& world, const core::CommonPrincipalRef& principal,
                              bool companion) const;
    bool operator==(const Role&) const = default;
};

[[nodiscard]] Role AssignedRole(const RuntimeWorld& world, const core::CommonPrincipalRef& principal,
                                bool companion);

// The result names a single action. The live host binds the actor and checks
// the role, revision and rule again before committing anything.
[[nodiscard]] ServiceResult Decide(const core::Value& request);

} // namespace worldloom::apps::blueprint_agent
