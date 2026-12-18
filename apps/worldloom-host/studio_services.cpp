#include "studio_services.hpp"

namespace worldloom::apps::sdk {
package::native::Service StudioService() noexcept {
    static const StudioServicesV1 api{
        StudioServicesV1::LocalLayout(),
        []{return std::make_shared<HostedWorldSession>();},
        [](HostedWorldSession& s)->RuntimeWorld& {return s;},
        [](const HostedWorldSession& s)->const RuntimeWorld& {return s;},
        [](RuntimeWorld& w,core::u64 id,narrative::EpistemicBeliefStore&& value){
            if (w.subsystems) w.subsystems->actor_beliefs[id]=std::move(value);
        },
        [](RuntimeWorld& w,core::u64 id,narrative::DynamicAgentMemoryStore&& value){
            if (w.subsystems) w.subsystems->actor_memories[id]=std::move(value);
        },
        &authoring_package::Supported,
        &authoring_package::Metadata,
        &authoring_pipeline::EditorValue,
        &authoring_pipeline::InteractiveRule,
        &authoring::ExactValue,
        &authoring::MatchOrCapture,
        &authoring_schema::Json,
        &WritePairDecision,
        &studio_detail::RetirePairDecision
    };
    return package::native::Provide("host","studio.v1",api);
}
} // namespace worldloom::apps::sdk
