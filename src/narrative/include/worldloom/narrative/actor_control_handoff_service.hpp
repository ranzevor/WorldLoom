#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/value.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::narrative {

enum class ControlMode {
    EXCLUSIVE,
    COLLABORATIVE_PROPOSE_CONFIRM,
    ARBITRATED_PRIORITY
};

struct ActorControlBinding {
    std::string binding_id;
    std::uint64_t revision{};
    ControlMode mode{ControlMode::EXCLUSIVE};
    std::string controller_id;
    std::string proposer_id;
    std::vector<std::string> priority_order;
    std::set<std::uint64_t> rules;
    std::optional<std::int64_t> until;
    [[nodiscard]] bool Valid() const;
    [[nodiscard]] bool Accepts(std::uint64_t rule,std::int64_t time) const;
    [[nodiscard]] bool CanPropose(const std::string& subject) const;
    [[nodiscard]] core::Value Describe(bool identities) const;
};

struct HandoffPlanResult {
    bool ok{};
    std::string handoff_id;
    std::string idempotency_key;
    std::string from_controller;
    std::string to_controller;
    std::string old_binding_id;
    std::string new_binding_id;
    std::uint64_t new_revision{};
    std::uint64_t world_revision{};
    std::string disposition;
    std::vector<std::uint64_t> pending;
    std::optional<core::CommonServiceError> error;
};

struct ControlIntent {
    std::string id,source,binding,actor;
    std::uint64_t binding_revision{},world_revision{};
    core::Value action;
    [[nodiscard]] core::Value Describe(bool identities) const;
};

// Scoped to one live world and its branch. The host serializes decisions with
// world mutations. Only that world owns action execution and resource state.
class ActorControlHandoffService {
public:
    [[nodiscard]] const auto& Bindings() const noexcept {return actors_;}
    [[nodiscard]] std::optional<ActorControlBinding> GetControlBinding(const std::string& actor) const;
    [[nodiscard]] std::uint64_t Revision(const std::string& actor) const;
    [[nodiscard]] bool ValidateActorActionAuthority(const std::string& actor,const std::string& subject,
        const std::string& expected_binding,core::CommonServiceError* reason=nullptr) const;
    [[nodiscard]] HandoffPlanResult Replace(const std::string& actor,const std::string& expected_binding,
        std::uint64_t revision,std::optional<ActorControlBinding> replacement,const std::string& key,
        std::uint64_t boundary,std::string disposition,std::vector<std::uint64_t> pending);
    [[nodiscard]] std::vector<HandoffPlanResult> QueryHandoffHistory(const std::string& actor) const;
    [[nodiscard]] bool Propose(ControlIntent intent);
    [[nodiscard]] std::vector<ControlIntent> Intents(const std::string& actor,std::uint64_t boundary) const;
    [[nodiscard]] bool Remove(const std::string& id);
    void AdvanceBoundary(std::uint64_t boundary);
    void DiscardIntents();
    [[nodiscard]] core::Value SnapshotToValue() const;
    [[nodiscard]] bool RestoreFromValue(const core::Value& data);

private:
    std::map<std::string,ActorControlBinding> actors_;
    std::map<std::string,std::uint64_t> revisions_;
    std::map<std::string,std::vector<HandoffPlanResult>> history_;
    std::map<std::string,ControlIntent> intents_;
};

} // namespace worldloom::narrative
