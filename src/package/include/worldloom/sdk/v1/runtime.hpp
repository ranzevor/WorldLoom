#pragma once
#include "play.hpp"
#include <worldloom/core/common_schema.hpp>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <array>

namespace worldloom::apps::sdk {
// Borrowed views are only valid for the duration of the service call.
template<bool Mutable> struct SessionView {
    template<class T> using Ref=std::conditional_t<Mutable,T&,const T&>;
    using Engine=std::conditional_t<Mutable,kernel::WorldRuntime*,const kernel::WorldRuntime*>;
    Engine engine;
    Ref<std::unique_ptr<package::DefinitionRuntimeSession>> definition_session;
    Ref<std::shared_ptr<package::PackageContext>> generic_shared;
    Ref<std::shared_ptr<package::IWorldSpatialProjectionAdapter>> projection;
    Ref<MotionSession> kinematics;
    const package::native::Dependencies& native_extensions;
    const std::string& world_key;
    Ref<std::uint64_t> next_action_req_seq;
    const std::map<kernel::RuleId,std::pair<core::u64,core::u64>>& extension_schedule;
    const kernel::SnapshotEntityFilter& filter;
    [[nodiscard]] Engine ActiveRuntime() const {return engine;}
    [[nodiscard]] const kernel::SnapshotEntityFilter& SnapshotFilter() const {return filter;}
    [[nodiscard]] bool Interactive(kernel::RuleId id) const {
        return id && !extension_schedule.contains(id) && (!generic_shared ||
            (!generic_shared->author_operations.contains(id) && !generic_shared->coordinated_operations.contains(id)));
    }
};
using View=SessionView<false>;
using Edit=SessionView<true>;

struct RuntimeServicesV1 {
    using Layout=std::array<std::size_t,4>;
    static constexpr Layout LocalLayout() noexcept {
        return {sizeof(View),sizeof(Edit),sizeof(package::PackageAssembly),sizeof(PlayExtension)};
    }
    Layout layout;
    View (*Inspect)(const RuntimeWorld&);
    Edit (*Modify)(RuntimeWorld&);
    core::Value (*MakeDecimalI64)(std::int64_t);
    core::Value (*MakeDecimalU64)(std::uint64_t);
    std::string (*SerializeCompactJson)(const core::Value&);
    std::string (*EncodePackageOpParams)(std::string_view);
    bool (*ReadU64Any)(const core::Value&,std::string_view,std::uint64_t&);
    void (*UpsertField)(core::Value::Object&,std::string_view,core::Value);
    external::WorldHttpApiResponse (*JsonResponse)(int,const core::Value&);
    external::WorldHttpApiResponse (*ErrorResponse)(int,std::string_view,std::string_view,const core::Value*);
    core::u64 (*NowMonotonicMs)() noexcept;
    kernel::PersistentIdentity (*FindPlayerEntityByName)(const RuntimeWorld&,const kernel::WorldSnapshot&,std::string_view);
    kernel::ActionReceipt (*SubmitSessionAction)(RuntimeWorld&,const kernel::ActionRequest&);
    [[nodiscard]] external::WorldHttpApiResponse Failure(int status,std::string_view reason,
        std::string_view code="bad_request",const core::Value* details=nullptr) const {
        return ErrorResponse(status,reason,code,details);
    }
};
} // namespace worldloom::apps::sdk
