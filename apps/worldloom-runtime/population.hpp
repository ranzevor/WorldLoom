#pragma once
#include "chronology.hpp"
#include "relation_term.hpp"

#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/core/value.hpp>

#include <atomic>
#include <map>
#include <set>
#include <vector>
#include <string>
#include <optional>
#include <memory>

namespace worldloom::apps {
namespace computation { struct Program; class ActionFrame; }
struct HostRuleRuntimeBridge;
struct RuntimeWorld;

namespace population {

// The opening addresses objects by their one-based ordinal. Births have a
// disjoint identity range so later edits may still append opening objects.
inline constexpr core::u64 first_identity=core::u64{1}<<31u;
inline constexpr core::u64 serial_identity=core::u64{1}<<32u;
struct MemberSlot {
    core::u64 id{};
    std::string name;
};
inline constexpr core::u32 label_field=0xfffffff0u;
inline constexpr core::u32 category_field=0xfffffff1u;
inline constexpr core::u32 origin_field=0xfffffff2u;
inline constexpr core::u32 present_field=0xfffffff3u;

inline constexpr core::u32 cohort_field=0xfffffff4u;
inline constexpr core::u32 dormant_field=0xfffffff5u;
inline bool Internal(core::u32 id) noexcept {return id>=label_field && id<=dormant_field;}

inline bool Dormant(const kernel::EntityState& entity) {
    const auto pos=entity.fields.find(dormant_field);
    if (pos==entity.fields.end()) return false;
    const auto* value=std::get_if<bool>(&pos->second.StorageValue());
    return value && *value;
}

inline bool Generated(const kernel::EntityState& entity) {
    return entity.identity.value>=first_identity && entity.fields.contains(present_field) &&
        entity.fields.contains(category_field);
}

inline std::string BirthId(const kernel::EntityState& entity) {
    if (!Generated(entity)) return {};
    const auto& origin=entity.born;
    return std::to_string(origin.address.world_id)+"/"+std::to_string(origin.address.branch_id)+"/"+
        std::to_string(entity.identity.value)+"/"+std::to_string(origin.revision)+"/"+
        std::to_string(origin.action_id)+"/"+std::to_string(origin.event_id)+"/"+
        std::to_string(origin.definition_version)+"/"+std::to_string(origin.time);
}

inline bool Retired(const kernel::EntityState& entity) {
    if (!Generated(entity)) return false;
    const auto* alive=std::get_if<bool>(&entity.fields.at(present_field).StorageValue());
    return !alive || !*alive;
}

inline std::string Text(const kernel::EntityState& entity,core::u32 key) {
    const auto it=entity.fields.find(key);
    if (it!=entity.fields.end())
        if (const auto* value=std::get_if<std::string>(&it->second.StorageValue())) return *value;
    return {};
}

inline void Categories(const kernel::WorldSnapshot& snapshot,std::map<core::u64,std::string>& result) {
    for (auto it=snapshot.entities.lower_bound(kernel::PersistentIdentity{first_identity});
         it!=snapshot.entities.end();++it) {
        if (!Generated(it->second)) continue;
        if (Retired(it->second)) result.erase(it->first.value);
        else result.insert_or_assign(it->first.value,Text(it->second,category_field));
    }
}

struct Assignment {
    core::u32 field{},from{};
    std::string context;
    std::optional<core::Value> literal;
};

struct Pool {
    struct Resource {
        core::u32 aggregate{},individual{};
        std::optional<core::i64> amount;
        bool operator==(const Resource&) const=default;
    };
    std::string id;
    core::u32 remaining{},demand{},preserve{};
    core::u64 limit{64};
    std::vector<Resource> resources;
    [[nodiscard]] bool Compatible(const Pool& other) const {
        if (remaining!=other.remaining || resources.size()!=other.resources.size()) return false;
        for (const auto& item:resources) {
            bool found=false;
            for (const auto& target:other.resources)
                if (item.individual==target.individual && item.aggregate==target.aggregate) found=true;
            if (!found) return false;
        }
        return true;
    }
};

struct Resolution;
class Pairing;
struct Change {
    std::string opening;
    std::map<core::u64,MemberSlot> roster;
    std::string op,role,kind,name,category,relation,direction,on_links;
    RelationTerm term{};
    kernel::PersistentIdentity object{};
    core::u64 copies{1},capacity{};
    chronology::Schedule schedule{};
    core::u32 condition_field{};
    std::string comparison;
    core::Value condition;
    bool inherit{true},generated_only{};
    std::vector<Assignment> assignments;
    std::optional<Pool> pool;
    std::shared_ptr<const computation::Program> calculation;
    std::shared_ptr<const Resolution> resolution;
    std::shared_ptr<const Pairing> pairing;
    core::Value source;
};

[[nodiscard]] bool Bind(const core::Value& source,bool automatic,std::vector<Change>& changes,
                        bool& targeted,std::string& error);
[[nodiscard]] bool References(const std::vector<Change>& changes,const std::map<core::u32,std::string>& fields,
                              const std::set<core::u64>& entities,std::string& error);
[[nodiscard]] bool Parameterized(const std::vector<Change>& changes);
[[nodiscard]] bool Project(const std::vector<Change>& changes,bool clock_activation,const HostRuleRuntimeBridge& bridge,
                           const kernel::ActionSnapshot& snapshot,computation::ActionFrame& frame,chronology::Moment& clocks,
                           kernel::ActionEvaluation& effects,
                           core::Value::Array* trace,std::string& error);
[[nodiscard]] core::Value Lock(const std::vector<Change>& changes);
[[nodiscard]] core::Value Source(const std::vector<Change>& changes);
[[nodiscard]] bool DescribeResolution(const RuntimeWorld& world,const kernel::WorldSnapshot& snapshot,
                                      core::u64 entity,core::u64 rule,core::Value::Array& rows,std::string& error,
                                      const std::atomic_bool* cancelled=nullptr);
void Synchronize(RuntimeWorld& world,const kernel::WorldSnapshot& snapshot);

} // namespace population
} // namespace worldloom::apps
