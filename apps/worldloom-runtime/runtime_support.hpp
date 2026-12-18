#pragma once
#include "player_runtime.hpp"
#include <worldloom/core/service_operations.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <stdexcept>

namespace worldloom::apps::blueprint_play { struct Role; class Perception; }

namespace worldloom::apps::runtime_detail {

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;
class HostPersistenceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

[[nodiscard]] Value MakeDecimalI64(std::int64_t val);
[[nodiscard]] Value MakeDecimalU64(std::uint64_t val);
[[nodiscard]] Value MakeDecimalF64(double val);
[[nodiscard]] JsonLimits HostJsonLimits();
[[nodiscard]] std::string SerializeCompactJson(const Value& v);
void UpsertField(Value::Object& obj, std::string_view key, Value val);
[[nodiscard]] bool ParseBodyJson(std::string_view raw, Value& out_doc);
[[nodiscard]] external::WorldHttpApiResponse JsonResponse(int status, const Value& payload);
[[nodiscard]] external::WorldHttpApiResponse ErrorResponse(
    int status,
    std::string_view message,
    std::string_view code = "bad_request",
    const Value* details = nullptr
);
[[nodiscard]] std::string UrlDecode(std::string_view raw);
[[nodiscard]] std::string QueryParam(std::string_view query, std::string_view target);
[[nodiscard]] bool ReadInt64(const Value& obj, std::string_view key, std::int64_t& out);
[[nodiscard]] bool ReadU64Any(const Value& obj, std::string_view key, std::uint64_t& out);
[[nodiscard]] std::string SanitizeId(std::string_view raw);
[[nodiscard]] std::string ActionStateName(ActionState st);
[[nodiscard]] ActionState ParseActionStateName(std::string_view name, ActionState fallback = ActionState::COMPLETED);
[[nodiscard]] std::string NewPlayerCredential();
[[nodiscard]] std::string GenerateBootstrapToken(std::string_view prefix);
[[nodiscard]] std::string MaskTokenHint(std::string_view token);
[[nodiscard]] const HostRuleSpec* TimedRule(const RuntimeWorld& world,RuleId rule);
[[nodiscard]] Value PendingActions(const RuntimeWorld& world,std::optional<u64> actor=std::nullopt,
                                   const std::vector<RuleId>* allowed=nullptr,const blueprint_play::Perception* sight=nullptr);
using CompletionSink=std::function<void(const WorldSnapshot&,const WorldSnapshot&,const ActiveLongAction&,const ActionReceipt&)>;
[[nodiscard]] bool SettleDue(RuntimeWorld& world,std::string& reason,const CompletionSink& sink={});
[[nodiscard]] ActionReceipt SubmitSessionAction(RuntimeWorld& sess, const ActionRequest& req);
[[nodiscard]] bool MatchWorldSubpath(
    std::string_view path,
    std::string_view suffix,
    std::string& out_world_key
);
[[nodiscard]] core::u64 NowMonotonicMs() noexcept;
[[nodiscard]] bool BindPackageInstance(RuntimeWorld& sess, const LoadedWorldPackage& pkg,
                         package::WorldPackageInstantiationResult instance,std::string& error);
[[nodiscard]] bool RestorePackageInstance(const package::WorldPackageLoader& loader, RuntimeWorld& sess,
                                          const WorldCheckpoint& checkpoint, std::string& error,
                                          bool rotate_store = false);
[[nodiscard]] bool EncodeObjectAction(const RuntimeWorld& world,RuleId id,PersistentIdentity target,
                                      const Value* args,std::string& body,std::string& error);
[[nodiscard]] std::string EncodePackageOpParams(std::string_view raw_json);
[[nodiscard]] PersistentIdentity FindPlayerEntityByName(
    const RuntimeWorld& world,
    const WorldSnapshot& snap,
    std::string_view name
);
void RestrictParticipantSnapshot(WorldSnapshot& snap, const RuntimeWorld& session, PersistentIdentity observer,
                                 const blueprint_play::Role* role=nullptr);
[[nodiscard]] bool IsObserverPackage(const RuntimeWorld& session, const WorldPackageLoader& loader);
struct PackageTickResult {
    bool advanced{};
    ActionId last_action{};
    RuleId last_rule{};
    std::string error;
};
[[nodiscard]] PackageTickResult AdvancePackageTickLocked(
        RuntimeWorld& sess, std::map<RuleId,u64>& rule_ns, std::map<RuleId,u64>& rule_calls, u64& failures,
        const std::string& initiator="world-clock");
void CompactPackageHistoryLocked(RuntimeWorld& sess, Revision revision);
// Keep the original pages until the action has settled. Even a row omitted from
// the simulation view can change, or become visible through a new relation.
class SessionActionBoundary {
    WorldRuntime& runtime_;
    PartitionedWorldSnapshot original_;
    const kernel::SnapshotEntityFilter& filter_;

public:
    WorldSnapshot before;

    explicit SessionActionBoundary(RuntimeWorld& sess, bool require_full = false)
        : runtime_(*sess.ActiveRuntime()),filter_(sess.SnapshotFilter()) {
        const bool generic = sess.generic_shared && sess.projection &&
            sess.generic_shared->projection.get() == sess.projection.get() &&
            sess.generic_shared->capability_router.ReadsOnlyActiveEntities();
        before = generic && !require_full
            ? runtime_.FilteredSnapshotWithPartitions(filter_, original_)
            : runtime_.Snapshot();
    }

    [[nodiscard]] WorldSnapshot After() {
        if (!original_.address.IsValid()) return runtime_.Snapshot();
        PartitionedWorldSnapshot current;
        auto after = runtime_.FilteredSnapshotWithPartitions(filter_, current);
        for (const auto& [pid, chunk] : current.partitions) {
            const auto old = original_.partitions.find(pid);
            if (!chunk || (old != original_.partitions.end() && old->second == chunk)) continue;
            chunk->ForEachEntity([&](const EntityState& row) {
                if (after.entities.contains(row.identity)) return;
                const auto* prior = original_.FindEntity(pid, row.identity);
                if (!prior || row.fields != prior->fields)
                    after.entities.emplace(row.identity, row);
            });
        }
        for (const auto& [id, row] : after.entities) {
            (void)row;
            if (before.entities.contains(id)) continue;
            if (const auto* previous = original_.FindEntity(id)) before.entities.emplace(id, *previous);
        }
        return after;
    }
};

[[nodiscard]] bool ValidPlayerName(std::string_view name);
} // namespace worldloom::apps::runtime_detail
