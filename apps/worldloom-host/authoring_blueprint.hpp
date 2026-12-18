#pragma once

#include <worldloom/core/value.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace worldloom::apps::authoring_blueprint {

struct RuleNumbers {
    std::uint64_t advance{};
    std::map<std::string,std::uint64_t> actions;
    std::string error;
};

[[nodiscard]] RuleNumbers ResolveRuleNumbers(const core::Value& proposal);
[[nodiscard]] core::Value Schema();
[[nodiscard]] core::Value ComputationSchema(bool action=false);
[[nodiscard]] bool Compile(const core::Value& proposal, core::Value& content, std::string& error);

} // namespace worldloom::apps::authoring_blueprint
