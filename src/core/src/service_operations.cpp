#include <worldloom/core/service_operations.hpp>
#include <limits>

namespace worldloom::core {

AuthorizationService::AuthorizationService(
        std::string authority,
        CommonVersionRef clock_ref): authority_(std::move(authority)),
          clock_(std::move(clock_ref)) {
    if (clock_.resource.authority.empty()) {
        clock_.resource = CommonResourceRef{authority_, "clock", "service_utc"};
        clock_.version = "1";
        clock_.content_id = Sha256::HashPrefixedHex("worldloom.clock/v1");
    }
}

void AuthorizationService::SetAvailable(bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    available_ = available;
}

void AuthorizationService::SetInitialRevisionKnown(bool known) {
    std::lock_guard<std::mutex> lock(mutex_);
    initial_revision_known_ = known;
}

bool AuthorizationService::IsAvailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return available_;
}

std::uint64_t AuthorizationService::AuthorityRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return authority_revision_;
}

void AuthorizationService::BindRolePolicy(const CommonPrincipalRef& principal,RolePolicy limits) {
    std::lock_guard guard(mutex_);
    if (principal.authority==authority_ && !principal.subject.empty())
        role_policies_.insert_or_assign(principal.subject,std::move(limits));
}

std::string AuthorizationService::RoleId(const CommonPrincipalRef& principal) const {
    std::lock_guard guard(mutex_);
    const auto it=role_policies_.find(principal.subject);
    if (principal.authority!=authority_ || it==role_policies_.end()) return {};
    return it->second.id;
}

bool AuthorizationService::ProposalsOnly(const CommonPrincipalRef& principal) const {
    std::lock_guard guard(mutex_);
    const auto policy=role_policies_.find(principal.subject);
    return principal.authority==authority_ && policy!=role_policies_.end() && policy->second.proposals_only;
}

bool AuthorizationService::PermittedByRoleLocked(const CommonPrincipalRef& principal,std::string_view action) const noexcept {
    if (principal.authority!=authority_) return true;
    const auto policy=role_policies_.find(principal.subject);
    return policy==role_policies_.end() || policy->second.actions.contains(action);
}

AuthorizationService::AccessSnapshot AuthorizationService::AccessFor(const CommonPrincipalRef& principal,std::string_view now) const {
    std::lock_guard guard(mutex_);
    AccessSnapshot snapshot{authority_revision_,{}};
    if (!available_) return snapshot;
    for (const auto& grant:grants_) {
        if (grant.principal!=principal || !grant.active || (grant.expires_at && *grant.expires_at<=now)) continue;
        if (grant.action=="*" && principal.authority==authority_ && role_policies_.contains(principal.subject)) {
            for (const auto& action:role_policies_.at(principal.subject).actions) {
                snapshot.grants.push_back(grant);
                snapshot.grants.back().action=action;
            }
        } else if (PermittedByRoleLocked(principal,grant.action)) snapshot.grants.push_back(grant);
    }
    return snapshot;
}

bool AuthorizationService::ReplacePermissions(const CommonPrincipalRef& admin,const CommonPrincipalRef& target,
        const CommonScope& scope,const std::vector<std::string>& actions,std::optional<std::string> expires,
        std::uint64_t expected,std::string_view now,std::uint64_t& revision,
        const std::optional<std::pair<std::string,RolePolicy>>& registration) {
    std::lock_guard guard(mutex_);
    revision=authority_revision_;
    if (!available_ || !initial_revision_known_ || expected!=authority_revision_ || admin==target ||
        target.authority!=authority_ || target.subject.empty() || scope.project.authority!=authority_ ||
        !FindActiveGrantLocked(admin,"auth:manage",scope,now) || (expires && *expires<=now)) return false;
    const auto policy=role_policies_.find(target.subject);
    if (registration) {
        if (registration->first.empty() || registration->second.id.empty() || actions.empty() ||
            credentials_.contains(CredentialBinding(registration->first)) || policy!=role_policies_.end() ||
            std::any_of(credentials_.begin(),credentials_.end(),[&](const auto& item){return item.second.principal==target;}) ||
            std::any_of(grants_.begin(),grants_.end(),[&](const auto& item){return item.principal==target;})) return false;
    } else if (policy==role_policies_.end()) return false;
    const auto& role=registration?registration->second:policy->second;
    std::set<std::string> unique;
    for (const auto& action:actions) {
        if (action.empty() || action=="*" || !role.actions.contains(action) || !unique.insert(action).second)
            return false;
    }
    revision=++authority_revision_;
    if (registration) {
        role_policies_.emplace(target.subject,role);
        credentials_.emplace(CredentialBinding(registration->first),PrincipalCredentialBinding{"",target,
            CommonSnapshotRef{CommonResourceRef{authority_,"auth_evidence","cred-"+target.subject},FormatRevisionU64(revision)}});
    }
    for (auto& grant:grants_) {
        if (!grant.active || grant.principal!=target || grant.scope_filter!=scope) continue;
        grant.active=false;
        grant.revoked_at_revision=revision;
    }
    for (const auto& action:actions) {
        AuthorizationGrant grant;
        grant.principal=target;
        grant.action=action;
        grant.scope_filter=scope;
        grant.expires_at=expires;
        grant.active=true;
        grant.granted_at_revision=revision;
        grants_.push_back(std::move(grant));
    }
    return true;
}

std::string AuthorizationService::PlayerBinding(std::string_view token) {
    if (!token.starts_with("wlp1-") || token.size()!=69 ||
        token.find_first_not_of("0123456789abcdef",5)!=token.npos) return {};
    return "seat/"+Sha256::HashPrefixedHex(token);
}

AuthorizationService::Enrollment AuthorizationService::EnrollPlayer(
        const CommonPrincipalRef& principal,std::string_view token) {
    if (principal.authority!=authority_ || !principal.subject.starts_with("player:") || principal.subject.size()<=7)
        return Enrollment::INVALID;
    const auto binding=PlayerBinding(token);
    if (binding.empty()) return Enrollment::INVALID;
    std::lock_guard guard(mutex_);
    if (const auto found=credentials_.find(binding);found!=credentials_.end())
        return found->second.principal==principal ? Enrollment::EXISTING : Enrollment::RESERVED;
    if (std::any_of(credentials_.begin(),credentials_.end(),[&](const auto& row){return row.second.principal==principal;}) ||
        std::any_of(grants_.begin(),grants_.end(),[&](const auto& grant){return grant.principal==principal;}))
        return Enrollment::RESERVED;
    if (authority_revision_==(std::numeric_limits<std::uint64_t>::max)()) return Enrollment::INVALID;
    const auto revision=authority_revision_+1;
    const auto grant=[&](std::string action) {
        AuthorizationGrant issued;
        issued.principal=principal;
        issued.action=std::move(action);
        issued.scope_filter=CommonScope{CommonResourceRef{authority_,"project","*"}};
        issued.active=true;
        issued.granted_at_revision=revision;
        return issued;
    };
    auto read=grant("world:query");
    auto play=grant("world:interact");
    grants_.reserve(grants_.size()+2);
    credentials_.emplace(binding,PrincipalCredentialBinding{"",principal,CommonSnapshotRef{
        CommonResourceRef{authority_,"auth_evidence","cred-"+principal.subject},FormatRevisionU64(revision)}});
    grants_.push_back(std::move(read));
    grants_.push_back(std::move(play));
    initial_revision_known_=true;
    authority_revision_=revision;
    return Enrollment::CREATED;
}

void AuthorizationService::RegisterPrincipalCredential(
        std::string token,
        CommonPrincipalRef principal,
        CommonSnapshotRef evidence_snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (evidence_snapshot.resource.id.empty()) {
        evidence_snapshot = CommonSnapshotRef{
            CommonResourceRef{authority_, "auth_evidence", "cred-" + principal.subject},
            FormatRevisionU64(authority_revision_)};
    }
    credentials_[CredentialBinding(token)] = PrincipalCredentialBinding{
        "", std::move(principal), std::move(evidence_snapshot)};
}

bool AuthorizationService::ResolvePrincipal(
        std::string_view token,
        CommonPrincipalRef& out_principal,
        CommonSnapshotRef* out_evidence) const {
    if (token.empty() || token.starts_with("seat/") || token.starts_with("credential/")) return false;
    return DescribeBinding(CredentialBinding(token),out_principal,out_evidence);
}

std::string AuthorizationService::CredentialBinding(std::string_view token) {
    if (token.starts_with("wlp1-")) return PlayerBinding(token);
    if (token.empty()) return {};
    return "credential/"+Sha256::HashPrefixedHex(token);
}

void AuthorizationService::RenewBootstrap(const CommonPrincipalRef& principal,std::string_view token) {
    const auto key=CredentialBinding(token);
    std::lock_guard<std::mutex> lock(mutex_);
    auto current=std::find_if(credentials_.begin(),credentials_.end(),
        [&](const auto& p){return p.second.principal==principal;});
    if (current==credentials_.end() || key.empty()) return;
    auto binding=current->second;
    std::erase_if(credentials_,[&](const auto& p){return p.second.principal==principal;});
    credentials_.emplace(key,std::move(binding));
}

bool AuthorizationService::DescribeBinding(std::string_view binding,CommonPrincipalRef& out_principal,
                                          CommonSnapshotRef* out_evidence) const {
    if (binding.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it=credentials_.find(std::string(binding));
    if (it == credentials_.end()) return false;
    out_principal = it->second.principal;
    if (out_evidence != nullptr) *out_evidence = it->second.evidence;
    return true;
}

std::uint64_t AuthorizationService::GrantPermission(
        CommonPrincipalRef principal,
        std::string action,
        CommonScope scope_filter,
        std::optional<std::string> expires_at,
        std::optional<CommonSnapshotRef> delegation) {
    std::lock_guard<std::mutex> lock(mutex_);
    initial_revision_known_ = true;
    ++authority_revision_;
    AuthorizationGrant g;
    g.principal = std::move(principal);
    g.action = std::move(action);
    g.scope_filter = std::move(scope_filter);
    g.expires_at = std::move(expires_at);
    g.delegation = std::move(delegation);
    g.active = true;
    g.granted_at_revision = authority_revision_;
    grants_.push_back(std::move(g));
    return authority_revision_;
}

std::uint64_t AuthorizationService::RevokePermission(
        const CommonPrincipalRef& principal,
        std::string_view action,
        const CommonScope& scope_filter
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    initial_revision_known_ = true;
    ++authority_revision_;
    for (auto& g : grants_) {
        if (g.active &&
            g.principal == principal &&
            (g.action == action || g.action == "*") &&
            ScopeMatches(g.scope_filter, scope_filter)) {
            g.active = false;
            g.revoked_at_revision = authority_revision_;
        }
    }
    return authority_revision_;
}

bool AuthorizationService::HasActiveGrant(const CommonPrincipalRef& principal, std::string_view action,
                                          const CommonScope& scope, std::string_view now_timestamp) const {
    std::lock_guard lock(mutex_);
    return available_ && FindActiveGrantLocked(principal, action, scope, now_timestamp) != nullptr;
}

CommonAuthorizationDecision AuthorizationService::EvaluateAuthorization(
        const CommonAuthorizationRequest& req,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++decision_seq_;
    CommonAuthorizationDecision dec;
    dec.decision = CommonResourceRef{authority_, "auth_decision", "dec-" + std::to_string(decision_seq_)};
    dec.principal = req.principal;
    if (!ComputeAuthorizationRequestIdentity(req, dec.request_identity)) {
        dec.request_identity = Sha256::HashPrefixedHex("invalid_auth_req");
    }
    dec.scope = req.scope;
    dec.clock = clock_;
    dec.checked_at = std::string(now_timestamp);
    dec.evidence = FindEvidenceLocked(req.principal);

    if (!available_) {
        dec.outcome = AuthorizationOutcome::UNAVAILABLE;
        if (initial_revision_known_) {
            dec.last_known_authority_revision = FormatRevisionU64(authority_revision_);
        }
        dec.error = CommonServiceError::Make(
            ServiceErrorCode::WL_AUTH_UNAVAILABLE,
            std::string(ToString(req.phase)),
            "Authorization service is currently unavailable",
            req.targets,
            {CommonRecoveryAction{
                "retry_when_authority_available",
                req.operation,
                req.action}});
        decisions_.emplace(dec.decision, dec);
        return dec;
    }

    const AuthorizationGrant* matched = FindActiveGrantLocked(
        req.principal, req.action, req.scope, now_timestamp);
    dec.authority_revision = FormatRevisionU64(authority_revision_);
    if (matched != nullptr) {
        dec.outcome = AuthorizationOutcome::ALLOWED;
        dec.expires_at = matched->expires_at;
        dec.delegation = matched->delegation;
        dec.boundary_guard = CommonResourceRef{
            authority_, "auth_guard", "guard-" + std::to_string(decision_seq_)};
    } else {
        dec.outcome = AuthorizationOutcome::DENIED;
        dec.error = CommonServiceError::Make(
            ServiceErrorCode::WL_AUTH_DENIED,
            std::string(ToString(req.phase)),
            "Principal lacks required permission for action '" + req.action + "'",
            req.targets,
            {CommonRecoveryAction{
                "request_authorization",
                req.operation,
                req.action}});
    }
    decisions_.emplace(dec.decision, dec);
    return dec;
}

std::optional<CommonAuthorizationDecision> AuthorizationService::GetDecision(const CommonResourceRef& ref) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = decisions_.find(ref);
    if (it == decisions_.end()) return std::nullopt;
    return it->second;
}

CommonAuthorizationDecision AuthorizationService::ValidateAuthorizationBoundary(
        const CommonResourceRef& decision_ref,
        const CommonPrincipalRef& current_actor,
        std::string_view required_action,
        const CommonScope& scope,
        const std::vector<CommonResourceRef>& targets,
        AdoptionStage adoption_stage,
        std::string_view now_timestamp) {
    std::optional<CommonAuthorizationDecision> prior;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = decisions_.find(decision_ref);
        if (it != decisions_.end()) prior = it->second;
    }
    const bool already_decided =
        adoption_stage == AdoptionStage::DECIDED || adoption_stage == AdoptionStage::APPLIED;
    if (!already_decided) {
        if (!prior.has_value()) {
            return EvaluateAuthorization(
                CommonAuthorizationRequest{
                    CommonResourceRef{authority_, "operation", "boundary-missing"},
                    current_actor,
                    std::string(required_action),
                    targets,
                    scope,
                    "boundary_check",
                    Sha256::HashPrefixedHex("boundary-missing"),
                    AuthorizationPhase::DECIDE},
                now_timestamp);
        }
        // Prior to durable commit, verify the original principal STILL retains active permission.
        return EvaluateAuthorization(
            CommonAuthorizationRequest{
                CommonResourceRef{authority_, "operation", "boundary-check"},
                prior->principal,
                std::string(required_action),
                targets,
                scope,
                "pre_commit_boundary_check",
                prior->request_identity,
                AuthorizationPhase::DECIDE},
            now_timestamp);
    }

    // Durable adoption decision already stands; check current executor's RECOVER authority.
    CommonAuthorizationDecision rec_dec = EvaluateAuthorization(
        CommonAuthorizationRequest{
            CommonResourceRef{authority_, "operation", "recovery-check"},
            current_actor,
            std::string(required_action),
            targets,
            scope,
            "post_decision_recovery_check",
            prior ? prior->request_identity : Sha256::HashPrefixedHex("post-decided"),
            AuthorizationPhase::RECOVER},
        now_timestamp);
    if (prior && prior->outcome != AuthorizationOutcome::ALLOWED) {
        rec_dec.outcome = AuthorizationOutcome::DENIED;
        rec_dec.error = prior->error;
    }
    return rec_dec;
}

Value AuthorizationService::ToValue() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Value::Object e;
    common_detail::PutField(e, "authority", Value{authority_});
    common_detail::PutField(e, "authority_revision", Value{FormatRevisionU64(authority_revision_)});
    common_detail::PutField(e, "decision_seq", Value{FormatRevisionU64(decision_seq_)});
    common_detail::PutField(e, "available", Value{available_});
    common_detail::PutField(e, "initial_revision_known", Value{initial_revision_known_});
    common_detail::PutField(e, "clock", clock_.ToValue());
    Value::Array creds;
    for (const auto& [tok, binding] : credentials_) {
        PrincipalCredentialBinding copy = binding;
        copy.token = tok;
        creds.push_back(copy.ToValue());
    }
    common_detail::PutField(e, "credentials", Value{std::move(creds)});
    common_detail::PutField(e, "grants", common_detail::ToValueArray(grants_));
    Value::Array decs;
    for (const auto& [ref, dec] : decisions_) {
        (void)ref;
        decs.push_back(dec.ToValue());
    }
    common_detail::PutField(e, "decisions", Value{std::move(decs)});
    return common_detail::MakeObject(std::move(e));
}

bool AuthorizationService::FromValue(const Value& v, AuthorizationService& out) {
    std::string auth;
    std::uint64_t rev = 0;
    std::uint64_t seq = 0;
    bool avail = true;
    bool init_rev_known = true;
    CommonVersionRef clk;
    std::vector<PrincipalCredentialBinding> creds;
    std::vector<AuthorizationGrant> grants;
    std::vector<CommonAuthorizationDecision> decs;
    if (!common_detail::ReadString(v, "authority", auth) ||
        !op_detail::ReadU64String(v, "authority_revision", rev) ||
        !op_detail::ReadU64String(v, "decision_seq", seq) ||
        !common_detail::ReadBool(v, "available", avail) ||
        !common_detail::ReadStruct(v, "clock", clk) ||
        !common_detail::ReadArray(v, "credentials", creds) ||
        !common_detail::ReadArray(v, "grants", grants) ||
        !common_detail::ReadArray(v, "decisions", decs)) {
        return false;
    }
    if (Member(v, "initial_revision_known") != nullptr &&
        !common_detail::ReadBool(v, "initial_revision_known", init_rev_known)) {
        return false;
    }
    AuthorizationService svc(std::move(auth), std::move(clk));
    svc.authority_revision_ = rev;
    svc.decision_seq_ = seq;
    svc.available_ = avail;
    svc.initial_revision_known_ = init_rev_known;
    for (auto& c : creds) {
        std::string tok = std::move(c.token);
        c.token.clear();
        if (!tok.starts_with("seat/") && !tok.starts_with("credential/")) tok=CredentialBinding(tok);
        if (tok.empty() || !svc.credentials_.emplace(std::move(tok),std::move(c)).second) return false;
    }
    svc.grants_ = std::move(grants);
    for (auto& d : decs) {
        svc.decisions_.emplace(d.decision, std::move(d));
    }
    out.TakeLoadedState(std::move(svc));
    return true;
}

bool AuthorizationService::LoadFromFile(const std::string& path) {
    Value doc;
    if (!op_detail::ReadJsonFile(path, doc)) return false;
    return FromValue(doc, *this);
}

void AuthorizationService::TakeLoadedState(AuthorizationService&& other) {
    if (this == &other) return;
    std::scoped_lock lock(mutex_, other.mutex_);
    authority_ = std::move(other.authority_);
    authority_revision_ = other.authority_revision_;
    decision_seq_ = other.decision_seq_;
    available_ = other.available_;
    initial_revision_known_ = other.initial_revision_known_;
    clock_ = std::move(other.clock_);
    credentials_ = std::move(other.credentials_);
    role_policies_ = std::move(other.role_policies_);
    grants_ = std::move(other.grants_);
    decisions_ = std::move(other.decisions_);
}

bool AuthorizationService::ScopeMatches(const CommonScope& granted, const CommonScope& req) noexcept {
    if (granted.project.authority!=req.project.authority || granted.project.kind!=req.project.kind ||
        (granted.project.id!=req.project.id && granted.project.id!="*")) return false;
    if (granted.world && granted.world->id != "*" && (!req.world || *granted.world != *req.world)) return false;
    if (granted.instance && granted.instance->id != "*" && (!req.instance || *granted.instance != *req.instance)) return false;
    if (granted.branch && granted.branch->id != "*" && (!req.branch || *granted.branch != *req.branch)) return false;
    if (granted.application_binding && granted.application_binding->id != "*" &&
        (!req.application_binding || *granted.application_binding != *req.application_binding)) {
        return false;
    }
    return true;
}

std::vector<CommonPrincipalRef> AuthorizationService::AuthorizedSubjects(std::string_view action,const CommonScope& scope,
        std::string_view now_timestamp) const {
    std::lock_guard guard(mutex_);
    std::vector<CommonPrincipalRef> identities;
    if (!available_) return identities;
    std::set<std::pair<std::string,std::string>> seen;
    for (const auto& grant:grants_) {
        if (!grant.active || !PermittedByRoleLocked(grant.principal,action) || (grant.action!=action && grant.action!="*") || !ScopeMatches(grant.scope_filter,scope) ||
            (grant.expires_at && *grant.expires_at<=now_timestamp) || !seen.emplace(grant.principal.authority,grant.principal.subject).second)
            continue;
        identities.push_back(grant.principal);
    }
    return identities;
}

const AuthorizationGrant* AuthorizationService::FindActiveGrantLocked(
        const CommonPrincipalRef& principal,
        std::string_view action,
        const CommonScope& scope,
        std::string_view now_timestamp
    ) const noexcept {
    if (!PermittedByRoleLocked(principal,action)) return nullptr;
    for (const auto& g : grants_) {
        if (!g.active) continue;
        if (!(g.principal == principal)) continue;
        if (g.action != action && g.action != "*") continue;
        if (!ScopeMatches(g.scope_filter, scope)) continue;
        if (g.expires_at.has_value() && *g.expires_at <= now_timestamp) continue;
        return &g;
    }
    return nullptr;
}

CommonSnapshotRef AuthorizationService::FindEvidenceLocked(const CommonPrincipalRef& principal) const {
    for (const auto& [tok, b] : credentials_) {
        (void)tok;
        if (b.principal == principal) return b.evidence;
    }
    return CommonSnapshotRef{
        CommonResourceRef{authority_, "auth_evidence", principal.subject},
        FormatRevisionU64(authority_revision_)};
}

OperationService::OperationService(std::string authority): authority_(std::move(authority)) {}

void OperationService::SetPersistFailureHook(OperationService::PersistHook hook) {
    std::lock_guard<std::mutex> lock(mutex_);
    persist_hook_ = std::move(hook);
}

bool OperationService::SetPersistenceDirectory(const std::string& dir) {
    if (!IsValidPathString(dir)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = dir;
    std::error_code ec;
    std::filesystem::create_directories(::worldloom::core::PlatformPath(dir), ec);
    return !ec;
}

bool OperationService::SaveToDirectory(const std::string& dir) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return SaveLocked(dir);
}

bool OperationService::LoadFromDirectory(const std::string& dir) {
    if (!IsValidPathString(dir)) return false;
    Value doc;
    const std::string file_path = (::worldloom::core::PlatformPath(dir) / "operations.json").string();
    if (!op_detail::ReadJsonFile(file_path, doc)) return false;
    return FromValue(doc, *this, dir);
}

CommonToolResult OperationService::SubmitOrReplayMutation(
        std::string_view tool,
        const CommonPrincipalRef& principal,
        const CommonRequestContext& context,
        const Value& input,
        AuthorizationService& auth,
        std::string_view required_action,
        std::vector<CommonResourceRef> targets,
        std::string_view now_timestamp, bool replay_only) {
    CommonToolResult res;
    if (!context.business_key.has_value() || context.business_key->empty()) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Mutation request requires a non-empty business_key",
            std::move(targets));
        return res;
    }
    // expected must list each target at most once.
    std::set<CommonResourceRef> seen_expected;
    for (const auto& exp : context.expected) {
        if (!seen_expected.insert(exp.resource).second) {
            res.error = CommonServiceError::Make(
                ServiceErrorCode::WL_SCHEMA_INVALID,
                "accept",
                "Duplicate target in context.expected",
                {exp.resource});
            return res;
        }
    }
    if (targets.empty()) {
        targets.push_back(context.scope.project);
    }

    std::string input_identity;
    if (!ComputeOperationInputIdentity(
            tool, "1", principal, context, input, input_identity)) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Failed to canonicalize operation input identity",
            std::move(targets));
        return res;
    }

    const BusinessKeyTuple key{
        principal.authority,
        principal.subject,
        op_detail::CanonicalScopeKey(context.scope),
        std::string(tool),
        *context.business_key};

    std::lock_guard<std::mutex> lock(mutex_);
    const auto existing_it = business_key_index_.find(key);
    if (existing_it != business_key_index_.end()) {
        const auto& record = records_.at(existing_it->second);
        if (record.snapshot.input_identity != input_identity) {
            res.error = CommonServiceError::Make(
                ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                "accept",
                "Business key already exists with different canonical inputs",
                targets,
                {CommonRecoveryAction{"read_existing_operation", record.snapshot.operation, "operation:read"}});
            return res;
        }
        // Replay: check DELIVER authorization.
        const auto deliver_dec = auth.EvaluateAuthorization(
            CommonAuthorizationRequest{
                record.snapshot.operation,
                principal,
                "operation:deliver",
                targets,
                context.scope,
                context.purpose,
                input_identity,
                AuthorizationPhase::DELIVER},
            now_timestamp);
        if (deliver_dec.outcome != AuthorizationOutcome::ALLOWED) {
            res.error = deliver_dec.error;
            return res;
        }
        if (!auth.HasActiveGrant(principal,required_action,context.scope,now_timestamp)) {
            res.error=CommonServiceError::Make(ServiceErrorCode::WL_AUTH_DENIED,"deliver","原操作授权已变化",targets);
            return res;
        }
        res.operation = record.snapshot;
        if (record.snapshot.status == OperationStatus::COMPLETED) {
            res.data = record.result_data;
        }
        if (record.snapshot.error) {
            res.error = record.snapshot.error;
        }
        return res;
    }

    if (replay_only) return res;
    const CommonResourceRef candidate_op{
        authority_, "operation", "op-" + std::to_string(next_op_seq_ + 1)};
    const auto accept_dec = auth.EvaluateAuthorization(
        CommonAuthorizationRequest{
            candidate_op,
            principal,
            std::string(required_action),
            targets,
            context.scope,
            context.purpose,
            input_identity,
            AuthorizationPhase::ACCEPT},
        now_timestamp);
    if (accept_dec.outcome != AuthorizationOutcome::ALLOWED) {
        res.error = accept_dec.error;
        return res;
    }

    if (context.parent_operation) {
        const auto parent=records_.find(*context.parent_operation);
        if (parent==records_.end() || parent->second.scope!=context.scope || parent->second.snapshot.principal!=principal ||
            parent->second.snapshot.cancel_requested) {
            res.error=CommonServiceError::Make(ServiceErrorCode::WL_RULE_REJECTED,"accept","上级操作当前不接受该步骤",targets);
            return res;
        }
    }
    ++next_op_seq_;
    StoredOperation record;
    record.required_action=required_action;
    record.parent=context.parent_operation;
    record.revision_num = 1;
    record.scope = context.scope;
    record.snapshot.operation = candidate_op;
    record.snapshot.revision = "1";
    record.snapshot.principal = principal;
    record.snapshot.tool = std::string(tool);
    record.snapshot.input_identity = input_identity;
    record.snapshot.status = OperationStatus::QUEUED;
    record.snapshot.cancel_requested = false;
    record.snapshot.adoption.stage = AdoptionStage::NOT_DECIDED;
    if (context.parent_operation) {
        auto parent_it = records_.find(*context.parent_operation);
        if (parent_it != records_.end()) {
            parent_it->second.snapshot.children.push_back(candidate_op);
            ++parent_it->second.revision_num;
            parent_it->second.snapshot.revision = FormatRevisionU64(parent_it->second.revision_num);
        }
    }
    records_.emplace(candidate_op, record);
    business_key_index_.emplace(key, candidate_op);
    (void)PersistIfConfiguredLocked(candidate_op);
    res.operation = records_.at(candidate_op).snapshot;
    return res;
}

bool OperationService::TransitionStatus(
        const CommonResourceRef& op_ref,
        OperationStatus next_status,
        std::optional<CommonWaitCondition> wait_cond,
        std::optional<CommonServiceError> err,
        std::optional<CommonTypedValue> result_data,
        std::vector<CommonVersionRef> artifacts,
        CommonToolResult* out_result) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(op_ref);
    if (it == records_.end()) return false;
    auto& rec = it->second;
    if (!IsLegalTransition(rec.snapshot.status, next_status)) return false;

    if (next_status == OperationStatus::WAITING && !wait_cond.has_value()) return false;
    if ((next_status == OperationStatus::REJECTED ||
         next_status == OperationStatus::FAILED ||
         next_status == OperationStatus::RESULT_UNKNOWN) &&
        !err.has_value()) {
        return false;
    }
    if ((next_status == OperationStatus::REJECTED ||
         next_status == OperationStatus::CANCELLED) &&
        rec.snapshot.adoption.stage != AdoptionStage::NOT_APPLICABLE &&
        rec.snapshot.adoption.stage != AdoptionStage::NOT_DECIDED) {
        return false;
    }
    if (next_status == OperationStatus::CANCELLED && !rec.snapshot.cancel_requested) {
        return false;
    }

    rec.snapshot.status = next_status;
    if (next_status == OperationStatus::WAITING) {
        rec.snapshot.wait = std::move(wait_cond);
    } else {
        rec.snapshot.wait.reset();
    }
    if (err) {
        rec.snapshot.error = std::move(err);
    } else if (next_status == OperationStatus::COMPLETED || next_status == OperationStatus::RUNNING) {
        rec.snapshot.error.reset();
    }
    if (!artifacts.empty()) {
        rec.snapshot.artifacts = std::move(artifacts);
    }
    if (result_data) {
        rec.result_data = std::move(result_data);
    }
    ++rec.revision_num;
    rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
    (void)PersistIfConfiguredLocked(op_ref);
    if (out_result != nullptr) {
        out_result->contract_version = "1";
        out_result->operation = rec.snapshot;
        if (next_status == OperationStatus::COMPLETED) out_result->data = rec.result_data;
        out_result->error = rec.snapshot.error;
    }
    return true;
}

bool OperationService::RecordAdoptionDecision(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& decision_ref
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(op_ref);
    if (it == records_.end()) return false;
    auto& rec = it->second;
    if (rec.snapshot.status == OperationStatus::CANCELLED ||
        rec.snapshot.status == OperationStatus::REJECTED) {
        return false;
    }
    rec.snapshot.adoption.stage = AdoptionStage::DECIDED;
    rec.snapshot.adoption.decision = decision_ref;
    ++rec.revision_num;
    rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
    (void)PersistIfConfiguredLocked(op_ref);
    return true;
}

CommonToolResult OperationService::RecordAdoptionApplied(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& decision_ref,
        std::vector<CommonSnapshotRef> boundaries,
        std::vector<CommonResourceRef> receipts,
        std::vector<CommonVersionRef> artifacts,
        std::optional<CommonTypedValue> result_data,
        std::vector<CommonPersistenceReceipt> persistence_receipts
    ) {
    CommonToolResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(op_ref);
    if (it == records_.end()) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "adopt",
            "Unknown operation reference",
            {op_ref});
        return res;
    }
    auto& rec = it->second;
    if (boundaries.empty() || receipts.empty()) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "adopt",
            "Applied adoption requires at least one boundary and receipt",
            {op_ref});
        return res;
    }
    rec.snapshot.adoption.stage = AdoptionStage::APPLIED;
    rec.snapshot.adoption.decision = decision_ref;
    rec.snapshot.adoption.boundaries = std::move(boundaries);
    rec.snapshot.adoption.receipts = std::move(receipts);
    rec.snapshot.artifacts = std::move(artifacts);
    rec.result_data = std::move(result_data);
    rec.snapshot.persistence = std::move(persistence_receipts);

    const bool any_persist_failed = std::any_of(
        rec.snapshot.persistence.begin(),
        rec.snapshot.persistence.end(),
        [](const CommonPersistenceReceipt& r) { return r.status == PersistenceStatus::FAILED; });

    ++rec.revision_num;
    rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
    rec.snapshot.status = OperationStatus::COMPLETED;
    rec.snapshot.error.reset();

    const bool disk_ok = !any_persist_failed && PersistIfConfiguredLocked(op_ref);
    if (!disk_ok) {
        rec.snapshot.status = OperationStatus::FAILED;
        rec.snapshot.error = CommonServiceError::Make(
            ServiceErrorCode::WL_PERSISTENCE_FAILED,
            "persist",
            "World adoption succeeded, but durable persistence failed; recover via original operation",
            {op_ref},
            {CommonRecoveryAction{"recover_operation_persistence", op_ref, "operation:recover"}});
        res.operation = rec.snapshot;
        res.error = rec.snapshot.error;
        return res;
    }

    res.operation = rec.snapshot;
    res.data = rec.result_data;
    return res;
}

CommonToolResult OperationService::RequestCancel(
        const CommonResourceRef& target_op_ref,
        const CommonResourceRef& cancel_op_ref,
        bool pre_decision_cleanup_confirmed
    ) {
    CommonToolResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(target_op_ref);
    if (it == records_.end()) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "cancel",
            "Operation to cancel was not found",
            {target_op_ref});
        return res;
    }
    auto& rec = it->second;
    rec.snapshot.cancel_requested = true;
    rec.snapshot.cancel_operation = cancel_op_ref;
    const bool before_decision =
        rec.snapshot.adoption.stage == AdoptionStage::NOT_APPLICABLE ||
        rec.snapshot.adoption.stage == AdoptionStage::NOT_DECIDED;
    if (!before_decision) {
        ++rec.revision_num;
        rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
        (void)PersistIfConfiguredLocked(target_op_ref);
        res.operation = rec.snapshot;
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_RULE_REJECTED,
            "cancel",
            "Adoption decision already exists; post-decision effect changes require a new compensation operation",
            {target_op_ref},
            {CommonRecoveryAction{"submit_compensation_operation", target_op_ref, "operation:mutate"}});
        return res;
    }
    if (pre_decision_cleanup_confirmed &&
        IsLegalTransition(rec.snapshot.status, OperationStatus::CANCELLED)) {
        rec.snapshot.status = OperationStatus::CANCELLED;
    }
    ++rec.revision_num;
    rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
    (void)PersistIfConfiguredLocked(target_op_ref);
    res.operation = rec.snapshot;
    return res;
}

bool OperationService::MarkResultUnknown(
        const CommonResourceRef& op_ref,
        std::string reason
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(op_ref);
    if (it == records_.end()) return false;
    auto& rec = it->second;
    if (!IsLegalTransition(rec.snapshot.status, OperationStatus::RESULT_UNKNOWN)) return false;
    rec.snapshot.status = OperationStatus::RESULT_UNKNOWN;
    rec.snapshot.error = CommonServiceError::Make(
        ServiceErrorCode::WL_RESULT_UNKNOWN,
        "execute",
        std::move(reason),
        {op_ref},
        {CommonRecoveryAction{"recover_operation", op_ref, "operation:recover"}});
    ++rec.revision_num;
    rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
    (void)PersistIfConfiguredLocked(op_ref);
    return true;
}

CommonToolResult OperationService::RecoverOperation(
        const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,
        AuthorizationService& auth,
        const OperationService::RecoveryVerifier& verifier,
        std::optional<std::string> retry_business_key,
        std::string_view now_timestamp,const CommonScope* scope) {
    CommonToolResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = ResolveLookupLocked(lookup,principal,scope);
    if (!found) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "recover",
            "Target operation could not be resolved",
            lookup.operation ? std::vector<CommonResourceRef>{*lookup.operation} : std::vector<CommonResourceRef>{});
        return res;
    }
    auto& rec = *found;
    const auto auth_dec = auth.EvaluateAuthorization(
        CommonAuthorizationRequest{
            rec.snapshot.operation,
            principal,
            "operation:recover",
            {rec.snapshot.operation},
            rec.scope,
            "recover_operation",
            rec.snapshot.input_identity,
            AuthorizationPhase::RECOVER},
        now_timestamp);
    if (auth_dec.outcome != AuthorizationOutcome::ALLOWED) {
        res.operation = rec.snapshot;
        res.error = auth_dec.error;
        return res;
    }

    if (rec.snapshot.status == OperationStatus::RESULT_UNKNOWN && verifier) {
        std::optional<CommonTypedValue> verified_data = rec.result_data;
        std::optional<CommonServiceError> verified_err;
        const OperationStatus resolved = verifier(rec.snapshot, verified_data, verified_err);
        rec.snapshot.status = resolved;
        if (verified_data) rec.result_data = std::move(verified_data);
        if (resolved == OperationStatus::COMPLETED) {
            rec.snapshot.error.reset();
        } else if (verified_err) {
            rec.snapshot.error = std::move(verified_err);
        }
        ++rec.revision_num;
        rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
        (void)PersistIfConfiguredLocked(rec.snapshot.operation);
    } else if ((rec.snapshot.status == OperationStatus::FAILED) &&
               rec.snapshot.adoption.stage == AdoptionStage::APPLIED) {
        // Re-attempt persisting applied results without re-running execution.
        const auto prev_status = rec.snapshot.status;
        const auto prev_error = rec.snapshot.error;
        const auto prev_revision_num = rec.revision_num;
        const auto prev_revision = rec.snapshot.revision;
        const auto prev_persistence = rec.snapshot.persistence;
        for (auto& p : rec.snapshot.persistence) {
            p.status = PersistenceStatus::CONFIRMED;
        }
        rec.snapshot.status = OperationStatus::COMPLETED;
        rec.snapshot.error.reset();
        ++rec.revision_num;
        rec.snapshot.revision = FormatRevisionU64(rec.revision_num);
        if (!PersistIfConfiguredLocked(rec.snapshot.operation)) {
            rec.snapshot.status = prev_status;
            rec.snapshot.error = prev_error;
            rec.revision_num = prev_revision_num;
            rec.snapshot.revision = prev_revision;
            rec.snapshot.persistence = prev_persistence;
        }
    } else if (rec.snapshot.status == OperationStatus::FAILED && retry_business_key.has_value()) {
        const BusinessKeyTuple retry_key{principal.authority,principal.subject,op_detail::CanonicalScopeKey(rec.scope),
            rec.snapshot.tool,*retry_business_key};
        const auto prior=business_key_index_.find(retry_key);
        if (retry_business_key->empty() || prior!=business_key_index_.end() || rec.snapshot.recovery_operation) {
            if (prior!=business_key_index_.end() && rec.snapshot.recovery_operation==prior->second) {
                res.operation=records_.at(prior->second).snapshot;
                return res;
            }
            res.error=CommonServiceError::Make(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,"recover",
                "请先读取原操作已关联的恢复请求",{rec.snapshot.operation});
            return res;
        }
        ++next_op_seq_;
        CommonResourceRef retry_ref{authority_, "operation", "op-" + std::to_string(next_op_seq_)};
        StoredOperation retry_op;
        retry_op.revision_num = 1;
        retry_op.scope = rec.scope;
        retry_op.required_action=rec.required_action;
        retry_op.parent=rec.snapshot.operation;
        retry_op.snapshot.operation = retry_ref;
        retry_op.snapshot.revision = "1";
        retry_op.snapshot.principal = principal;
        retry_op.snapshot.tool = rec.snapshot.tool;
        retry_op.snapshot.input_identity = rec.snapshot.input_identity;
        retry_op.snapshot.status = OperationStatus::QUEUED;
        retry_op.snapshot.adoption.stage = AdoptionStage::NOT_DECIDED;
        rec.snapshot.recovery_operation = retry_ref;
        rec.snapshot.children.push_back(retry_ref);
        ++rec.revision_num;
        rec.snapshot.revision = FormatRevisionU64(rec.revision_num);

        records_.emplace(retry_ref, retry_op);
        business_key_index_.emplace(retry_key, retry_ref);
        (void)PersistIfConfiguredLocked(retry_ref);
        res.operation = records_.at(retry_ref).snapshot;
        return res;
    }

    res.operation = rec.snapshot;
    if (rec.snapshot.status == OperationStatus::COMPLETED) res.data = rec.result_data;
    if (rec.snapshot.error) res.error = rec.snapshot.error;
    return res;
}

bool OperationService::LinkRecoveryOperation(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& recovery_op_ref
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(op_ref);
    if (it == records_.end()) return false;
    it->second.snapshot.recovery_operation = recovery_op_ref;
    if (std::find(it->second.snapshot.children.begin(),
                  it->second.snapshot.children.end(),
                  recovery_op_ref) == it->second.snapshot.children.end()) {
        it->second.snapshot.children.push_back(recovery_op_ref);
    }
    ++it->second.revision_num;
    it->second.snapshot.revision = FormatRevisionU64(it->second.revision_num);
    return PersistIfConfiguredLocked(op_ref);
}

CommonToolResult OperationService::GetOperation(
        const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,
        AuthorizationService& auth,
        std::string_view now_timestamp,const CommonScope* scope) {
    CommonToolResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    auto* rec = ResolveLookupLocked(lookup,principal,scope);
    if (!rec) {
        res.error = CommonServiceError::Make(
            ServiceErrorCode::WL_SCHEMA_INVALID,
            "deliver",
            "Operation not found",
            lookup.operation ? std::vector<CommonResourceRef>{*lookup.operation} : std::vector<CommonResourceRef>{});
        return res;
    }
    const auto dec = auth.EvaluateAuthorization(
        CommonAuthorizationRequest{
            rec->snapshot.operation,
            principal,
            "operation:read",
            {rec->snapshot.operation},
            rec->scope,
            "get_operation",
            rec->snapshot.input_identity,
            AuthorizationPhase::DELIVER},
        now_timestamp);
    if (dec.outcome != AuthorizationOutcome::ALLOWED) {
        res.error = dec.error;
        return res;
    }
    res.operation=rec->snapshot;
    if (rec->snapshot.status==OperationStatus::COMPLETED && rec->result_data) {
        if (auth.HasActiveGrant(principal,"operation:deliver",rec->scope,now_timestamp) &&
            (rec->required_action.empty() || auth.HasActiveGrant(principal,rec->required_action,rec->scope,now_timestamp)))
            res.data=rec->result_data;
    }
    if (rec->snapshot.error) res.error = rec->snapshot.error;
    return res;
}

Value OperationService::ToValue() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ToValueLocked();
}

bool OperationService::FromValue(
        const Value& v,
        OperationService& out,
        std::string new_dir) {
    std::string auth;
    std::uint64_t seq = 0;
    const Value* recs_val = Member(v, "records");
    const Value* bkeys_val = Member(v, "business_keys");
    const auto* recs_arr = recs_val ? std::get_if<Value::Array>(&recs_val->data) : nullptr;
    const auto* bkeys_arr = bkeys_val ? std::get_if<Value::Array>(&bkeys_val->data) : nullptr;
    if (!common_detail::ReadString(v, "authority", auth) ||
        !op_detail::ReadU64String(v, "next_op_seq", seq) ||
        recs_arr == nullptr || bkeys_arr == nullptr) {
        return false;
    }
    OperationService svc(std::move(auth));
    svc.next_op_seq_ = seq;
    svc.directory_ = std::move(new_dir);
    for (const auto& item : *recs_arr) {
        StoredOperation rec;
        if (!StoredOperation::FromValue(item, rec)) return false;
        svc.records_.emplace(rec.snapshot.operation, std::move(rec));
    }
    for (const auto& bk_item : *bkeys_arr) {
        std::string pa, ps, sc, tl, bk;
        CommonResourceRef op_ref;
        if (!common_detail::ReadString(bk_item, "principal_authority", pa) ||
            !common_detail::ReadString(bk_item, "principal_subject", ps) ||
            !common_detail::ReadString(bk_item, "scope_key", sc) ||
            !common_detail::ReadString(bk_item, "tool", tl) ||
            !common_detail::ReadString(bk_item, "business_key", bk) ||
            !common_detail::ReadStruct(bk_item, "operation", op_ref)) {
            return false;
        }
        svc.business_key_index_.emplace(BusinessKeyTuple{pa, ps, sc, tl, bk}, op_ref);
    }
    out.TakeLoadedState(std::move(svc));
    return true;
}

void OperationService::TakeLoadedState(OperationService&& svc) {
    if (this == &svc) return;
    std::scoped_lock lock(mutex_, svc.mutex_);
    authority_ = std::move(svc.authority_);
    next_op_seq_ = svc.next_op_seq_;
    directory_ = std::move(svc.directory_);
    records_ = std::move(svc.records_);
    business_key_index_ = std::move(svc.business_key_index_);
}

bool OperationService::IsLegalTransition(OperationStatus from, OperationStatus to) noexcept {
    switch (from) {
        case OperationStatus::QUEUED:
            return to == OperationStatus::RUNNING || to == OperationStatus::WAITING ||
                   to == OperationStatus::CANCELLED || to == OperationStatus::REJECTED ||
                   to == OperationStatus::FAILED;
        case OperationStatus::RUNNING:
            return to == OperationStatus::WAITING || to == OperationStatus::CANDIDATE_READY ||
                   to == OperationStatus::COMPLETED || to == OperationStatus::REJECTED ||
                   to == OperationStatus::FAILED || to == OperationStatus::CANCELLED ||
                   to == OperationStatus::RESULT_UNKNOWN;
        case OperationStatus::WAITING:
            return to == OperationStatus::RUNNING || to == OperationStatus::REJECTED ||
                   to == OperationStatus::FAILED || to == OperationStatus::CANCELLED ||
                   to == OperationStatus::RESULT_UNKNOWN;
        case OperationStatus::CANDIDATE_READY:
            return to == OperationStatus::RUNNING || to == OperationStatus::WAITING ||
                   to == OperationStatus::COMPLETED || to == OperationStatus::REJECTED ||
                   to == OperationStatus::FAILED || to == OperationStatus::CANCELLED ||
                   to == OperationStatus::RESULT_UNKNOWN;
        case OperationStatus::RESULT_UNKNOWN:
            return to != OperationStatus::QUEUED && to != OperationStatus::RESULT_UNKNOWN;
        case OperationStatus::COMPLETED:
        case OperationStatus::REJECTED:
        case OperationStatus::FAILED:
        case OperationStatus::CANCELLED:
            return false;
    }
    return false;
}

OperationService::StoredOperation* OperationService::ResolveLookupLocked(const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,const CommonScope* scope) {
    const auto find=[&](const CommonResourceRef& op)->StoredOperation* {
        const auto it=records_.find(op);
        if (it==records_.end() || it->second.snapshot.principal!=principal || (scope && it->second.scope!=*scope))
            return nullptr;
        return &it->second;
    };
    if (lookup.operation) return find(*lookup.operation);
    if (!lookup.tool || !lookup.business_key || lookup.business_key->empty()) return nullptr;
    if (scope) {
        const BusinessKeyTuple key{principal.authority,principal.subject,op_detail::CanonicalScopeKey(*scope),
            *lookup.tool,*lookup.business_key};
        const auto hit=business_key_index_.find(key);
        return hit==business_key_index_.end()?nullptr:find(hit->second);
    }
    StoredOperation* selected=nullptr;
    for (const auto& [key,op]:business_key_index_) {
        if (key.principal_authority!=principal.authority || key.principal_subject!=principal.subject ||
            key.tool!=*lookup.tool || key.business_key!=*lookup.business_key) continue;
        if (selected) return nullptr;
        selected=find(op);
    }
    return selected;
}

Value OperationService::ListOperations(const CommonPrincipalRef& principal,const CommonScope& scope,
        std::string_view tool,std::string_view status,std::uint64_t before,std::uint64_t limit,
        AuthorizationService& auth,std::string_view now_timestamp) const {
    std::lock_guard<std::mutex> lock(mutex_);
    Value::Array items;
    std::uint64_t cursor{};
    if (auth.HasActiveGrant(principal,"operation:read",scope,now_timestamp)) {
        const auto first=before?(std::min)(next_op_seq_,before-1):next_op_seq_;
        for (auto i=first;i>0;--i) {
            const auto found=records_.find(CommonResourceRef{authority_,"operation","op-"+FormatRevisionU64(i)});
            if (found==records_.end()) continue;
            const auto& entry=found->second;
            const auto& op=entry.snapshot;
            if (op.principal!=principal || entry.scope!=scope || (!tool.empty() && op.tool!=tool) ||
                (!status.empty() && ToString(op.status)!=status)) continue;
            if (items.size()>=limit) {cursor=i+1;break;}
            Value::Object row{{"operation",op.operation.ToValue()},{"revision",Value(op.revision)},
                {"tool",Value(op.tool)},{"status",Value(std::string(ToString(op.status)))},
                {"adoption_stage",Value(std::string(ToString(op.adoption.stage)))},
                {"cancel_requested",Value(op.cancel_requested)},{"child_count",Value(FormatRevisionU64(op.children.size()))}};
            if (entry.parent) row.emplace_back("parent_operation",entry.parent->ToValue());
            if (op.error) row.emplace_back("problem",Value(op.error->reason));
            items.emplace_back(std::move(row));
        }
    }
    Value::Object page{{"items",Value(std::move(items))}};
    if (cursor) page.emplace_back("next_cursor",Value(FormatRevisionU64(cursor)));
    return Value(std::move(page));
}

Value OperationService::ToValueLocked() const {
    Value::Object e;
    common_detail::PutField(e, "authority", Value{authority_});
    common_detail::PutField(e, "next_op_seq", Value{FormatRevisionU64(next_op_seq_)});
    Value::Array recs;
    for (const auto& [op_ref, rec] : records_) {
        (void)op_ref;
        recs.push_back(rec.ToValue());
    }
    common_detail::PutField(e, "records", Value{std::move(recs)});
    Value::Array bks;
    for (const auto& [tup, op_ref] : business_key_index_) {
        Value::Object bk_obj;
        common_detail::PutField(bk_obj, "principal_authority", Value{tup.principal_authority});
        common_detail::PutField(bk_obj, "principal_subject", Value{tup.principal_subject});
        common_detail::PutField(bk_obj, "scope_key", Value{tup.scope_key});
        common_detail::PutField(bk_obj, "tool", Value{tup.tool});
        common_detail::PutField(bk_obj, "business_key", Value{tup.business_key});
        common_detail::PutField(bk_obj, "operation", op_ref.ToValue());
        bks.push_back(common_detail::MakeObject(std::move(bk_obj)));
    }
    common_detail::PutField(e, "business_keys", Value{std::move(bks)});
    return common_detail::MakeObject(std::move(e));
}

bool OperationService::SaveLocked(const std::string& dir) const {
    if (!IsValidPathString(dir)) return false;
    const std::string path = (::worldloom::core::PlatformPath(dir) / "operations.json").string();
    return op_detail::WriteJsonFileAtomically(path, ToValueLocked());
}

bool OperationService::PersistIfConfiguredLocked(const CommonResourceRef& op_ref) const {
    if (persist_hook_) {
        const auto it = records_.find(op_ref);
        if (it != records_.end() && !persist_hook_(it->second.snapshot)) {
            return false;
        }
    }
    if (!directory_.empty()) {
        return SaveLocked(directory_);
    }
    return true;
}

bool BudgetService::CreateRootBudget(
        CommonResourceRef budget_ref,
        CommonResourceRef source_ref,
        std::string unit,
        std::uint64_t limit,
        CommonServiceError* err_out,std::optional<CommonScope> scope) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (budgets_.contains(budget_ref)) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_CONTENT_CONFLICT,
                "budget",
                "Root budget already exists",
                {budget_ref});
        }
        return false;
    }
    BudgetRecord b;
    b.budget_ref = std::move(budget_ref);
    b.source_ref = std::move(source_ref);
    b.mode = BudgetDerivationMode::INDEPENDENT;
    b.unit = std::move(unit);
    b.limit = limit;
    b.execution_cap = limit;
    if (scope) b.bound_world_branches.push_back(*scope);
    budgets_.emplace(b.budget_ref, std::move(b));
    return true;
}

bool BudgetService::DeriveChildBudget(
        CommonResourceRef child_ref,
        const CommonResourceRef& parent_ref,
        BudgetDerivationMode mode,
        std::uint64_t limit,
        CommonServiceError* err_out,std::optional<CommonScope> scope) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode == BudgetDerivationMode::INDEPENDENT || budgets_.contains(child_ref)) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_SCHEMA_INVALID,
                "budget",
                "Invalid derivation mode or duplicate child budget",
                {child_ref});
        }
        return false;
    }
    auto pit = budgets_.find(parent_ref);
    if (pit == budgets_.end() || pit->second.closed || !pit->second.active || (scope && !pit->second.Covers(*scope))) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_SCHEMA_INVALID,
                "budget",
                "Parent budget unavailable or closed",
                {parent_ref});
        }
        return false;
    }
    auto& parent = pit->second;
    if (mode == BudgetDerivationMode::PREALLOCATED_SHARE) {
        if (parent.Available() < limit) {
            if (err_out) {
                *err_out = CommonServiceError::Make(
                    ServiceErrorCode::WL_BUDGET_EXHAUSTED,
                    "budget",
                    "Parent budget available capacity " + std::to_string(parent.Available()) +
                        " is below requested preallocated share " + std::to_string(limit),
                    {parent.source_ref, parent_ref});
            }
            return false;
        }
        auto adjusted=parent;
        adjusted.child_preallocated_reserved+=limit;
        if (!UpdateBudgetLocked(std::move(adjusted))) {
            if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_BUDGET_EXHAUSTED,
                "budget","上级共享额度不足",{parent_ref});
            return false;
        }
    }
    BudgetRecord child;
    child.budget_ref = std::move(child_ref);
    child.source_ref = parent.source_ref;
    child.parent_budget = parent_ref;
    child.mode = mode;
    child.unit = parent.unit;
    if (scope) child.bound_world_branches.push_back(*scope);
    else child.bound_world_branches=parent.bound_world_branches;
    child.limit = limit;
    child.execution_cap = limit;
    budgets_.emplace(child.budget_ref, std::move(child));
    return true;
}

bool BudgetService::CloseChildBudget(
        const CommonResourceRef& child_ref,
        CommonServiceError* err_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto cit = budgets_.find(child_ref);
    if (cit == budgets_.end() || !cit->second.parent_budget) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_SCHEMA_INVALID,
                "budget",
                "Child budget not found",
                {child_ref});
        }
        return false;
    }
    auto& child = cit->second;
    if (child.closed) return true;
    if (child.direct_reserved || child.child_preallocated_reserved ||
        std::any_of(budgets_.begin(),budgets_.end(),[&](const auto& item) {
            return item.second.parent_budget==child_ref && !item.second.closed;
        })) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_RULE_REJECTED,
                "budget",
                "Cannot close child budget with unsettled active reservations",
                {child_ref});
        }
        return false;
    }
    auto closed=child;
    closed.closed=true;
    closed.active=false;
    if (!UpdateBudgetLocked(std::move(closed))) {
        if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_RULE_REJECTED,
            "budget","上级预算持有额与当前预算不一致",{child_ref});
        return false;
    }
    return true;
}

bool BudgetService::ReserveBudget(
        std::string reservation_id,
        const CommonResourceRef& budget_ref,
        const CommonResourceRef& operation_ref,
        std::uint64_t amount,
        AdmissionShortfallPolicy shortfall_policy,
        std::optional<std::string> business_key,
        BudgetReservation* out_reservation,
        CommonServiceError* err_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (business_key) {
        const auto bk_it = reserve_bkey_index_.find(*business_key);
        if (bk_it != reserve_bkey_index_.end()) {
            const auto& existing=reservations_.at(bk_it->second);
            if (existing.budget_ref!=budget_ref || existing.operation_ref!=operation_ref ||
                existing.reserved_amount!=amount || existing.reservation_id!=reservation_id) {
                if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                    "budget","预算业务键对应另一项预留",{budget_ref});
                return false;
            }
            if (out_reservation) *out_reservation=existing;
            return existing.state!=ReservationState::WAITING_CAPACITY && !existing.cancel_requested;
        }
    }
    if (reservations_.contains(reservation_id)) {
        const auto& existing=reservations_.at(reservation_id);
        if (existing.budget_ref!=budget_ref || existing.operation_ref!=operation_ref || existing.reserved_amount!=amount) {
            if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                "budget","预留编号已有不同的计量内容",{budget_ref});
            return false;
        }
        if (out_reservation) *out_reservation=existing;
        return existing.state!=ReservationState::WAITING_CAPACITY && !existing.cancel_requested;
    }
    auto bit = budgets_.find(budget_ref);
    if (bit == budgets_.end() || bit->second.closed || !bit->second.active) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_SCHEMA_INVALID,
                "budget",
                "Target budget unavailable",
                {budget_ref});
        }
        return false;
    }
    auto& b = bit->second;
    if (!HoldLocked(budget_ref,amount)) {
        if (shortfall_policy == AdmissionShortfallPolicy::WAIT_FOR_CAPACITY) {
            BudgetReservation waiting;
            waiting.reservation_id = std::move(reservation_id);
            waiting.budget_ref = budget_ref;
            waiting.source_ref = b.source_ref;
            waiting.operation_ref = operation_ref;
            waiting.reserved_amount = amount;
            waiting.state = ReservationState::WAITING_CAPACITY;
            reservations_.emplace(waiting.reservation_id, waiting);
            if (business_key) reserve_bkey_index_.emplace(*business_key, waiting.reservation_id);
            if (out_reservation) *out_reservation = waiting;
            return false;
        }
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_BUDGET_EXHAUSTED,
                "budget",
                "Requested budget reservation exceeds available quota",
                {b.source_ref, budget_ref});
        }
        return false;
    }

    BudgetReservation r;
    r.reservation_id = std::move(reservation_id);
    r.budget_ref = budget_ref;
    r.source_ref = b.source_ref;
    r.operation_ref = operation_ref;
    r.reserved_amount = amount;
    r.state = ReservationState::ADMITTED_UNSENT;
    reservations_.emplace(r.reservation_id, r);
    if (business_key) reserve_bkey_index_.emplace(*business_key, r.reservation_id);
    if (out_reservation) *out_reservation = r;
    return true;
}

bool BudgetService::MarkReservationInFlight(
        std::string_view reservation_id,
        std::string execution_id
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return false;
    if (it->second.state != ReservationState::ADMITTED_UNSENT) return false;
    it->second.state = ReservationState::IN_FLIGHT;
    it->second.execution_id = std::move(execution_id);
    return true;
}

bool BudgetService::MarkMeteringUnknown(std::string_view reservation_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return false;
    if (it->second.state != ReservationState::IN_FLIGHT &&
        it->second.state != ReservationState::METERING_PENDING_VERIFICATION) {
        return false;
    }
    it->second.state = ReservationState::METERING_PENDING_VERIFICATION;
    return true;
}

bool BudgetService::CancelReservation(
        std::string_view reservation_id,
        std::optional<std::string> cancel_business_key,
        BudgetReservation* out_reservation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel_business_key) {
        const auto bk_it = cancel_bkey_index_.find(*cancel_business_key);
        if (bk_it != cancel_bkey_index_.end()) {
            if (bk_it->second!=reservation_id) return false;
            if (out_reservation) *out_reservation = reservations_.at(bk_it->second);
            return true;
        }
    }
    auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return false;
    auto& r = it->second;
    r.cancel_requested = true;
    if (r.state == ReservationState::RELEASED_UNUSED ||
        r.state == ReservationState::SETTLED ||
        r.state == ReservationState::WAITING_CAPACITY) {
        if (r.state == ReservationState::WAITING_CAPACITY) {
            r.state = ReservationState::RELEASED_UNUSED;
            r.reserved_amount = 0;
        }
        if (cancel_business_key) cancel_bkey_index_.emplace(*cancel_business_key, r.reservation_id);
        if (out_reservation) *out_reservation = r;
        return true;
    }
    if (r.state == ReservationState::ADMITTED_UNSENT) {
        if (!ReleaseHeldAmountLocked(r.budget_ref,r.reserved_amount)) return false;
        r.state = ReservationState::RELEASED_UNUSED;
    } else {
        // In-flight or unknown metering: retain full reservation hold until verified reconciliation.
        r.state = ReservationState::METERING_PENDING_VERIFICATION;
    }
    if (cancel_business_key) cancel_bkey_index_.emplace(*cancel_business_key, r.reservation_id);
    if (out_reservation) *out_reservation = r;
    return true;
}

bool BudgetService::SettleReservation(
        std::string_view reservation_id,
        std::uint64_t actual_consumed,
        CommonResourceRef metering_receipt_ref,
        std::optional<std::string> settle_business_key,
        BudgetReservation* out_reservation,
        CommonServiceError* err_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (settle_business_key) {
        const auto bk_it = settle_bkey_index_.find(*settle_business_key);
        if (bk_it != settle_bkey_index_.end()) {
            const auto& prior=reservations_.at(bk_it->second);
            if (prior.reservation_id!=reservation_id || prior.consumed_amount!=actual_consumed ||
                prior.metering_receipt_ref!=metering_receipt_ref) {
                if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                    "settle","此业务键已经用于其他结算",{prior.budget_ref});
                return false;
            }
            if (out_reservation) *out_reservation=prior;
            return true;
        }
    }
    auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return false;
    auto& r = it->second;
    if (r.state == ReservationState::SETTLED) {
        if (r.consumed_amount!=actual_consumed || r.metering_receipt_ref!=metering_receipt_ref) {
            if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                "settle","本次预留已有不同的结算结果",{r.budget_ref});
            return false;
        }
        if (out_reservation) *out_reservation = r;
        return true;
    }
    if (!r.HoldsCapacity() || actual_consumed > r.reserved_amount) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_RULE_REJECTED,
                "settle",
                "Actual consumed exceeds reserved amount or reservation is not settleable",
                {r.budget_ref});
        }
        return false;
    }
    if (!ApplySettlementLocked(r.budget_ref,r.reserved_amount,actual_consumed)) return false;
    r.consumed_amount = actual_consumed;
    r.metering_receipt_ref = std::move(metering_receipt_ref);
    r.state = ReservationState::SETTLED;
    if (settle_business_key) settle_bkey_index_.emplace(*settle_business_key, r.reservation_id);
    if (out_reservation) *out_reservation = r;
    return true;
}

bool BudgetService::ExpireReservationLease(
        std::string_view reservation_id,
        BudgetReservation* out_reservation) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return false;
    auto& r = it->second;
    r.lease_expired = true;
    if (r.state == ReservationState::ADMITTED_UNSENT) {
        if (!ReleaseHeldAmountLocked(r.budget_ref,r.reserved_amount)) return false;
        r.state = ReservationState::RELEASED_UNUSED;
    } else if (r.state == ReservationState::IN_FLIGHT) {
        r.state = ReservationState::METERING_PENDING_VERIFICATION;
    }
    if (out_reservation) *out_reservation = r;
    return true;
}

bool BudgetService::RegisterOrJoinSharedWork(
        std::string execution_id,
        std::string canonical_input_key,
        CommonVersionRef semantics_ref,
        const CommonResourceRef& shared_budget_ref,
        CommonResourceRef beneficiary_request_ref,
        std::uint64_t required_reserve,
        bool continue_if_any_active,
        SharedExecutionRecord* out_record,
        CommonServiceError* err_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto dedup_key = std::make_pair(canonical_input_key, semantics_ref);
    const auto existing_it = shared_dedup_index_.find(dedup_key);
    if (existing_it != shared_dedup_index_.end()) {
        auto& rec = shared_executions_.at(existing_it->second);
        if (rec.shared_budget_ref!=shared_budget_ref || rec.continue_if_any_active!=continue_if_any_active ||
            reservations_.at(rec.reservation_id).reserved_amount!=required_reserve) {
            if (err_out) *err_out=CommonServiceError::Make(ServiceErrorCode::WL_CONTENT_CONFLICT,
                "budget","共享计算的预算来源、额度或取消方式不一致",{shared_budget_ref});
            return false;
        }
        const bool already = std::any_of(
            rec.beneficiaries.begin(), rec.beneficiaries.end(),
            [&](const SharedWorkBeneficiary& b) { return b.request_ref == beneficiary_request_ref; });
        if (!already) {
            rec.beneficiaries.push_back(SharedWorkBeneficiary{std::move(beneficiary_request_ref), true, false, false, std::nullopt});
        }
        if (out_record) *out_record = rec;
        return true;
    }

    auto bit = budgets_.find(shared_budget_ref);
    if (bit==budgets_.end() || shared_executions_.contains(execution_id) ||
        reservations_.contains("shared-res-"+execution_id) || !HoldLocked(shared_budget_ref,required_reserve)) {
        if (err_out) {
            *err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_BUDGET_EXHAUSTED,
                "budget",
                "Shared budget lacks required reserve capacity",
                {shared_budget_ref});
        }
        return false;
    }
    BudgetReservation r;
    r.reservation_id = "shared-res-" + execution_id;
    r.budget_ref = shared_budget_ref;
    r.source_ref = bit->second.source_ref;
    r.operation_ref = CommonResourceRef{shared_budget_ref.authority, "shared_exec", execution_id};
    r.execution_id = execution_id;
    r.reserved_amount = required_reserve;
    r.state = ReservationState::IN_FLIGHT;
    reservations_.emplace(r.reservation_id, r);

    SharedExecutionRecord rec;
    rec.execution_id = std::move(execution_id);
    rec.canonical_input_key = std::move(canonical_input_key);
    rec.semantics_ref = std::move(semantics_ref);
    rec.shared_budget_ref = shared_budget_ref;
    rec.reservation_id = std::move(r.reservation_id);
    rec.continue_if_any_active = continue_if_any_active;
    rec.status = OperationStatus::RUNNING;
    rec.beneficiaries.push_back(SharedWorkBeneficiary{std::move(beneficiary_request_ref), true, false, false, std::nullopt});
    shared_dedup_index_.emplace(dedup_key, rec.execution_id);
    shared_executions_.emplace(rec.execution_id, rec);
    if (out_record) *out_record = rec;
    return true;
}

bool BudgetService::CancelSharedBeneficiary(
        std::string_view execution_id,
        const CommonResourceRef& beneficiary_request_ref,
        SharedExecutionRecord* out_record) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = shared_executions_.find(std::string(execution_id));
    if (it == shared_executions_.end()) return false;
    auto& rec = it->second;
    for (auto& b : rec.beneficiaries) {
        if (b.request_ref == beneficiary_request_ref) {
            b.active = false;
            b.cancelled_wait = true;
        }
    }
    const bool any_active = std::any_of(
        rec.beneficiaries.begin(), rec.beneficiaries.end(),
        [](const SharedWorkBeneficiary& b) { return b.active; });
    if (!any_active || !rec.continue_if_any_active) {
        rec.status = OperationStatus::CANCELLED;
    }
    if (out_record) *out_record = rec;
    return true;
}

bool BudgetService::CompleteSharedWork(
        std::string_view execution_id,
        std::uint64_t actual_consumed,
        CommonResourceRef metering_receipt_ref,
        Value result_value,
        SharedExecutionRecord* out_record) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = shared_executions_.find(std::string(execution_id));
    if (it == shared_executions_.end()) return false;
    auto& rec = it->second;
    auto rit = reservations_.find(rec.reservation_id);
    if (rit == reservations_.end() || actual_consumed > rit->second.reserved_amount) return false;

    if (!ApplySettlementLocked(rit->second.budget_ref,rit->second.reserved_amount,actual_consumed)) return false;
    rit->second.consumed_amount = actual_consumed;
    rit->second.metering_receipt_ref = metering_receipt_ref;
    rit->second.state = ReservationState::SETTLED;

    rec.actual_consumed = actual_consumed;
    rec.metering_receipt_ref = std::move(metering_receipt_ref);
    rec.status = OperationStatus::COMPLETED;
    for (auto& b : rec.beneficiaries) {
        if (b.active && !b.cancelled_wait) {
            b.delivered = true;
            b.delivered_result = result_value;
        }
    }
    if (out_record) *out_record = rec;
    return true;
}

QuotaAdjustmentPlan BudgetService::PlanAndApplyQuotaAdjustment(
        const CommonResourceRef& budget_ref,
        std::uint64_t new_limit,
        bool authorize_cancel_unsent,
        std::optional<std::string> adjustment_business_key,std::optional<std::uint64_t> expected_limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (adjustment_business_key) {
        const auto bk_it = adjustment_plans_.find(*adjustment_business_key);
        if (bk_it != adjustment_plans_.end()) return bk_it->second;
    }
    QuotaAdjustmentPlan plan;
    plan.budget_ref = budget_ref;
    auto bit = budgets_.find(budget_ref);
    if (bit==budgets_.end() || bit->second.closed || (expected_limit && bit->second.limit!=*expected_limit)) return plan;
    auto& b = bit->second;
    plan.previous_limit = b.limit;
    plan.target_limit = new_limit;
    plan.current_consumed = b.consumed;
    plan.current_reserved = b.direct_reserved + b.child_preallocated_reserved;
    const std::uint64_t occ = b.Occupied();
    plan.occupancy_deficit = occ > new_limit ? (occ - new_limit) : 0;

    for (auto& [rid, r] : reservations_) {
        if (!(r.budget_ref == budget_ref)) continue;
        if (r.state == ReservationState::ADMITTED_UNSENT) {
            plan.cancellable_unsent_reservations.push_back(rid);
        } else if (r.state == ReservationState::IN_FLIGHT ||
                   r.state == ReservationState::METERING_PENDING_VERIFICATION) {
            plan.preserved_in_flight_reservations.push_back(rid);
        }
    }

    auto adjusted=b;
    adjusted.limit=new_limit;
    if (!adjusted.execution_cap || adjusted.execution_cap==b.limit || adjusted.execution_cap>new_limit)
        adjusted.execution_cap=new_limit;
    if (!UpdateBudgetLocked(std::move(adjusted))) return plan;
    if (authorize_cancel_unsent && plan.occupancy_deficit > 0) {
        std::uint64_t released = 0;
        for (const auto& rid : plan.cancellable_unsent_reservations) {
            if (released >= plan.occupancy_deficit) break;
            auto& r = reservations_.at(rid);
            released += r.reserved_amount;
            if (!ReleaseHeldAmountLocked(r.budget_ref,r.reserved_amount)) continue;
            r.cancel_requested = true;
            r.state = ReservationState::RELEASED_UNUSED;
        }
    }
    plan.applied = true;
    plan.post_limit = b.limit;
    plan.post_available = b.Available();
    if (adjustment_business_key) {
        adjustment_plans_.emplace(*adjustment_business_key, plan);
    }
    return plan;
}

bool BudgetService::ForkWorldBudgetView(
        const CommonResourceRef& budget_ref,
        const CommonScope& child_world_branch
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = budgets_.find(budget_ref);
    if (it == budgets_.end()) return false;
    it->second.bound_world_branches.push_back(child_world_branch);
    return true;
}

bool BudgetRecord::Covers(const CommonScope& scope) const noexcept {
    if (budget_ref.authority!=scope.project.authority) return false;
    if (bound_world_branches.empty()) {
        if (source_ref.kind=="project") return source_ref==scope.project;
        if (source_ref.kind=="world") return scope.world==source_ref;
        if (source_ref.kind=="instance") return scope.instance==source_ref;
        return source_ref.authority==scope.project.authority;
    }
    return std::any_of(bound_world_branches.begin(),bound_world_branches.end(),[&](const auto& item) {
        return item.project==scope.project && (!item.world || item.world==scope.world) &&
            (!item.instance || item.instance==scope.instance) && (!item.branch || item.branch==scope.branch) &&
            (!item.application_binding || item.application_binding==scope.application_binding);
    });
}

Value BudgetService::ListBudgets(const CommonScope& scope,std::string_view cursor,std::size_t limit) const {
    std::lock_guard lock(mutex_);
    Value::Object page;
    Value::Array records;
    std::string last;
    const CommonResourceRef first{scope.project.authority,"budget",std::string(cursor)};
    for (auto it=budgets_.upper_bound(first);it!=budgets_.end();++it) {
        const auto& [ref,budget]=*it;
        if (ref.kind!="budget" || !budget.Covers(scope)) continue;
        if (records.size()==limit) {
            page.emplace_back("next_cursor",Value(last));
            break;
        }
        auto data=budget.ToValue();
        auto& fields=std::get<Value::Object>(data.data);
        fields.emplace_back("available",Value(FormatRevisionU64(budget.Available())));
        fields.emplace_back("deficit",Value(FormatRevisionU64(budget.OvercommittedDeficit())));
        records.push_back(std::move(data));
        last=ref.id;
    }
    page.emplace_back("items",Value(std::move(records)));
    return Value(std::move(page));
}

Value BudgetService::BudgetUsage(const CommonResourceRef& budget,std::string_view cursor,std::size_t limit) const {
    std::lock_guard lock(mutex_);
    const auto entry=budgets_.find(budget);
    if (entry==budgets_.end()) return {};
    const auto& source=entry->second;
    auto result=source.ToValue();
    auto& fields=std::get<Value::Object>(result.data);
    fields.emplace_back("available",Value(FormatRevisionU64(source.Available())));
    fields.emplace_back("deficit",Value(FormatRevisionU64(source.OvercommittedDeficit())));
    Value::Array rows;
    std::string last;
    for (auto it=reservations_.upper_bound(std::string(cursor));it!=reservations_.end();++it) {
        const auto& [id,item]=*it;
        if (item.budget_ref!=budget) continue;
        if (rows.size()==limit) {
            fields.emplace_back("next_cursor",Value(last));
            break;
        }
        auto data=item.ToValue();
        std::get<Value::Object>(data.data).emplace_back("holding",Value(item.HoldsCapacity()));
        rows.push_back(std::move(data));
        last=id;
    }
    fields.emplace_back("reservations",Value(std::move(rows)));
    return result;
}

std::optional<BudgetRecord> BudgetService::GetBudget(const CommonResourceRef& budget_ref) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = budgets_.find(budget_ref);
    if (it == budgets_.end()) return std::nullopt;
    return it->second;
}

std::optional<BudgetReservation> BudgetService::GetReservation(std::string_view reservation_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = reservations_.find(std::string(reservation_id));
    if (it == reservations_.end()) return std::nullopt;
    return it->second;
}

Value BudgetService::ToValue() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Value::Object e;
    Value::Array b_arr;
    for (const auto& [k, v] : budgets_) {
        (void)k;
        b_arr.push_back(v.ToValue());
    }
    Value::Array r_arr;
    for (const auto& [k, v] : reservations_) {
        (void)k;
        r_arr.push_back(v.ToValue());
    }
    Value::Array s_arr;
    for (const auto& [k, v] : shared_executions_) {
        (void)k;
        s_arr.push_back(v.ToValue());
    }
    Value::Array a_arr;
    for (const auto& [k, v] : adjustment_plans_) {
        Value::Object item;
        common_detail::PutField(item, "business_key", Value{k});
        common_detail::PutField(item, "plan", v.ToValue());
        a_arr.push_back(common_detail::MakeObject(std::move(item)));
    }
    auto encode_bkey_index = [](const std::map<std::string, std::string>& index) {
        Value::Array arr;
        for (const auto& [bk, rid] : index) {
            Value::Object item;
            common_detail::PutField(item, "business_key", Value{bk});
            common_detail::PutField(item, "reservation_id", Value{rid});
            arr.push_back(common_detail::MakeObject(std::move(item)));
        }
        return Value{std::move(arr)};
    };
    common_detail::PutField(e, "budgets", Value{std::move(b_arr)});
    common_detail::PutField(e, "reservations", Value{std::move(r_arr)});
    common_detail::PutField(e, "shared_executions", Value{std::move(s_arr)});
    common_detail::PutField(e, "adjustment_plans", Value{std::move(a_arr)});
    common_detail::PutField(e, "reserve_bkeys", encode_bkey_index(reserve_bkey_index_));
    common_detail::PutField(e, "cancel_bkeys", encode_bkey_index(cancel_bkey_index_));
    common_detail::PutField(e, "settle_bkeys", encode_bkey_index(settle_bkey_index_));
    return common_detail::MakeObject(std::move(e));
}

bool BudgetService::FromValue(const Value& v, BudgetService& out) {
    std::vector<BudgetRecord> b_vec;
    std::vector<BudgetReservation> r_vec;
    std::vector<SharedExecutionRecord> s_vec;
    const Value* adj_v = Member(v, "adjustment_plans");
    const auto* adj_arr = adj_v ? std::get_if<Value::Array>(&adj_v->data) : nullptr;
    if (!common_detail::ReadArray(v, "budgets", b_vec) ||
        !common_detail::ReadArray(v, "reservations", r_vec) ||
        !common_detail::ReadArray(v, "shared_executions", s_vec) ||
        adj_arr == nullptr) {
        return false;
    }
    auto decode_bkey_index = [&](std::string_view key, std::map<std::string, std::string>& target) {
        const Value* mv = Member(v, key);
        if (mv == nullptr) return true;
        const auto* arr = std::get_if<Value::Array>(&mv->data);
        if (arr == nullptr) return false;
        for (const auto& item : *arr) {
            std::string bk;
            std::string rid;
            if (!common_detail::ReadString(item, "business_key", bk) ||
                !common_detail::ReadString(item, "reservation_id", rid)) {
                return false;
            }
            target.emplace(std::move(bk), std::move(rid));
        }
        return true;
    };
    BudgetService svc;
    for (auto& b : b_vec) svc.budgets_.emplace(b.budget_ref, std::move(b));
    for (auto& r : r_vec) svc.reservations_.emplace(r.reservation_id, std::move(r));
    for (auto& s : s_vec) {
        const auto dedup = std::make_pair(s.canonical_input_key, s.semantics_ref);
        svc.shared_dedup_index_.emplace(dedup, s.execution_id);
        svc.shared_executions_.emplace(s.execution_id, std::move(s));
    }
    for (const auto& item : *adj_arr) {
        std::string bk;
        QuotaAdjustmentPlan p;
        if (!common_detail::ReadString(item, "business_key", bk) ||
            !common_detail::ReadStruct(item, "plan", p)) {
            return false;
        }
        svc.adjustment_plans_.emplace(std::move(bk), std::move(p));
    }
    if (!decode_bkey_index("reserve_bkeys", svc.reserve_bkey_index_) ||
        !decode_bkey_index("cancel_bkeys", svc.cancel_bkey_index_) ||
        !decode_bkey_index("settle_bkeys", svc.settle_bkey_index_)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(out.mutex_);
    out.budgets_ = std::move(svc.budgets_);
    out.reservations_ = std::move(svc.reservations_);
    out.reserve_bkey_index_ = std::move(svc.reserve_bkey_index_);
    out.cancel_bkey_index_ = std::move(svc.cancel_bkey_index_);
    out.settle_bkey_index_ = std::move(svc.settle_bkey_index_);
    out.shared_executions_ = std::move(svc.shared_executions_);
    out.shared_dedup_index_ = std::move(svc.shared_dedup_index_);
    out.adjustment_plans_ = std::move(svc.adjustment_plans_);
    return true;
}

bool BudgetService::LoadFromFile(const std::string& path) {
    Value doc;
    if (!op_detail::ReadJsonFile(path, doc)) return false;
    return FromValue(doc, *this);
}

bool BudgetService::UpdateBudgetLocked(BudgetRecord next) {
    using Amount=std::uint64_t;
    const auto change=[](Amount& current,Amount old,Amount value) {
        if (current<old || (std::numeric_limits<Amount>::max)()-(current-old)<value) return false;
        current=(current-old)+value;
        return true;
    };
    const auto hold=[](const BudgetRecord& record) -> Amount {
        if (record.closed) return 0;
        if (record.mode==BudgetDerivationMode::PREALLOCATED_SHARE)
            return (std::max)(record.limit,record.Occupied())-record.consumed;
        return record.child_preallocated_reserved;
    };
    std::vector<std::pair<BudgetRecord*,BudgetRecord>> path;
    for (;;) {
        auto item=budgets_.find(next.budget_ref);
        if (item==budgets_.end() || path.size()>=budgets_.size()) return false;
        const auto& prior=item->second;
        if (next.direct_reserved>(std::numeric_limits<Amount>::max)()-next.consumed ||
            next.child_preallocated_reserved>(std::numeric_limits<Amount>::max)()-next.consumed-next.direct_reserved)
            return false;
        if (next.Occupied()>prior.Occupied() && (next.closed || !next.active || next.Occupied()>next.limit ||
            (next.execution_cap && next.Occupied()>next.execution_cap))) return false;
        if (!prior.parent_budget) {
            path.emplace_back(&item->second,std::move(next));
            break;
        }
        const auto parent=budgets_.find(*prior.parent_budget);
        if (parent==budgets_.end()) return false;
        auto updated=parent->second;
        if (!change(updated.consumed,prior.consumed,next.consumed) ||
            !change(updated.child_preallocated_reserved,hold(prior),hold(next)) ||
            (prior.mode==BudgetDerivationMode::SHARED_PARENT_QUOTA &&
             !change(updated.direct_reserved,prior.direct_reserved,next.direct_reserved))) return false;
        path.emplace_back(&item->second,std::move(next));
        next=std::move(updated);
    }
    for (auto& [target,value]:path) *target=std::move(value);
    return true;
}

bool BudgetService::HoldLocked(const CommonResourceRef& budget_ref,std::uint64_t amount) {
    const auto it=budgets_.find(budget_ref);
    if (it==budgets_.end() || !it->second.active || it->second.closed || amount>it->second.Available()) return false;
    auto next=it->second;
    next.direct_reserved+=amount;
    return UpdateBudgetLocked(std::move(next));
}

bool BudgetService::ReleaseHeldAmountLocked(const CommonResourceRef& budget_ref,std::uint64_t amount) {
    return ApplySettlementLocked(budget_ref,amount,0);
}

bool BudgetService::ApplySettlementLocked(const CommonResourceRef& budget_ref,
        std::uint64_t reserved_amount,std::uint64_t actual_consumed) {
    auto bit=budgets_.find(budget_ref);
    if (bit==budgets_.end() || reserved_amount>bit->second.direct_reserved || actual_consumed>reserved_amount) return false;
    auto next=bit->second;
    next.direct_reserved-=reserved_amount;
    next.consumed+=actual_consumed;
    return UpdateBudgetLocked(std::move(next));
}

Value CommonToolResult::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "contract_version", Value{contract_version});
    if (operation) common_detail::PutField(e, "operation", operation->ToValue());
    if (data) common_detail::PutField(e, "data", data->ToValue());
    if (error) common_detail::PutField(e, "error", error->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool CommonToolResult::FromValue(const Value& v, CommonToolResult& out) {
    CommonToolResult c;
    if (!common_detail::ReadString(v, "contract_version", c.contract_version) ||
        c.contract_version != "1" ||
        !common_detail::ReadOptStruct(v, "operation", c.operation) ||
        !common_detail::ReadOptStruct(v, "data", c.data) ||
        !common_detail::ReadOptStruct(v, "error", c.error)) {
        return false;
    }
    if (!c.operation && !c.data && !c.error) return false;
    out = std::move(c);
    return true;
}

Value CommonOperationLookup::ToValue() const {
    Value::Object e;
    if (operation) {
        common_detail::PutField(e, "operation", operation->ToValue());
    } else {
        if (business_key) common_detail::PutField(e, "business_key", Value{*business_key});
        if (tool) common_detail::PutField(e, "tool", Value{*tool});
    }
    return common_detail::MakeObject(std::move(e));
}

bool CommonOperationLookup::FromValue(const Value& v, CommonOperationLookup& out) {
    CommonOperationLookup c;
    if (!common_detail::ReadOptStruct(v, "operation", c.operation) ||
        !common_detail::ReadOptString(v, "business_key", c.business_key) ||
        !common_detail::ReadOptString(v, "tool", c.tool)) {
        return false;
    }
    const bool by_op = c.operation.has_value() && !c.business_key.has_value() && !c.tool.has_value();
    const bool by_key = !c.operation.has_value() && c.business_key.has_value() && c.tool.has_value();
    if (!by_op && !by_key) return false;
    out = std::move(c);
    return true;
}

Value AuthorizationGrant::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "principal", principal.ToValue());
    common_detail::PutField(e, "action", Value{action});
    common_detail::PutField(e, "scope_filter", scope_filter.ToValue());
    if (expires_at) common_detail::PutField(e, "expires_at", Value{*expires_at});
    if (delegation) common_detail::PutField(e, "delegation", delegation->ToValue());
    common_detail::PutField(e, "active", Value{active});
    common_detail::PutField(e, "granted_at_revision", Value{FormatRevisionU64(granted_at_revision)});
    if (revoked_at_revision) {
        common_detail::PutField(e, "revoked_at_revision", Value{FormatRevisionU64(*revoked_at_revision)});
    }
    return common_detail::MakeObject(std::move(e));
}

bool AuthorizationGrant::FromValue(const Value& v, AuthorizationGrant& out) {
    AuthorizationGrant c;
    std::optional<std::string> rev_str;
    if (!common_detail::ReadStruct(v, "principal", c.principal) ||
        !common_detail::ReadString(v, "action", c.action) ||
        !common_detail::ReadStruct(v, "scope_filter", c.scope_filter) ||
        !common_detail::ReadOptString(v, "expires_at", c.expires_at) ||
        !common_detail::ReadOptStruct(v, "delegation", c.delegation) ||
        !common_detail::ReadBool(v, "active", c.active) ||
        !op_detail::ReadU64String(v, "granted_at_revision", c.granted_at_revision) ||
        !common_detail::ReadOptString(v, "revoked_at_revision", rev_str)) {
        return false;
    }
    if (rev_str) {
        std::uint64_t parsed = 0;
        if (!ParseRevisionU64(*rev_str, parsed)) return false;
        c.revoked_at_revision = parsed;
    }
    out = std::move(c);
    return true;
}

Value PrincipalCredentialBinding::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "token", Value{token});
    common_detail::PutField(e, "principal", principal.ToValue());
    common_detail::PutField(e, "evidence", evidence.ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool PrincipalCredentialBinding::FromValue(const Value& v, PrincipalCredentialBinding& out) {
    PrincipalCredentialBinding c;
    if (!common_detail::ReadString(v, "token", c.token) ||
        !common_detail::ReadStruct(v, "principal", c.principal) ||
        !common_detail::ReadStruct(v, "evidence", c.evidence)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value OperationService::StoredOperation::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "revision_num", Value{FormatRevisionU64(revision_num)});
    common_detail::PutField(e, "scope", scope.ToValue());
    common_detail::PutField(e, "snapshot", snapshot.ToValue());
    if (parent) common_detail::PutField(e,"parent_operation",parent->ToValue());
    if (!required_action.empty()) common_detail::PutField(e,"required_action",Value(required_action));
    if (result_data) common_detail::PutField(e, "result_data", result_data->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool OperationService::StoredOperation::FromValue(const Value& v, OperationService::StoredOperation& out) {
    StoredOperation c;
    if (!op_detail::ReadU64String(v, "revision_num", c.revision_num) ||
        !common_detail::ReadStruct(v, "scope", c.scope) ||
        !common_detail::ReadStruct(v, "snapshot", c.snapshot) ||
        !common_detail::ReadOptStruct(v,"parent_operation",c.parent) ||
        (Member(v,"required_action") && !common_detail::ReadString(v,"required_action",c.required_action)) ||
        !common_detail::ReadOptStruct(v, "result_data", c.result_data)) {
        return false;
    }
    out = std::move(c);
    return true;
}

std::uint64_t BudgetRecord::Occupied() const noexcept {
    return consumed + direct_reserved + child_preallocated_reserved;
}

std::uint64_t BudgetRecord::Available() const noexcept {
    const std::uint64_t occ = Occupied();
    return limit > occ ? (limit - occ) : 0;
}

std::uint64_t BudgetRecord::OvercommittedDeficit() const noexcept {
    const std::uint64_t occ = Occupied();
    return occ > limit ? (occ - limit) : 0;
}

Value BudgetRecord::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "budget_ref", budget_ref.ToValue());
    common_detail::PutField(e, "source_ref", source_ref.ToValue());
    if (parent_budget) common_detail::PutField(e, "parent_budget", parent_budget->ToValue());
    common_detail::PutField(e, "mode", Value{FormatRevisionU64(static_cast<std::uint64_t>(mode))});
    common_detail::PutField(e, "unit", Value{unit});
    common_detail::PutField(e, "limit", Value{FormatRevisionU64(limit)});
    common_detail::PutField(e, "consumed", Value{FormatRevisionU64(consumed)});
    common_detail::PutField(e, "direct_reserved", Value{FormatRevisionU64(direct_reserved)});
    common_detail::PutField(e, "child_preallocated_reserved", Value{FormatRevisionU64(child_preallocated_reserved)});
    common_detail::PutField(e, "execution_cap", Value{FormatRevisionU64(execution_cap)});
    common_detail::PutField(e, "active", Value{active});
    common_detail::PutField(e, "closed", Value{closed});
    common_detail::PutField(e, "bound_world_branches", common_detail::ToValueArray(bound_world_branches));
    return common_detail::MakeObject(std::move(e));
}

bool BudgetRecord::FromValue(const Value& v, BudgetRecord& out) {
    BudgetRecord c;
    std::uint64_t raw_mode = 0;
    if (!common_detail::ReadStruct(v, "budget_ref", c.budget_ref) ||
        !common_detail::ReadStruct(v, "source_ref", c.source_ref) ||
        !common_detail::ReadOptStruct(v, "parent_budget", c.parent_budget) ||
        !op_detail::ReadU64String(v, "mode", raw_mode) || raw_mode > 2 ||
        !common_detail::ReadString(v, "unit", c.unit) ||
        !op_detail::ReadU64String(v, "limit", c.limit) ||
        !op_detail::ReadU64String(v, "consumed", c.consumed) ||
        !op_detail::ReadU64String(v, "direct_reserved", c.direct_reserved) ||
        !op_detail::ReadU64String(v, "child_preallocated_reserved", c.child_preallocated_reserved) ||
        !op_detail::ReadU64String(v, "execution_cap", c.execution_cap) ||
        !common_detail::ReadBool(v, "active", c.active) ||
        !common_detail::ReadBool(v, "closed", c.closed) ||
        !common_detail::ReadArray(v, "bound_world_branches", c.bound_world_branches)) {
        return false;
    }
    c.mode = static_cast<BudgetDerivationMode>(raw_mode);
    out = std::move(c);
    return true;
}

bool BudgetReservation::HoldsCapacity() const noexcept {
    return state == ReservationState::ADMITTED_UNSENT ||
           state == ReservationState::IN_FLIGHT ||
           state == ReservationState::METERING_PENDING_VERIFICATION;
}

Value BudgetReservation::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "reservation_id", Value{reservation_id});
    common_detail::PutField(e, "budget_ref", budget_ref.ToValue());
    common_detail::PutField(e, "source_ref", source_ref.ToValue());
    common_detail::PutField(e, "operation_ref", operation_ref.ToValue());
    common_detail::PutField(e, "execution_id", Value{execution_id});
    common_detail::PutField(e, "reserved_amount", Value{FormatRevisionU64(reserved_amount)});
    common_detail::PutField(e, "consumed_amount", Value{FormatRevisionU64(consumed_amount)});
    common_detail::PutField(e, "state", Value{FormatRevisionU64(static_cast<std::uint64_t>(state))});
    common_detail::PutField(e, "cancel_requested", Value{cancel_requested});
    common_detail::PutField(e, "lease_expired", Value{lease_expired});
    if (metering_receipt_ref) common_detail::PutField(e, "metering_receipt_ref", metering_receipt_ref->ToValue());
    return common_detail::MakeObject(std::move(e));
}

bool BudgetReservation::FromValue(const Value& v, BudgetReservation& out) {
    BudgetReservation c;
    std::uint64_t raw_state = 0;
    if (!common_detail::ReadString(v, "reservation_id", c.reservation_id) ||
        !common_detail::ReadStruct(v, "budget_ref", c.budget_ref) ||
        !common_detail::ReadStruct(v, "source_ref", c.source_ref) ||
        !common_detail::ReadStruct(v, "operation_ref", c.operation_ref) ||
        !common_detail::ReadString(v, "execution_id", c.execution_id) ||
        !op_detail::ReadU64String(v, "reserved_amount", c.reserved_amount) ||
        !op_detail::ReadU64String(v, "consumed_amount", c.consumed_amount) ||
        !op_detail::ReadU64String(v, "state", raw_state) || raw_state > 5 ||
        !common_detail::ReadBool(v, "cancel_requested", c.cancel_requested) ||
        !common_detail::ReadBool(v, "lease_expired", c.lease_expired) ||
        !common_detail::ReadOptStruct(v, "metering_receipt_ref", c.metering_receipt_ref)) {
        return false;
    }
    c.state = static_cast<ReservationState>(raw_state);
    out = std::move(c);
    return true;
}

Value SharedWorkBeneficiary::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "request_ref", request_ref.ToValue());
    common_detail::PutField(e, "active", Value{active});
    common_detail::PutField(e, "cancelled_wait", Value{cancelled_wait});
    common_detail::PutField(e, "delivered", Value{delivered});
    if (delivered_result) common_detail::PutField(e, "delivered_result", *delivered_result);
    return common_detail::MakeObject(std::move(e));
}

bool SharedWorkBeneficiary::FromValue(const Value& v, SharedWorkBeneficiary& out) {
    SharedWorkBeneficiary c;
    if (!common_detail::ReadStruct(v, "request_ref", c.request_ref) ||
        !common_detail::ReadBool(v, "active", c.active) ||
        !common_detail::ReadBool(v, "cancelled_wait", c.cancelled_wait) ||
        !common_detail::ReadBool(v, "delivered", c.delivered) ||
        !op_detail::ReadOptValue(v, "delivered_result", c.delivered_result)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value SharedExecutionRecord::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "execution_id", Value{execution_id});
    common_detail::PutField(e, "canonical_input_key", Value{canonical_input_key});
    common_detail::PutField(e, "semantics_ref", semantics_ref.ToValue());
    common_detail::PutField(e, "shared_budget_ref", shared_budget_ref.ToValue());
    common_detail::PutField(e, "reservation_id", Value{reservation_id});
    common_detail::PutField(e, "continue_if_any_active", Value{continue_if_any_active});
    common_detail::PutField(e, "status", Value{std::string(ToString(status))});
    common_detail::PutField(e, "actual_consumed", Value{FormatRevisionU64(actual_consumed)});
    if (metering_receipt_ref) common_detail::PutField(e, "metering_receipt_ref", metering_receipt_ref->ToValue());
    common_detail::PutField(e, "beneficiaries", common_detail::ToValueArray(beneficiaries));
    return common_detail::MakeObject(std::move(e));
}

bool SharedExecutionRecord::FromValue(const Value& v, SharedExecutionRecord& out) {
    SharedExecutionRecord c;
    std::string st_s;
    if (!common_detail::ReadString(v, "execution_id", c.execution_id) ||
        !common_detail::ReadString(v, "canonical_input_key", c.canonical_input_key) ||
        !common_detail::ReadStruct(v, "semantics_ref", c.semantics_ref) ||
        !common_detail::ReadStruct(v, "shared_budget_ref", c.shared_budget_ref) ||
        !common_detail::ReadString(v, "reservation_id", c.reservation_id) ||
        !common_detail::ReadBool(v, "continue_if_any_active", c.continue_if_any_active) ||
        !common_detail::ReadString(v, "status", st_s) ||
        !ParseOperationStatus(st_s, c.status) ||
        !op_detail::ReadU64String(v, "actual_consumed", c.actual_consumed) ||
        !common_detail::ReadOptStruct(v, "metering_receipt_ref", c.metering_receipt_ref) ||
        !common_detail::ReadArray(v, "beneficiaries", c.beneficiaries)) {
        return false;
    }
    out = std::move(c);
    return true;
}

Value QuotaAdjustmentPlan::ToValue() const {
    Value::Object e;
    common_detail::PutField(e, "budget_ref", budget_ref.ToValue());
    common_detail::PutField(e, "previous_limit", Value{FormatRevisionU64(previous_limit)});
    common_detail::PutField(e, "target_limit", Value{FormatRevisionU64(target_limit)});
    common_detail::PutField(e, "current_consumed", Value{FormatRevisionU64(current_consumed)});
    common_detail::PutField(e, "current_reserved", Value{FormatRevisionU64(current_reserved)});
    common_detail::PutField(e, "occupancy_deficit", Value{FormatRevisionU64(occupancy_deficit)});
    common_detail::PutField(e, "cancellable_unsent_reservations",
                            op_detail::ToStringArray(cancellable_unsent_reservations));
    common_detail::PutField(e, "preserved_in_flight_reservations",
                            op_detail::ToStringArray(preserved_in_flight_reservations));
    common_detail::PutField(e, "applied", Value{applied});
    common_detail::PutField(e, "post_limit", Value{FormatRevisionU64(post_limit)});
    common_detail::PutField(e, "post_available", Value{FormatRevisionU64(post_available)});
    return common_detail::MakeObject(std::move(e));
}

bool QuotaAdjustmentPlan::FromValue(const Value& v, QuotaAdjustmentPlan& out) {
    QuotaAdjustmentPlan c;
    if (!common_detail::ReadStruct(v, "budget_ref", c.budget_ref) ||
        !op_detail::ReadU64String(v, "previous_limit", c.previous_limit) ||
        !op_detail::ReadU64String(v, "target_limit", c.target_limit) ||
        !op_detail::ReadU64String(v, "current_consumed", c.current_consumed) ||
        !op_detail::ReadU64String(v, "current_reserved", c.current_reserved) ||
        !op_detail::ReadU64String(v, "occupancy_deficit", c.occupancy_deficit) ||
        !op_detail::ReadStringArray(v, "cancellable_unsent_reservations", c.cancellable_unsent_reservations) ||
        !op_detail::ReadStringArray(v, "preserved_in_flight_reservations", c.preserved_in_flight_reservations) ||
        !common_detail::ReadBool(v, "applied", c.applied) ||
        !op_detail::ReadU64String(v, "post_limit", c.post_limit) ||
        !op_detail::ReadU64String(v, "post_available", c.post_available)) {
        return false;
    }
    out = std::move(c);
    return true;
}

} // namespace worldloom::core
