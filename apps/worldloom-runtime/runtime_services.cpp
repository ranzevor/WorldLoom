#include "runtime_services.hpp"

namespace worldloom::apps::sdk {
template<class T,class Session>
T Access(Session& s) {
    return {s.ActiveRuntime(),s.definition_session,s.generic_shared,s.projection,s.kinematics,
        s.native_extensions,s.world_key,s.next_action_req_seq,s.extension_schedule,s.SnapshotFilter()};
}
package::native::Service RuntimeService() noexcept {
    static const RuntimeServicesV1 api{
        RuntimeServicesV1::LocalLayout(),
        &Access<View,const RuntimeWorld>,
        &Access<Edit,RuntimeWorld>,
        &runtime_detail::MakeDecimalI64,
        &runtime_detail::MakeDecimalU64,
        &runtime_detail::SerializeCompactJson,
        &runtime_detail::EncodePackageOpParams,
        &runtime_detail::ReadU64Any,
        &runtime_detail::UpsertField,
        &runtime_detail::JsonResponse,
        &runtime_detail::ErrorResponse,
        &runtime_detail::NowMonotonicMs,
        &runtime_detail::FindPlayerEntityByName,
        &runtime_detail::SubmitSessionAction
    };
    return package::native::Provide("host","runtime.v1",api);
}
} // namespace worldloom::apps::sdk
