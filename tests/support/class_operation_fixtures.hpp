#pragma once

#include "definition_runtime_fixtures.hpp"

namespace worldloom::tests {

inline narrative::ClassOperationConstraint CountConstraint(std::string subject, std::string minimum, std::string maximum) {
    narrative::ClassOperationConstraint result;
    result.field = {std::move(subject), "stats", "count"};
    result.type = "integer";
    result.unit = "count";
    result.minimum = core::Decimal{std::move(minimum)};
    result.maximum = core::Decimal{std::move(maximum)};
    return result;
}

inline narrative::ClassOperationContract CounterOperation(std::string eligibility_max = "20", std::string outcome_max = "20") {
    narrative::ClassOperationContract result;
    result.behavior = "increment";
    result.eligibility = {CountConstraint("actor", "0", std::move(eligibility_max))};
    result.outcomes = {CountConstraint("target", "0", std::move(outcome_max))};
    result.writes = {{"target", "stats", "count"}};
    return result;
}

struct OperationFixture : RuntimeFixture {
    kernel::VersionRef model, operation_schema;
    narrative::ClassField field;

    OperationFixture() {
        model = AddModel();
        assert(narrative::InstallClassOperationSchema(definitions.catalog, {"test", "schema", "operation-class"},
            definitions.catalog.Snapshot().Revision(), operation_schema) == kernel::DefinitionError::NONE);
        field = NumberField("3", "0", "20", "count");
        field.id = "count";
        field.type = "integer";
    }

    kernel::DefinitionBody ClassBody(std::string id, const std::vector<narrative::ClassOperationContract>& operations,
        std::vector<kernel::DefinitionDependency> parents = {}) const {
        return narrative::ClassOperationBody(operation_schema, definitions.semantics,
            {"test", "definition", std::move(id)}, {field}, {{"increment", model, action, 37, {}}}, operations, std::move(parents));
    }

    kernel::DefinitionLease Define(const narrative::ClassOperationContract& operation) {
        entity_class = definitions.Publish(ClassBody("operation-counter", {operation}));
        return PublishWorld(World(model));
    }

    worldloom::kernel::ActionRequest Request(std::uint64_t request_id = 1) const {
        worldloom::kernel::ActionRequest request;
        request.address = {501, 1};
        request.actor = {10}; request.target = {10}; request.rule_id = 37; request.request_id = request_id;
        return request;
    }
};

} // namespace worldloom::tests
