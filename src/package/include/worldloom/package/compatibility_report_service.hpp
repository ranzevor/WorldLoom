#pragma once

#include <worldloom/core/service_operations.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/package/capability_contract.hpp>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::package {

struct CompatibilityCheckInput {
    kernel::VersionRef requirement{};
    kernel::VersionRef provider{};
    std::vector<kernel::VersionRef> mappings{};
    core::Value runtime_context{};

    [[nodiscard]] bool operator==(const CompatibilityCheckInput&) const = default;
};

struct VerifiedCompatibilityEntry {
    kernel::VersionRef report_ref{};
    std::string input_id{};
    std::uint64_t catalog_revision{0};
    CapabilityCompatibilityReport report{};
    bool reused_from_cache{false};
};

class CompatibilityReportService {
public:
    explicit CompatibilityReportService(std::string authority = "worldloom.local")
        : authority_(std::move(authority)) {}

    [[nodiscard]] std::uint64_t EvaluationCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return evaluation_count_;
    }

    [[nodiscard]] std::size_t CacheSize() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return cache_.size();
    }

    [[nodiscard]] static bool ComputeInputId(
        const CompatibilityCheckInput& input,
        std::string& out_input_id
    ) {
        core::Value::Array references;
        references.reserve(input.mappings.size());
        for (const auto& mapping : input.mappings) {
            references.push_back(kernel::definition_detail::ToValue(mapping));
        }
        core::Value inputs(core::Value::Object{
            {"checker", core::Value("worldloom.scalar-capability/1")},
            {"requirement", kernel::definition_detail::ToValue(input.requirement)},
            {"provider", kernel::definition_detail::ToValue(input.provider)},
            {"mappings", core::Value(std::move(references))},
            {"context", input.runtime_context}});
        std::vector<std::uint8_t> bytes;
        if (core::EncodeValue(inputs, bytes) != core::ValueError::NONE) {
            return false;
        }
        out_input_id = kernel::definition_detail::Digest(bytes);
        return true;
    }

    [[nodiscard]] bool EvaluateOrReuse(
        const kernel::DefinitionSnapshot& snapshot,
        const CompatibilityCheckInput& input,
        const core::CommonPrincipalRef& principal,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        VerifiedCompatibilityEntry& out_entry,
        core::CommonServiceError* err_out = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    ) {
        std::string input_id;
        if (!ComputeInputId(input, input_id)) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID,
                    "execute",
                    "Failed to canonicalize compatibility check inputs");
            }
            return false;
        }

        const auto auth_dec = auth.EvaluateAuthorization(
            core::CommonAuthorizationRequest{
                core::CommonResourceRef{authority_, "capability_check", input_id},
                principal,
                "capability:check",
                {},
                scope,
                "evaluate_capability_compatibility",
                input_id,
                core::AuthorizationPhase::EXECUTE},
            now_timestamp);
        if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
            if (err_out && auth_dec.error) *err_out = *auth_dec.error;
            return false;
        }

        const bool refs_present = AllReferencesResolve(snapshot, input);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = cache_.find(input_id);
            if (it != cache_.end() && refs_present &&
                it->second.requirement == input.requirement &&
                it->second.provider == input.provider &&
                it->second.mappings == input.mappings) {
                out_entry.report_ref = it->second.report_ref;
                out_entry.input_id = input_id;
                out_entry.catalog_revision = snapshot.Revision();
                out_entry.report = it->second.report;
                out_entry.reused_from_cache = true;
                return true;
            }
        }

        CapabilityCompatibilityReport report;
        const auto err = CheckCapabilityCompatibility(
            snapshot, input.requirement, input.provider, input.mappings, input.runtime_context, report);
        if (err != kernel::DefinitionError::NONE) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID,
                    "execute",
                    "CheckCapabilityCompatibility rejected input structure");
            }
            return false;
        }

        const kernel::VersionRef report_ref = BuildReportVersionRef(report, input);

        std::lock_guard<std::mutex> lock(mutex_);
        ++evaluation_count_;
        CachedReport entry;
        entry.report_ref = report_ref;
        entry.requirement = input.requirement;
        entry.provider = input.provider;
        entry.mappings = input.mappings;
        entry.report = report;
        cache_.insert_or_assign(input_id, entry);

        out_entry.report_ref = report_ref;
        out_entry.input_id = std::move(input_id);
        out_entry.catalog_revision = snapshot.Revision();
        out_entry.report = std::move(report);
        out_entry.reused_from_cache = false;
        return true;
    }

    [[nodiscard]] bool VerifyReportForAdoption(
        const kernel::DefinitionSnapshot& current_snapshot,
        const VerifiedCompatibilityEntry& candidate_entry,
        const CompatibilityCheckInput& current_effective_input,
        const core::CommonPrincipalRef& principal,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        VerifiedCompatibilityEntry& verified_out,
        core::CommonServiceError* err_out = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    ) {
        std::string current_input_id;
        if (!ComputeInputId(current_effective_input, current_input_id)) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID,
                    "decide",
                    "Failed to canonicalize current adoption compatibility input");
            }
            return false;
        }

        const auto auth_dec = auth.EvaluateAuthorization(
            core::CommonAuthorizationRequest{
                core::CommonResourceRef{
                    candidate_entry.report_ref.resource.authority.empty()
                        ? authority_
                        : candidate_entry.report_ref.resource.authority,
                    "compatibility_adoption",
                    current_input_id},
                principal,
                "capability:adopt",
                {},
                scope,
                "verify_compatibility_for_adoption",
                current_input_id,
                core::AuthorizationPhase::DECIDE},
            now_timestamp);
        if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
            if (err_out && auth_dec.error) *err_out = *auth_dec.error;
            return false;
        }

        if (current_input_id == candidate_entry.input_id &&
            AllReferencesResolve(current_snapshot, current_effective_input)) {
            verified_out = candidate_entry;
            verified_out.catalog_revision = current_snapshot.Revision();
            verified_out.reused_from_cache = true;
        } else {
            if (!EvaluateOrReuse(
                    current_snapshot, current_effective_input, principal, scope, auth, verified_out, err_out, now_timestamp)) {
                return false;
            }
        }

        if (verified_out.report.status != CompatibilityStatus::SATISFIED) {
            if (err_out) {
                std::string detail;
                for (std::size_t i = 0; i < verified_out.report.issues.size(); ++i) {
                    if (i > 0) detail += "; ";
                    detail += verified_out.report.issues[i].first + ": " + verified_out.report.issues[i].second;
                }
                if (detail.empty()) detail = "Capability compatibility requirement is not satisfied";
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED,
                    "decide",
                    detail);
            }
            return false;
        }
        return true;
    }

private:
    struct CachedReport {
        kernel::VersionRef report_ref{};
        kernel::VersionRef requirement{};
        kernel::VersionRef provider{};
        std::vector<kernel::VersionRef> mappings{};
        CapabilityCompatibilityReport report{};
    };

    [[nodiscard]] static bool AllReferencesResolve(
        const kernel::DefinitionSnapshot& snapshot,
        const CompatibilityCheckInput& input
    ) {
        if (!snapshot.Lookup(input.requirement) || !snapshot.Lookup(input.provider)) {
            return false;
        }
        for (const auto& mapping : input.mappings) {
            if (!snapshot.Lookup(mapping)) return false;
        }
        return true;
    }

    [[nodiscard]] kernel::VersionRef BuildReportVersionRef(
        const CapabilityCompatibilityReport& report,
        const CompatibilityCheckInput& input
    ) const {
        core::Value::Array issue_vals;
        for (const auto& [aspect, reason] : report.issues) {
            issue_vals.emplace_back(core::Value::Object{
                {"aspect", core::Value{aspect}},
                {"reason", core::Value{reason}}});
        }
        core::Value::Array map_vals;
        for (const auto& m : input.mappings) {
            map_vals.push_back(kernel::definition_detail::ToValue(m));
        }
        core::Value summary(core::Value::Object{
            {"input_id", core::Value{report.input_id}},
            {"requirement", kernel::definition_detail::ToValue(report.requirement)},
            {"provider", kernel::definition_detail::ToValue(report.provider)},
            {"mappings", core::Value{std::move(map_vals)}},
            {"status", core::Value{std::to_string(static_cast<unsigned>(report.status))}},
            {"absolute_error", core::Value{report.absolute_error.text}},
            {"issues", core::Value{std::move(issue_vals)}}});
        std::string content_id;
        if (!core::ComputeValueContentId(summary, content_id)) {
            content_id = core::Sha256::HashPrefixedHex(report.input_id);
        }
        return kernel::VersionRef{
            kernel::ResourceRef{authority_, "compatibility_report", report.input_id},
            report.requirement.version,
            std::move(content_id)};
    }

    mutable std::mutex mutex_;
    std::string authority_;
    std::uint64_t evaluation_count_{0};
    std::map<std::string, CachedReport> cache_;
};

} // namespace worldloom::package
