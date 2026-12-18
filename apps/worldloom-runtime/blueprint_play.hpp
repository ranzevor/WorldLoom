#pragma once

#include "player_runtime.hpp"
#include "computation.hpp"

namespace worldloom::apps::blueprint_play {

struct Vision {
    bool scheduled{};
    std::string scope, links{"self"}, direction{"both"}, label, metric{"plane"};
    core::u32 x{},y{},z{},hops{1};
    double distance{},radius{1.0},width{},height{};
    std::set<core::u64> objects;
    std::optional<std::set<core::u32>> fields;
    std::optional<std::set<std::string>> layers;
};

struct Condition {
    core::u64 entity{};
    core::u32 field{};
    std::string op;
    kernel::PropertyValue value{};
};

struct KnowledgeCondition {
    core::u64 entity{};
    core::u32 field{};
    std::string state;
    double confidence{};
    std::optional<Condition> comparison;
};

struct Knowledge {
    struct Channel {
        std::string id,title,from_role;
        kernel::RuleId rule{},reply_rule{};
        core::u64 subject{};
        core::u32 field{};
        core::f32 trust{1.f};
        bool relay{};
        bool addressed{true};
    };
    core::f32 confidence{1.f},decay{};
    std::optional<core::u64> valid_for,retain_for;
    core::u64 max_facts{},max_events{256};
    bool on_sight{};
    std::vector<Channel> channels;
};

struct Directive {
    std::string id,title;
    std::vector<Condition> triggers;
    std::vector<computation::Probe> readings;
    std::vector<KnowledgeCondition> knowledge;
    chronology::Schedule schedule{};
    std::optional<bool> skip_blocked;
    core::Value goal;
};

struct Autonomy {
    struct Signal {
        kernel::RuleId rule{};
        std::string phase,participant;
    };
    std::vector<Signal> after;
    bool on_clock{true};
    chronology::Schedule schedule{};
    core::u64 budget{2048};
    bool skip_blocked{},wait_for_completion{true};
};

struct Role {
    std::string id, title;
    core::u64 actor{};
    bool shared{}, player_allowed{}, agent_allowed{};
    std::vector<kernel::RuleId> rules;
    bool remember_actions{};
    std::set<core::u32> observed_fields{};
    std::optional<Vision> vision;
    std::optional<Knowledge> knowledge;
    std::string memory_scope;
    std::vector<Directive> directives;
    std::optional<Autonomy> autonomy;
};

struct Parameter {
    std::string label;
    core::i64 min{}, max{};
};

struct Action {
    std::string description;
    std::vector<core::u64> targets;
    std::optional<Parameter> parameter;
    std::vector<Condition> conditions;
};

struct Ending {
    std::string title, outcome;
    std::vector<Condition> conditions;
};

struct Scene {
    std::string title, text;
    std::vector<Condition> conditions;
};

struct Arbitration {
    std::string mode, prefer;
    std::vector<std::string> order;
    std::set<kernel::RuleId> rules;
    core::u64 votes{};
    bool separate_seats{};
    [[nodiscard]] bool Includes(kernel::RuleId rule) const {
        return rules.empty() || rules.contains(rule);
    }
};

struct Definition {
    core::Value source;
    std::string objective;
    std::vector<Role> roles;
    std::map<core::u64,Arbitration> controls;
    std::map<kernel::RuleId,Action> actions;
    std::vector<Scene> scenes;
    std::vector<Ending> endings;
    kernel::RuleId restart{};
    bool hide_unavailable{};
    std::string initiative{"declared"};
    core::u32 priority_field{};
    bool common_boundary{},reactive{};
    bool descending{true};

    [[nodiscard]] const Role* Find(std::string_view id) const;
};

class Perception {
public:
    Perception(const RuntimeWorld& world,const kernel::WorldSnapshot& state,const Role* role);
    [[nodiscard]] bool Entity(core::u64 id) const noexcept { return !objects_ || objects_->contains(id); }
    [[nodiscard]] bool Field(core::u32 id) const noexcept {
        return !closed_ && (!vision_ || !vision_->fields || vision_->fields->contains(id));
    }
    [[nodiscard]] bool Scheduled() const noexcept;
    [[nodiscard]] bool Link(core::u64 from,core::u64 to,std::string_view label) const noexcept;
    [[nodiscard]] computation::LayerAccess Layers(const RuntimeWorld& world) const;
private:
    const Vision* vision_{};
    core::u64 actor_{};
    bool closed_{},unseated_{};
    std::optional<std::set<core::u64>> objects_;
};

[[nodiscard]] const Role* ObserverRole(const RuntimeWorld& world,const core::CommonPrincipalRef& principal,
                                        bool companion=false);
[[nodiscard]] std::string RelationLabel(const RuntimeWorld& world,const kernel::RelationFact& fact);
[[nodiscard]] inline bool Autonomous(const RuntimeWorld& world,core::u64 actor) {
    if (world.gameplay) for (const auto& role:world.gameplay->roles)
        if (role.actor==actor && role.autonomy) return true;
    return false;
}
[[nodiscard]] bool RunRoleTurns(RuntimeWorld& world,std::string& error,const std::atomic_bool* cancelled=nullptr,bool clock_step=true);
[[nodiscard]] core::Value RoleActivity(const RuntimeWorld& world);
void NoticeOpening(RuntimeWorld& world);
void Remember(RuntimeWorld& world,const kernel::WorldSnapshot& snapshot,const HostEventAuditRecord& event);
[[nodiscard]] core::Value Recall(const RuntimeWorld& world,const Role& role,kernel::WorldTime time,
                                 std::size_t limit=16);
[[nodiscard]] ServiceResult Retrieve(const RuntimeWorld& world,const Role& role,const core::Value& query);
[[nodiscard]] bool GoalConditions(const core::Value& goal,const kernel::WorldSnapshot& view,
                                  const std::map<core::u32,HostFieldSchemaSpec>& fields,
                                  std::vector<Condition>& conditions,std::string& error);
[[nodiscard]] bool PinReply(const RuntimeWorld& world,const std::string& role_id,core::Value& goal);
struct DirectiveTurn {
    std::string id,title;
    core::Value goal;
    core::u64 allowance{32000000};
};
using DirectiveSearch=std::function<ServiceResult(const core::Value&)>;
[[nodiscard]] ServiceResult SelectDirective(const core::Value& visible,std::string_view wanted,core::u64& evaluations,
    const std::map<std::string,core::u64>& costs,DirectiveTurn& chosen,const DirectiveSearch& decide);

using GoalSearch=std::function<ServiceResult(const std::atomic_bool&)>;
[[nodiscard]] GoalSearch PrepareSearch(const RuntimeWorld& world, const std::string& role_id,
                                       const core::Value& options, const core::Value& choices,bool observation_only=false);
[[nodiscard]] bool NeedsParameter(const HostRuleSpec& rule);
[[nodiscard]] bool UsesTarget(const HostRuleSpec& rule);
[[nodiscard]] bool IsPlayableAction(const HostRuleSpec& rule);
[[nodiscard]] bool IsImmediateAction(const HostRuleSpec& rule);
[[nodiscard]] core::Value Schema(bool numeric_ids = false);
[[nodiscard]] bool Compile(const core::Value* data, BlueprintDescriptor& bp,
                           const RuntimeWorld* migration, std::string& error);
[[nodiscard]] core::Value ApplicationSchema();
[[nodiscard]] bool BindApplication(const core::Value* source,BlueprintDescriptor& bp,
                                   const RuntimeWorld* current,std::string& error);
[[nodiscard]] core::Value ApplicationFor(const RuntimeWorld& world,const Role* role,const Perception& sight);
[[nodiscard]] core::Value ViewSchema();
[[nodiscard]] bool ReadViews(const core::Value* views,BlueprintDescriptor& bp,
                              const RuntimeWorld* current,std::string& error);
void CaptureFeedback(RuntimeWorld& world,const kernel::WorldSnapshot& before,const kernel::WorldSnapshot& after,
                     const HostEventAuditRecord& event);
[[nodiscard]] core::Value FeedbackFor(const RuntimeWorld& world,const Role* observer,const Perception& sight);
[[nodiscard]] core::Value ViewsFor(const RuntimeWorld& world,const Role* role,const Perception& sight);
void Save(const RuntimeWorld& world, core::Value::Object& destination);
[[nodiscard]] bool Restore(RuntimeWorld& world, const core::Value& entry, std::string& error);
[[nodiscard]] kernel::PersistentIdentity Observer(const RuntimeWorld& world,
                                                const core::CommonPrincipalRef& principal);
[[nodiscard]] bool ExposesActor(const BlueprintDescriptor& bp, core::u64 actor);

} // namespace worldloom::apps::blueprint_play
