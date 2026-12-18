#pragma once
#include "scalar.hpp"
#include <worldloom/package/native_api.hpp>

namespace worldloom::apps::computation {
// The module publishes callable tables. Port names, documentation and types
// come from the release manifest and can be browsed without executing it.
struct Provider {
    using Scalar=kernel::PropertyValue;
    using Function=bool (*)(std::span<const Scalar>,Scalar&,std::string&);
    std::size_t arity{};
    bool (*evaluate)(std::span<const core::i32>,core::i32&,std::string&){};
    Function scalar{};
};

} // namespace worldloom::apps::computation
