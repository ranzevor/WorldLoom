#include <worldloom/core/common_schema.hpp>

namespace worldloom::core {

Value CommonResourceRef::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "authority", Value{authority});
    common_detail::PutField(e, "kind", Value{kind});
    common_detail::PutField(e, "id", Value{id});
    return common_detail::MakeObject(std::move(e));
}

bool CommonResourceRef::FromValue(const Value& v, CommonResourceRef& out) {
    CommonResourceRef c;
    if (!common_detail::ReadString(v, "authority", c.authority) ||
        !common_detail::ReadString(v, "kind", c.kind) ||
        !common_detail::ReadString(v, "id", c.id)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonVersionRef::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "resource", resource.ToValue());
    common_detail::PutField(e, "version", Value{version});
    common_detail::PutField(e, "content_id", Value{content_id});
    return common_detail::MakeObject(std::move(e));
}

bool CommonVersionRef::FromValue(const Value& v, CommonVersionRef& out) {
    CommonVersionRef c;
    if (!common_detail::ReadStruct(v, "resource", c.resource) ||
        !common_detail::ReadString(v, "version", c.version) ||
        !common_detail::ReadString(v, "content_id", c.content_id)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonSnapshotRef::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "resource", resource.ToValue());
    common_detail::PutField(e, "revision", Value{revision});
    return common_detail::MakeObject(std::move(e));
}

bool CommonSnapshotRef::FromValue(const Value& v, CommonSnapshotRef& out) {
    CommonSnapshotRef c;
    if (!common_detail::ReadStruct(v, "resource", c.resource) ||
        !common_detail::ReadString(v, "revision", c.revision)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonPrincipalRef::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "authority", Value{authority});
    common_detail::PutField(e, "subject", Value{subject});
    return common_detail::MakeObject(std::move(e));
}

bool CommonPrincipalRef::FromValue(const Value& v, CommonPrincipalRef& out) {
    CommonPrincipalRef c;
    if (!common_detail::ReadString(v, "authority", c.authority) ||
        !common_detail::ReadString(v, "subject", c.subject)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonTypedValue::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "schema", schema.ToValue());
    common_detail::PutField(e, "value", value);
    return common_detail::MakeObject(std::move(e));
}

bool CommonTypedValue::FromValue(const Value& v, CommonTypedValue& out) {
    CommonTypedValue c;
    const Value* inner = Member(v, "value");
    if (inner == nullptr || !common_detail::ReadStruct(v, "schema", c.schema)) {
        return false;
    }
    c.value = *inner;
    out = std::move(c);
    return true;
}

Value CommonDependency::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "role", Value{role});
    common_detail::PutField(e, "reference", reference.ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonDependency::FromValue(const Value& v, CommonDependency& out) {
    CommonDependency c;
    if (!common_detail::ReadString(v, "role", c.role) ||
        !common_detail::ReadStruct(v, "reference", c.reference)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonScope::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "project", project.ToValue());
    if (world) common_detail::PutField(e, "world", world->ToValue());
    if (instance) common_detail::PutField(e, "instance", instance->ToValue());
    if (branch) common_detail::PutField(e, "branch", branch->ToValue());
    if (application_binding) common_detail::PutField(e, "application_binding", application_binding->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonScope::FromValue(const Value& v, CommonScope& out) {
    CommonScope c;
    if (!common_detail::ReadStruct(v, "project", c.project) ||
        !common_detail::ReadOptStruct(v, "world", c.world) ||
        !common_detail::ReadOptStruct(v, "instance", c.instance) ||
        !common_detail::ReadOptStruct(v, "branch", c.branch) ||
        !common_detail::ReadOptStruct(v, "application_binding", c.application_binding)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonRecoveryAction::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "action", Value{action});
    if (target) common_detail::PutField(e, "target", target->ToValue());
    if (required_permission) common_detail::PutField(e, "required_permission", Value{*required_permission});
    return common_detail::MakeObject(std::move(e));
}

bool CommonRecoveryAction::FromValue(const Value& v, CommonRecoveryAction& out) {
    CommonRecoveryAction c;
    if (!common_detail::ReadString(v, "action", c.action) ||
        !common_detail::ReadOptStruct(v, "target", c.target) ||
        !common_detail::ReadOptString(v, "required_permission", c.required_permission)) {
        return false;
    }
    out = std::move(c);
    return true;
}

CommonServiceError CommonServiceError::Make(
        ServiceErrorCode err_code,
        std::string phase_name,
        std::string reason_text,
        std::vector<CommonResourceRef> err_targets,
        std::vector<CommonRecoveryAction> err_recovery,
        std::optional<CommonTypedValue> err_details) {
    return CommonServiceError{
        CategoryForErrorCode(err_code),
        err_code,
        std::move(phase_name),
        std::move(err_targets),
        std::move(reason_text),
        std::move(err_details),
        std::move(err_recovery)
    };
}

Value CommonServiceError::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "category", Value{std::string(ToString(category))});
    common_detail::PutField(e, "code", Value{std::string(ToString(code))});
    common_detail::PutField(e, "phase", Value{phase});
    common_detail::PutField(e, "targets", common_detail::ToValueArray(targets));
    common_detail::PutField(e, "reason", Value{reason});
    if (details) common_detail::PutField(e, "details", details->ToValue());
    common_detail::PutField(e, "recovery", common_detail::ToValueArray(recovery));
    return common_detail::MakeObject(std::move(e));
}

bool CommonServiceError::FromValue(const Value& v, CommonServiceError& out) {
    CommonServiceError c;
    std::string cat_s;
    std::string code_s;
    if (!common_detail::ReadString(v, "category", cat_s) ||
        !ParseServiceErrorCategory(cat_s, c.category) ||
        !common_detail::ReadString(v, "code", code_s) ||
        !ParseServiceErrorCode(code_s, c.code) ||
        !common_detail::ReadString(v, "phase", c.phase) ||
        !common_detail::ReadArray(v, "targets", c.targets) ||
        !common_detail::ReadString(v, "reason", c.reason) ||
        !common_detail::ReadOptStruct(v, "details", c.details) ||
        !common_detail::ReadArray(v, "recovery", c.recovery)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonRequestContext::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "scope", scope.ToValue());
    common_detail::PutField(e, "service_profile", service_profile.ToValue());
    common_detail::PutField(e, "expected", common_detail::ToValueArray(expected));
    common_detail::PutField(e, "purpose", Value{purpose});
    common_detail::PutField(e, "budget_refs", common_detail::ToValueArray(budget_refs));
    if (business_key) common_detail::PutField(e, "business_key", Value{*business_key});
    if (parent_operation) common_detail::PutField(e, "parent_operation", parent_operation->ToValue());
    if (!extensions.empty() || include_empty_extensions) {
        common_detail::PutField(e, "extensions", common_detail::ToValueArray(extensions));
    }
    return common_detail::MakeObject(std::move(e));
}

bool CommonRequestContext::FromValue(const Value& v, CommonRequestContext& out) {
    CommonRequestContext c;
    if (!common_detail::ReadStruct(v, "scope", c.scope) ||
        !common_detail::ReadStruct(v, "service_profile", c.service_profile) ||
        !common_detail::ReadArray(v, "expected", c.expected) ||
        !common_detail::ReadString(v, "purpose", c.purpose) ||
        !common_detail::ReadArray(v, "budget_refs", c.budget_refs) ||
        !common_detail::ReadOptString(v, "business_key", c.business_key) ||
        !common_detail::ReadOptStruct(v, "parent_operation", c.parent_operation)) {
        return false;
    }
    if (Member(v, "extensions") != nullptr) {
        c.include_empty_extensions = true;
        if (!common_detail::ReadArray(v, "extensions", c.extensions)) {
            return false;
        }
    }
    out = std::move(c);
    return true;
}

Value CommonPersistenceReceipt::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "subject", subject.ToValue());
    common_detail::PutField(e, "profile", profile.ToValue());
    common_detail::PutField(e, "level", Value{std::string(ToString(level))});
    common_detail::PutField(e, "status", Value{std::string(ToString(status))});
    common_detail::PutField(e, "receipt", receipt.ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonPersistenceReceipt::FromValue(const Value& v, CommonPersistenceReceipt& out) {
    CommonPersistenceReceipt c;
    std::string lvl_s;
    std::string st_s;
    if (!common_detail::ReadStruct(v, "subject", c.subject) ||
        !common_detail::ReadStruct(v, "profile", c.profile) ||
        !common_detail::ReadString(v, "level", lvl_s) ||
        !ParsePersistenceLevel(lvl_s, c.level) ||
        !common_detail::ReadString(v, "status", st_s) ||
        !ParsePersistenceStatus(st_s, c.status) ||
        !common_detail::ReadStruct(v, "receipt", c.receipt)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonAdoptionProgress::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "stage", Value{std::string(ToString(stage))});
    if (decision) common_detail::PutField(e, "decision", decision->ToValue());
    common_detail::PutField(e, "boundaries", common_detail::ToValueArray(boundaries));
    common_detail::PutField(e, "receipts", common_detail::ToValueArray(receipts));
    return common_detail::MakeObject(std::move(e));
}

bool CommonAdoptionProgress::FromValue(const Value& v, CommonAdoptionProgress& out) {
    CommonAdoptionProgress c;
    std::string st_s;
    if (!common_detail::ReadString(v, "stage", st_s) ||
        !ParseAdoptionStage(st_s, c.stage) ||
        !common_detail::ReadOptStruct(v, "decision", c.decision) ||
        !common_detail::ReadArray(v, "boundaries", c.boundaries) ||
        !common_detail::ReadArray(v, "receipts", c.receipts)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonWaitCondition::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "reason", reason.ToValue());
    if (resume_ref) common_detail::PutField(e, "resume_ref", resume_ref->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonWaitCondition::FromValue(const Value& v, CommonWaitCondition& out) {
    CommonWaitCondition c;
    if (!common_detail::ReadStruct(v, "reason", c.reason) ||
        !common_detail::ReadOptStruct(v, "resume_ref", c.resume_ref)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonOperationSnapshot::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "operation", operation.ToValue());
    common_detail::PutField(e, "revision", Value{revision});
    common_detail::PutField(e, "principal", principal.ToValue());
    common_detail::PutField(e, "tool", Value{tool});
    common_detail::PutField(e, "input_identity", Value{input_identity});
    common_detail::PutField(e, "status", Value{std::string(ToString(status))});
    common_detail::PutField(e, "cancel_requested", Value{cancel_requested});
    if (cancel_operation) common_detail::PutField(e, "cancel_operation", cancel_operation->ToValue());
    if (wait) common_detail::PutField(e, "wait", wait->ToValue());
    common_detail::PutField(e, "artifacts", common_detail::ToValueArray(artifacts));
    common_detail::PutField(e, "adoption", adoption.ToValue());
    common_detail::PutField(e, "persistence", common_detail::ToValueArray(persistence));
    if (error) common_detail::PutField(e, "error", error->ToValue());
    common_detail::PutField(e, "children", common_detail::ToValueArray(children));
    if (recovery_operation) common_detail::PutField(e, "recovery_operation", recovery_operation->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonOperationSnapshot::FromValue(const Value& v, CommonOperationSnapshot& out) {
    CommonOperationSnapshot c;
    std::string st_s;
    if (!common_detail::ReadStruct(v, "operation", c.operation) ||
        !common_detail::ReadString(v, "revision", c.revision) ||
        !common_detail::ReadStruct(v, "principal", c.principal) ||
        !common_detail::ReadString(v, "tool", c.tool) ||
        !common_detail::ReadString(v, "input_identity", c.input_identity) ||
        !common_detail::ReadString(v, "status", st_s) ||
        !ParseOperationStatus(st_s, c.status) ||
        !common_detail::ReadBool(v, "cancel_requested", c.cancel_requested) ||
        !common_detail::ReadOptStruct(v, "cancel_operation", c.cancel_operation) ||
        !common_detail::ReadOptStruct(v, "wait", c.wait) ||
        !common_detail::ReadArray(v, "artifacts", c.artifacts) ||
        !common_detail::ReadStruct(v, "adoption", c.adoption) ||
        !common_detail::ReadArray(v, "persistence", c.persistence) ||
        !common_detail::ReadOptStruct(v, "error", c.error) ||
        !common_detail::ReadArray(v, "children", c.children) ||
        !common_detail::ReadOptStruct(v, "recovery_operation", c.recovery_operation)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonAuthorizationRequest::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "operation", operation.ToValue());
    common_detail::PutField(e, "principal", principal.ToValue());
    common_detail::PutField(e, "action", Value{action});
    common_detail::PutField(e, "targets", common_detail::ToValueArray(targets));
    common_detail::PutField(e, "scope", scope.ToValue());
    common_detail::PutField(e, "purpose", Value{purpose});
    common_detail::PutField(e, "input_identity", Value{input_identity});
    common_detail::PutField(e, "phase", Value{std::string(ToString(phase))});
    return common_detail::MakeObject(std::move(e));
}

bool CommonAuthorizationRequest::FromValue(const Value& v, CommonAuthorizationRequest& out) {
    CommonAuthorizationRequest c;
    std::string phase_s;
    if (!common_detail::ReadStruct(v, "operation", c.operation) ||
        !common_detail::ReadStruct(v, "principal", c.principal) ||
        !common_detail::ReadString(v, "action", c.action) ||
        !common_detail::ReadArray(v, "targets", c.targets) ||
        !common_detail::ReadStruct(v, "scope", c.scope) ||
        !common_detail::ReadString(v, "purpose", c.purpose) ||
        !common_detail::ReadString(v, "input_identity", c.input_identity) ||
        !common_detail::ReadString(v, "phase", phase_s) ||
        !ParseAuthorizationPhase(phase_s, c.phase)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonAuthorizationDecision::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "decision", decision.ToValue());
    common_detail::PutField(e, "principal", principal.ToValue());
    common_detail::PutField(e, "request_identity", Value{request_identity});
    common_detail::PutField(e, "outcome", Value{std::string(ToString(outcome))});
    common_detail::PutField(e, "scope", scope.ToValue());
    if (authority_revision) common_detail::PutField(e, "authority_revision", Value{*authority_revision});
    common_detail::PutField(e, "clock", clock.ToValue());
    common_detail::PutField(e, "checked_at", Value{checked_at});
    if (expires_at) common_detail::PutField(e, "expires_at", Value{*expires_at});
    common_detail::PutField(e, "evidence", evidence.ToValue());
    if (delegation) common_detail::PutField(e, "delegation", delegation->ToValue());
    if (boundary_guard) common_detail::PutField(e, "boundary_guard", boundary_guard->ToValue());
    if (error) common_detail::PutField(e, "error", error->ToValue());
    if (last_known_authority_revision) {
        common_detail::PutField(e, "last_known_authority_revision", Value{*last_known_authority_revision});
    }
    return common_detail::MakeObject(std::move(e));
}

bool CommonAuthorizationDecision::FromValue(const Value& v, CommonAuthorizationDecision& out) {
    CommonAuthorizationDecision c;
    std::string outcome_s;
    if (!common_detail::ReadStruct(v, "decision", c.decision) ||
        !common_detail::ReadStruct(v, "principal", c.principal) ||
        !common_detail::ReadString(v, "request_identity", c.request_identity) ||
        !common_detail::ReadString(v, "outcome", outcome_s) ||
        !ParseAuthorizationOutcome(outcome_s, c.outcome) ||
        !common_detail::ReadStruct(v, "scope", c.scope) ||
        !common_detail::ReadOptString(v, "authority_revision", c.authority_revision) ||
        !common_detail::ReadStruct(v, "clock", c.clock) ||
        !common_detail::ReadString(v, "checked_at", c.checked_at) ||
        !common_detail::ReadOptString(v, "expires_at", c.expires_at) ||
        !common_detail::ReadStruct(v, "evidence", c.evidence) ||
        !common_detail::ReadOptStruct(v, "delegation", c.delegation) ||
        !common_detail::ReadOptStruct(v, "boundary_guard", c.boundary_guard) ||
        !common_detail::ReadOptStruct(v, "error", c.error) ||
        !common_detail::ReadOptString(v, "last_known_authority_revision", c.last_known_authority_revision)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value CommonLimits::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "max_request_bytes", Value{max_request_bytes});
    common_detail::PutField(e, "max_result_bytes", Value{max_result_bytes});
    common_detail::PutField(e, "max_depth", Value{max_depth});
    common_detail::PutField(e, "max_collection_items", Value{max_collection_items});
    common_detail::PutField(e, "max_string_bytes", Value{max_string_bytes});
    common_detail::PutField(e, "max_definition_bytes", Value{max_definition_bytes});
    common_detail::PutField(e, "max_pending_operations", Value{max_pending_operations});
    return common_detail::MakeObject(std::move(e));
}

bool CommonLimits::FromValue(const Value& v, CommonLimits& out) {
    CommonLimits c;
    if (!common_detail::ReadString(v, "max_request_bytes", c.max_request_bytes) ||
        !common_detail::ReadString(v, "max_result_bytes", c.max_result_bytes) ||
        !common_detail::ReadString(v, "max_depth", c.max_depth) ||
        !common_detail::ReadString(v, "max_collection_items", c.max_collection_items) ||
        !common_detail::ReadString(v, "max_string_bytes", c.max_string_bytes) ||
        !common_detail::ReadString(v, "max_definition_bytes", c.max_definition_bytes) ||
        !common_detail::ReadString(v, "max_pending_operations", c.max_pending_operations)) {
        return false;
    }
    out = std::move(c);
    return true;
}

} // namespace worldloom::core
