#pragma once

#include <worldloom/core/value.hpp>
#include <atomic>
#include <functional>
#include <string_view>
#include <string>

namespace worldloom::apps::authoring {

struct ComputationPlan {
    core::Value proposal;
    core::Value::Array operations;
    core::Value::Array dependencies;
    core::Value::Array revisions;
};

// The planner owns its private working definition throughout resolution.
// Nothing outside it is mutated if an input, model or dependency is ambiguous.
using ResolveModel=std::function<const core::Value*(std::string_view)>;
[[nodiscard]] bool ResolveDefinition(core::Value& model,const ResolveModel& lookup,std::string& error);
[[nodiscard]] bool DefineObjects(const core::Value& seed,ComputationPlan& result,std::string& error,const core::Value& classes);
[[nodiscard]] bool SynthesizeModel(core::Value& spec,const std::atomic_bool& cancelled,
                                   core::Value& details,std::string& digest,std::string& error,
                                   const core::Value::Array& library);
[[nodiscard]] bool PlanDefinition(const core::Value& request,core::Value::Array library,
                                   const std::atomic_bool& cancelled,ComputationPlan& result,
                                   std::string& error,const core::Value::Array& graphs,const core::Value& classes=core::Value{});
[[nodiscard]] bool CreateCommission(const core::Value& request,const core::Value& proposal,
                                     const core::Value::Array& library,const core::Value& boundary,
                                     std::string_view base_id,const std::atomic_bool& cancelled,
                                     core::Value::Array& program,core::Value::Array& decisions,std::string& error);
[[nodiscard]] core::Value PlanningContract();

} // namespace worldloom::apps::authoring
