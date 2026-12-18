#pragma once
#include "runtime.hpp"
#include "schema.hpp"
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/narrative/episodic_memory_store.hpp>
#include <worldloom/narrative/epistemic_belief_graph.hpp>

namespace worldloom::apps {
struct HostedWorldSession;
struct WorldOperation {
    HostedWorldSession& source;
    core::u64 actor;
    const std::string& participant;
    const core::Value& payload;
    const core::Value& request;
    const core::CommonPrincipalRef& principal;
    kernel::ActionReceipt* receipt;
    const std::filesystem::path& directory;
    std::atomic_bool& persistence_failed;
    std::function<HostedWorldSession*(const std::string&)> target;
    std::function<bool(const HostedWorldSession&)> allowed;
    std::function<void(HostedWorldSession&)> persist;
    std::function<bool(const kernel::WorldRuntime*)> bound;
    std::function<void(HostedWorldSession&,bool)> rebind;
    std::function<void(HostedWorldSession&,const kernel::WorldSnapshot&,const kernel::WorldSnapshot&)> delta;
    std::function<void(const std::string&)> record;
};

struct StudioExtension {
    std::string_view id;
    core::Value (*schema)(const package::LoadedWorldPackage&);
    core::Value (*metadata)(const package::LoadedWorldPackage&);
    void (*catalog)(const package::LoadedWorldPackage&,core::Value::Object&);
    bool (*adjust)(core::Value&,core::Value&);
    core::Value (*defaults)();
    bool (*patch)(core::Value&,const core::Value&,std::string&);
    bool (*open)(package::WorldPackageInstantiationResult&,const package::LoadedWorldPackage&,
                 const core::Value&,std::string&,core::Value*);
    bool (*edit)(HostedWorldSession&,const package::LoadedWorldPackage*,const kernel::WorldCheckpoint*,
                 const core::Value&,core::Value&,std::string&);
    bool (*expand)(const HostedWorldSession&,const package::LoadedWorldPackage&,const core::Value&,
                   const core::Value&,core::Value::Array&,std::string&);
    bool (*matches)(const HostedWorldSession&,const package::LoadedWorldPackage*,const core::Value&);
    void (*describe)(const HostedWorldSession&,const package::LoadedWorldPackage*,const core::Value&,core::Value::Object&);
    core::Value (*actors)(const kernel::WorldSnapshot&,core::u64,core::u64,core::u64,core::u64&);
    std::string_view actor_kind;
    void (*projected)(RuntimeWorld&,const kernel::WorldSnapshot&);
    external::WorldHttpApiResponse (*coordinate)(WorldOperation&);
};

namespace sdk {
struct StudioServicesV1 {
    using Layout=std::array<std::size_t,3>;
    static constexpr Layout LocalLayout() noexcept {
        return {sizeof(WorldOperation),sizeof(StudioExtension),sizeof(package::WorldPackageInstantiationResult)};
    }
    Layout layout;
    std::shared_ptr<HostedWorldSession> (*NewScene)();
    RuntimeWorld& (*Live)(HostedWorldSession&);
    const RuntimeWorld& (*Observe)(const HostedWorldSession&);
    void (*SetBeliefs)(RuntimeWorld&,core::u64,narrative::EpistemicBeliefStore&&);
    void (*SetMemories)(RuntimeWorld&,core::u64,narrative::DynamicAgentMemoryStore&&);
    bool (*Supported)(const package::LoadedWorldPackage&);
    core::Value (*Metadata)(const package::LoadedWorldPackage&);
    core::Value (*EditorValue)(const kernel::PropertyValue&);
    bool (*InteractiveRule)(const HostedWorldSession&,kernel::RuleId);
    core::Value (*ExactValue)(const kernel::PropertyValue&);
    bool (*MatchOrCapture)(core::Value&,core::Value,std::string&);
    std::string (*Json)(const core::Value&);
    core::AtomicFileWriteResult (*WritePairDecision)(const std::filesystem::path&,const kernel::WorldCheckpoint&,
        const kernel::WorldCheckpoint*,const core::Value&);
    bool (*RetirePairDecision)(const std::filesystem::path&);
};
} // namespace sdk
} // namespace worldloom::apps
