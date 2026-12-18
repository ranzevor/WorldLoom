#pragma once

#include "worldloom/core/json.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::core {

struct SchemaViolation {
    std::string instance_path{};
    std::string schema_path{};
    std::string keyword{};
    std::string message{};

    [[nodiscard]] bool operator==(const SchemaViolation&) const = default;
};

namespace schema_detail {

[[nodiscard]] const Value* ResolveJsonPointer(const Value& root, std::string_view ref);

} // namespace schema_detail

class JsonSchema {
public:
    [[nodiscard]] static bool Create(
        const Value& root_schema,
        JsonSchema& out,
        std::string* error = nullptr
    );

    [[nodiscard]] static bool CreateFromJson(
        std::string_view schema_json,
        JsonSchema& out,
        std::string* error = nullptr,
        JsonLimits limits = {64u, 131072u, 512u * 1024u, 65536u, 4096u}
    );

    [[nodiscard]] bool IsLoaded() const noexcept { return storage_ != nullptr; }

    [[nodiscard]] const Value* Root() const noexcept;

    [[nodiscard]] bool Validate(
        const Value& instance,
        SchemaViolation* first_violation = nullptr,
        std::vector<SchemaViolation>* all_violations = nullptr,
        std::size_t max_depth = 64u
    ) const;

    [[nodiscard]] bool ValidateRef(
        std::string_view schema_ref,
        const Value& instance,
        SchemaViolation* first_violation = nullptr,
        std::vector<SchemaViolation>* all_violations = nullptr,
        std::size_t max_depth = 64u
    ) const;

private:
    struct Storage;
    std::shared_ptr<Storage> storage_{};
};

} // namespace worldloom::core
