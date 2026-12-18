#pragma once

#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace worldloom::package {

enum class AdoptionMode {
    AUTO_ADOPT = 0,
    MANUAL_CONFIRM,
};

enum class BudgetCompositionRule {
    NONE = 0,
    MIN_WITH_PARENT,
    OVERRIDE_EXACT,
};

enum class ReviewerQualificationRule {
    VALID_AT_DECISION_WITHIN_TTL = 0,
    REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION,
};

enum class PolicyResolutionStatus {
    RESOLVED = 0,
    PENDING_POLICY_CONFLICT,
    POLICY_CYCLE_DETECTED,
    MISSING_CATEGORY_POLICY,
    UNINITIALIZED_POLICY_CATEGORY,
};

enum class AdoptionOutcomeKind {
    ADOPTED = 0,
    WAITING_CONFIRMATION,
    REJECTED_CONFLICT,
    REJECTED_CONSTRAINT,
    REJECTED_AUTH,
    REJECTED_STALE_REVISION,
    REJECTED_POLICY_CONFLICT,
    REJECTED_UNINITIALIZED_POLICY,
    RESULT_UNKNOWN,
};

struct CategoryPolicyRule {
    std::string category{};
    std::optional<AdoptionMode> adoption_mode{};
    std::optional<std::uint64_t> single_budget_limit{};
    std::optional<std::uint64_t> auto_adopt_max_budget{};
    std::optional<std::uint64_t> max_allowed_budget{};
    bool allow_model_proposal{true};
    std::vector<std::string> content_constraints{};
    std::uint32_t required_approvals{1};
    std::string required_reviewer_action{"policy:review"};
    ReviewerQualificationRule reviewer_qualification{
        ReviewerQualificationRule::VALID_AT_DECISION_WITHIN_TTL};
    bool allow_review_revocation_before_decision{true};

    [[nodiscard]] bool operator==(const CategoryPolicyRule&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CategoryPolicyRule& out);
};

struct ScopedPolicyDefinition {
    core::CommonVersionRef policy_ref{};
    std::string scope_id{"world:default"};
    std::optional<core::CommonVersionRef> inherits_from{};
    std::vector<std::string> inherited_fields{};
    std::vector<std::string> overridden_fields{};
    BudgetCompositionRule budget_composition{BudgetCompositionRule::NONE};
    std::map<std::string, CategoryPolicyRule> categories{};
    bool active{true};

    [[nodiscard]] bool operator==(const ScopedPolicyDefinition&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, ScopedPolicyDefinition& out);
};

struct ResolvedCategoryPolicy {
    PolicyResolutionStatus status{PolicyResolutionStatus::MISSING_CATEGORY_POLICY};
    AdoptionMode effective_mode{AdoptionMode::MANUAL_CONFIRM};
    std::uint64_t effective_budget{0};
    std::vector<std::string> effective_constraints{};
    std::vector<core::CommonVersionRef> matched_sources{};
    std::vector<std::string> inherited_fields_trace{};
    std::vector<std::string> overridden_fields_trace{};
    std::map<std::string, std::string> composition_methods_trace{};
    std::vector<std::string> cycle_or_conflict_path{};
    std::string affected_scope{};
    std::string missing_configuration{};
    CategoryPolicyRule effective_rule{};
    bool is_preview{false};
};

struct CandidatePart {
    std::string part_id{};
    std::string category{};
    std::string target_scope_id{};
    core::Value source_baseline_value{};
    core::Value proposed_value{};
    std::string diff_digest{};
    std::vector<std::string> dependency_keys{};
    std::uint64_t required_compute_budget{0};
    bool proposed_by_model{false};
    bool expansion_of_scope{false};
    std::optional<std::uint64_t> proposed_policy_budget_limit{};
    std::optional<ScopedPolicyDefinition> proposed_policy_definition{};

    void RecomputeDiffDigest();

    [[nodiscard]] bool operator==(const CandidatePart&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CandidatePart& out);
};

struct AdoptionCandidateRecord {
    core::CommonResourceRef candidate_ref{};
    std::uint64_t revision{1};
    std::uint64_t submitted_world_revision{1};
    std::vector<CandidatePart> parts{};
    bool validation_passed{true};
    std::string validation_evidence_id{};
    bool pending{true};
    bool adopted{false};
    std::optional<core::CommonVersionRef> preview_policy_context{};
    std::map<std::uint64_t, std::vector<CandidatePart>> revision_history{};

    [[nodiscard]] bool operator==(const AdoptionCandidateRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, AdoptionCandidateRecord& out);
};

struct ReviewDecisionRecord {
    core::CommonResourceRef decision_ref{};
    core::CommonResourceRef candidate_ref{};
    std::uint64_t candidate_revision{1};
    std::vector<std::string> covered_part_ids{};
    std::map<std::string, std::string> approved_part_diff_digests{};
    std::map<std::string, core::Value> approved_source_values{};
    core::CommonPrincipalRef reviewer{};
    core::CommonAuthorizationDecision permission_fact_at_review{};
    bool approved{true};
    bool revoked{false};
    std::uint64_t recorded_order_seq{0};
    std::optional<std::uint64_t> revoked_order_seq{};
    std::optional<std::string> expires_at{};
    std::string input_identity{};

    [[nodiscard]] bool operator==(const ReviewDecisionRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, ReviewDecisionRecord& out);
};

struct PolicyOrderEntry {
    std::uint64_t seq{0};
    std::string kind{};
    core::CommonResourceRef subject_ref{};
    std::string detail{};

    [[nodiscard]] bool operator==(const PolicyOrderEntry&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, PolicyOrderEntry& out);
};

struct BootstrapConfirmationRecord {
    core::CommonResourceRef confirmation_ref{};
    core::CommonResourceRef candidate_ref{};
    std::uint64_t candidate_revision{1};
    core::CommonVersionRef policy_ref{};
    core::CommonPrincipalRef author{};
    core::CommonAuthorizationDecision permission_fact{};
    std::string confirmed_content_id{};

    [[nodiscard]] bool operator==(const BootstrapConfirmationRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, BootstrapConfirmationRecord& out);
};

struct WorldPolicyBootstrapState {
    bool policy_change_initialized{false};
    std::optional<core::CommonVersionRef> initial_release_ref{};
    std::optional<core::CommonVersionRef> bootstrap_policy_ref{};
    std::optional<core::CommonResourceRef> bootstrap_decision_ref{};
    std::optional<core::CommonAuthorizationDecision> creation_auth_fact{};

    [[nodiscard]] bool operator==(const WorldPolicyBootstrapState&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, WorldPolicyBootstrapState& out);
};

struct AdoptionAttemptResult {
    AdoptionOutcomeKind outcome{AdoptionOutcomeKind::REJECTED_CONSTRAINT};
    core::AdoptionStage adoption_stage{core::AdoptionStage::NOT_DECIDED};
    std::optional<core::CommonResourceRef> decision_ref{};
    std::uint64_t world_revision{0};
    std::uint64_t remaining_approvals_needed{0};
    bool reused_existing_review{false};
    bool reused_validation{false};
    bool recovered_from_existing{false};
    std::vector<core::CommonVersionRef> applied_source_policies{};
    std::vector<core::CommonVersionRef> applied_target_policies{};
    std::vector<AdoptionMode> applied_modes{};
    std::vector<ResolvedCategoryPolicy> resolutions{};
    std::optional<core::CommonServiceError> error{};
    std::optional<AdoptionCandidateRecord> revised_candidate{};

    [[nodiscard]] bool Adopted() const noexcept { return outcome == AdoptionOutcomeKind::ADOPTED; }

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, AdoptionAttemptResult& out);
};

struct ReviewRevocationResult {
    bool revoked{false};
    std::string effective_scope{};
    core::AdoptionStage observed_adoption_stage{core::AdoptionStage::NOT_DECIDED};
    std::optional<AdoptionAttemptResult> existing_adoption{};
    std::optional<core::CommonServiceError> error{};
};

class AdoptionPolicyService {
public:
    void TakeLoadedState(AdoptionPolicyService&& source);
    explicit AdoptionPolicyService(std::string authority = "worldloom.local")
        : authority_(std::move(authority)) {}

    [[nodiscard]] bool SetPersistenceDirectory(const std::string& dir);

    void SetOrderStoreAvailable(bool available);

    void SetHistoryReadable(bool readable);

    void SetScopeParent(std::string scope_id, std::string parent_scope_id);

    void SetWorldStateValue(std::string state_key, core::Value val, bool advance_revision = true);

    [[nodiscard]] std::optional<core::Value> GetWorldStateValue(std::string_view state_key) const;

    [[nodiscard]] std::uint64_t WorldRevision() const;

    [[nodiscard]] WorldPolicyBootstrapState BootstrapState() const {
        std::lock_guard lock(mutex_);
        return bootstrap_state_;
    }

    void InstallPolicyDirect(ScopedPolicyDefinition policy);
    [[nodiscard]] bool InstallInitialPolicyIfMissing(ScopedPolicyDefinition policy);

    void DeactivatePolicy(const core::CommonVersionRef& policy_ref);

    [[nodiscard]] bool CreateInstanceWithReleasePolicies(
        const core::CommonScope& instance_scope,
        const core::CommonVersionRef& release_ref,
        std::vector<ScopedPolicyDefinition> initial_policies,
        const core::CommonPrincipalRef& creator,
        core::AuthorizationService& auth,
        WorldPolicyBootstrapState* out_state = nullptr,
        core::CommonServiceError* err_out = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] ResolvedCategoryPolicy ResolveEffectivePolicy(
        std::string_view category,
        std::string_view target_scope_id,
        const std::optional<std::vector<ScopedPolicyDefinition>>& preview_override_policies = std::nullopt
    ) const;

    [[nodiscard]] bool SubmitOrEditCandidate(
        AdoptionCandidateRecord candidate,
        core::CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] std::optional<AdoptionCandidateRecord> GetCandidate(
        const core::CommonResourceRef& candidate_ref
    ) const;

    [[nodiscard]] ResolvedCategoryPolicy PreviewPolicy(const ScopedPolicyDefinition& proposal,
                                                       std::string_view category) const;
    [[nodiscard]] std::optional<ScopedPolicyDefinition> ActivePolicy(
        std::string_view scope,std::string_view category) const;
    [[nodiscard]] core::Value Candidates(std::string_view scope,std::string_view after,
                                          std::size_t limit,std::string_view status) const;
    [[nodiscard]] core::Value CandidateDetails(const core::CommonResourceRef& candidate) const;
    [[nodiscard]] bool WithdrawCandidate(const core::CommonResourceRef& candidate,std::uint64_t revision);

    [[nodiscard]] bool SubmitReviewDecision(
        const core::CommonResourceRef& candidate_ref,
        std::vector<std::string> part_ids,
        const core::CommonPrincipalRef& reviewer,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::optional<std::uint64_t> expected_candidate_revision = std::nullopt,
        bool approved = true,
        std::optional<std::string> expires_at = std::nullopt,
        ReviewDecisionRecord* out_record = nullptr,
        core::CommonServiceError* err_out = nullptr,
        AdoptionCandidateRecord* out_current_candidate = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] std::optional<ReviewDecisionRecord> GetReviewDecision(
        const core::CommonResourceRef& decision_ref
    ) const;

    [[nodiscard]] ReviewRevocationResult RevokeReviewDecision(
        const core::CommonResourceRef& decision_ref,
        const core::CommonPrincipalRef& principal,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] AdoptionAttemptResult DecideAndAdoptCandidate(
        const core::CommonResourceRef& candidate_ref,
        std::uint64_t expected_world_revision,
        const core::CommonPrincipalRef& executor,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        bool defer_application = false,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        std::optional<std::uint64_t> expected_candidate_revision = std::nullopt
    );

    // EX-POLICY-11: Author explicit bootstrap confirmation for first policy_change rule.
    [[nodiscard]] bool RecordAuthorBootstrapConfirmation(
        const core::CommonResourceRef& candidate_ref,
        const core::CommonPrincipalRef& author,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        BootstrapConfirmationRecord* out_conf = nullptr,
        core::CommonServiceError* err_out = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] AdoptionAttemptResult InitializeFirstPolicyChangeRule(
        const core::CommonResourceRef& candidate_ref,
        const core::CommonResourceRef& confirmation_ref,
        bool expected_uninitialized,
        const core::CommonPrincipalRef& caller,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] bool SaveToDirectory(const std::string& dir) const;

    [[nodiscard]] bool LoadFromDirectory(const std::string& dir);

    [[nodiscard]] std::vector<PolicyOrderEntry> OrderLog() const;

    [[nodiscard]] core::Value InspectPolicyState() const;

private:
    [[nodiscard]] core::AdoptionStage AdoptionStageForCandidateLocked(
        const core::CommonResourceRef& candidate_ref
    ) const;

    void InsertOrReplacePolicyLocked(ScopedPolicyDefinition p);

    [[nodiscard]] bool ScopeWithinLocked(std::string_view child, std::string_view ancestor) const;

    [[nodiscard]] const ScopedPolicyDefinition* FindPolicyByRefInPool(
        const std::vector<ScopedPolicyDefinition>& pool,
        const core::CommonVersionRef& ref
    ) const noexcept;

    [[nodiscard]] ResolvedCategoryPolicy ResolveCategoryPolicyInPoolLocked(
        const std::vector<ScopedPolicyDefinition>& pool,
        std::string_view category,
        std::string_view target_scope_id
    ) const;

    [[nodiscard]] AdoptionAttemptResult FinishDecidedAdoptionLocked(
        AdoptionCandidateRecord& cand,
        const core::CommonPrincipalRef& executor,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        std::string_view now_timestamp
    );

    std::uint64_t AppendOrderLocked(
        std::string kind,
        core::CommonResourceRef subject,
        std::string detail
    );

    [[nodiscard]] core::Value ToValueLocked() const;

    [[nodiscard]] static bool FromValue(
        const core::Value& v,
        AdoptionPolicyService& out,
        std::string new_dir = {}
    );

    [[nodiscard]] bool SaveLocked(const std::string& dir) const;

    [[nodiscard]] bool PersistLocked() const;

    mutable std::mutex mutex_;
    std::string authority_;
    std::string directory_{};
    bool order_store_available_{true};
    bool history_readable_{true};
    std::uint64_t world_revision_{1};
    std::uint64_t order_seq_{0};
    WorldPolicyBootstrapState bootstrap_state_{};
    std::vector<ScopedPolicyDefinition> policies_;
    std::map<std::string, std::string> scope_parents_;
    std::map<std::string, core::Value> world_state_;
    std::map<core::CommonResourceRef, AdoptionCandidateRecord> candidates_;
    std::map<core::CommonResourceRef, ReviewDecisionRecord> reviews_;
    std::map<core::CommonResourceRef, BootstrapConfirmationRecord> bootstrap_confirmations_;
    std::vector<PolicyOrderEntry> order_log_;
    std::map<core::CommonResourceRef, AdoptionAttemptResult> candidate_adoptions_;
    std::map<std::pair<std::string, std::string>, core::CommonResourceRef> review_bkey_index_;
    std::map<std::string, core::CommonResourceRef> revoke_bkey_index_;
    std::map<std::string, AdoptionAttemptResult> adopt_bkey_index_;
    std::map<std::string, AdoptionAttemptResult> bootstrap_bkey_index_;
};

} // namespace worldloom::package
