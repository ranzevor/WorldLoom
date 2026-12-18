#pragma once

#include <worldloom/core/math.hpp>
#include "value.hpp"
#include <worldloom/package/native_extensions.hpp>
#include <worldloom/external/world_stream_protocol.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/sensory/acoustic_decay.hpp>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <set>

namespace worldloom::apps {

struct RuntimeWorld;
struct ServiceResult {
    int status{};
    core::Value body;
    std::string error, code;
};
struct CompanionPass;

struct LivePose {
    core::u64 conn_id{};
    core::float3 pos{};
    core::f32 yaw{};
    core::u32 last_acked_input_seq{};
};

class MotionDriver {
public:
    virtual ~MotionDriver() = default;
    [[nodiscard]] virtual std::unique_ptr<MotionDriver> Clone() const=0;
    virtual void AttachOrSyncActor(core::u64,core::u64,bool,const kernel::WorldSnapshot&,core::u64)=0;
    virtual void DetachActor(core::u64)=0;
    virtual void ClearInput(core::u64)=0;
    virtual void RefreshActor(core::u64,const kernel::WorldSnapshot&,core::u64)=0;
    [[nodiscard]] virtual const LivePose* FindActor(core::u64) const noexcept=0;
    [[nodiscard]] virtual bool EnqueueValidatedInput(core::u64,core::u64,const external::WorldStreamClientInput&)=0;
    virtual void Step(core::f32,const package::IWorldSpatialProjectionAdapter*)=0;
    virtual void Sync(const kernel::WorldSnapshot&,const package::PackageContext&)=0;
    [[nodiscard]] virtual external::WorldStreamPoseSnapshot BuildPoseSnapshot(core::u64,core::u64) const=0;
    [[nodiscard]] virtual bool FlushActorPoseToRuntime(core::u64,kernel::WorldRuntime&,core::u64)=0;
    virtual std::size_t FlushScheduled(kernel::WorldRuntime&,core::u64)=0;
    virtual std::size_t FlushAllDirtyPosesToRuntime(kernel::WorldRuntime&,core::u64)=0;
    [[nodiscard]] virtual bool HasPendingPoses(const kernel::WorldRuntime&) const=0;
    [[nodiscard]] virtual core::u64 TotalKinematicSteps() const noexcept=0;
    [[nodiscard]] virtual core::u64 TotalCausalFlushes() const noexcept=0;
    [[nodiscard]] virtual std::size_t ActiveActorCount() const noexcept=0;
};

struct StreamPolicy {
    external::WorldAoiSchemaConfig schema{};
    std::set<core::u32> hidden_fields,personal_fields;
    std::set<kernel::RelationTypeKey> ownership;
    core::u64 owner_role{},dependent_role{};
    enum class Visibility { Public, Hidden, Owned, Proximity };
    Visibility (*visibility)(const kernel::EntityState&){};
    core::f64 radius{};
    core::f64 offset{};
};

struct InputFrame {
    std::uint64_t conn_id{};
    external::WorldStreamFrameType type{external::WorldStreamFrameType::CLIENT_INPUT_CMD};
    external::WorldStreamClientInput input{};
    external::WorldStreamSpatialAction spatial{};
    external::WorldStreamContainerAction container{};
    external::WorldStreamDeliveryAck ack{};
};

struct SoundProfile {
    sensory::SoundCategory category;
    std::pair<core::f32,core::u16> signal;
};
// A world can have no continuous motion at all. Copying a session for an
// authoring branch must also isolate pending input and uncommitted poses.
class MotionSession {
    std::unique_ptr<MotionDriver> active_;
public:
    MotionSession()=default;
    MotionSession(const MotionSession& other):active_(other.active_?other.active_->Clone():nullptr){}
    MotionSession& operator=(const MotionSession& other) {
        if (&other!=this) active_=other.active_?other.active_->Clone():nullptr;
        return *this;
    }
    MotionSession(MotionSession&&) noexcept=default;
    MotionSession& operator=(MotionSession&&) noexcept=default;
    void Bind(std::unique_ptr<MotionDriver> next) {active_=std::move(next);}
    [[nodiscard]] const MotionDriver* Get() const {return active_.get();}
    [[nodiscard]] MotionDriver* Get() {return active_.get();}
    [[nodiscard]] const LivePose* FindActor(core::u64 actor) const {return active_?active_->FindActor(actor):nullptr;}
    void DetachActor(core::u64 actor) {if (active_) active_->DetachActor(actor);}
    [[nodiscard]] bool HasPendingPoses(const kernel::WorldRuntime& rt) const {return active_ && active_->HasPendingPoses(rt);}
    [[nodiscard]] bool FlushActorPoseToRuntime(core::u64 id,kernel::WorldRuntime& rt,core::u64 now) {
        return active_ && active_->FlushActorPoseToRuntime(id,rt,now);
    }
    std::size_t FlushAllDirtyPosesToRuntime(kernel::WorldRuntime& rt,core::u64 now) {
        return active_?active_->FlushAllDirtyPosesToRuntime(rt,now):0;
    }
    [[nodiscard]] core::u64 TotalKinematicSteps() const noexcept {return active_?active_->TotalKinematicSteps():0;}
    [[nodiscard]] core::u64 TotalCausalFlushes() const noexcept {return active_?active_->TotalCausalFlushes():0;}
    [[nodiscard]] std::size_t ActiveActorCount() const noexcept {return active_?active_->ActiveActorCount():0;}
};
struct AgentTask {
    std::shared_ptr<CompanionPass> ticket;
    std::string request;
    core::u64 connection{};
    bool takeover{};
    core::u64 dispatched{},evaluations{},replans{};
    std::shared_ptr<std::atomic_bool> signal;
    std::atomic_bool& cancelled;

    explicit AgentTask(std::shared_ptr<std::atomic_bool> flag)
        :signal(flag?std::move(flag):std::make_shared<std::atomic_bool>(false)),cancelled(*signal){}
    AgentTask(const AgentTask&)=delete;
    AgentTask& operator=(const AgentTask&)=delete;
};

using AgentReply=std::function<ServiceResult(std::string,core::Value::Object)>;
struct AgentTurn {
    RuntimeWorld*& session;
    std::unique_lock<std::mutex>& lock;
    const core::Value& request;
    const std::string& owner;
    const std::string& partner;
    const std::string& op;
    const std::string& key;
    const std::string& lease;
    bool takeover;
    core::u64 replans;
    core::u64& connection;
    std::function<std::string()> active_lease;
    std::function<bool()> available;
    std::function<void()> cancel;
    std::function<std::shared_ptr<AgentTask>()> start;
    std::function<ServiceResult()> observe;
    std::function<ServiceResult(const core::Value&,const std::string&)> send;
    std::function<void(const core::Value::Array&)> progress;
    AgentReply result;
};
class ParticipantActions {
public:
    virtual ~ParticipantActions()=default;
    virtual void Observe(const RuntimeWorld&,const std::string&,const std::string&)=0;
    [[nodiscard]] virtual kernel::PersistentIdentity Identity(bool owner) const=0;
    virtual void Describe(const RuntimeWorld*,bool owner,core::Value::Object&) const=0;
    virtual bool Accepts(const RuntimeWorld&,bool owner,const core::Value& goal,std::string& issue) const=0;
    virtual ServiceResult Query(RuntimeWorld&,const core::Value&,bool owner,
        std::shared_ptr<std::atomic_bool>,const AgentReply&) const=0;
    virtual ServiceResult Execute(AgentTurn)=0;
};

struct AgentContract {
    core::Value action,goal;
    core::Value::Object outputs;
    std::string guide;
};

struct PlayExtension {
    std::string_view id;
    std::unique_ptr<MotionDriver> (*motion)();
    std::unique_ptr<ParticipantActions> (*agent)();
    StreamPolicy stream;
    bool (*decode)(const RuntimeWorld&,const InputFrame&,std::string_view,kernel::ActionRequest&);
    SoundProfile (*sound)(std::string_view);
    std::map<std::string,std::string,std::less<>> presenters;
    AgentContract (*protocol)();
};
} // namespace worldloom::apps
