#pragma once
#include "computation.hpp"

namespace worldloom::apps::computation {
[[nodiscard]] bool IsWorkControl(const core::Value& query);
[[nodiscard]] bool ControlWork(const core::Value& query,std::string_view owner,std::string_view scope,
                               core::Value& result,std::string& error);
[[nodiscard]] bool ScheduledLayer(const Program& program,const kernel::WorldSnapshot& snapshot,
    const core::Value& query,const LayerAccess* visible,core::Value& result,std::string& error,
    const std::atomic_bool* cancelled,const chronology::Timeline* timeline,std::string* binary,
    std::string_view owner,std::string_view scope);
} // namespace worldloom::apps::computation
