#include "../worldloom-runtime/indexed_pages.hpp"
#include "../worldloom-runtime/presentation_assets.hpp"
#include "studio_extension.hpp"
#include "studio_services.hpp"
#include "../worldloom-runtime/runtime_services.hpp"
#include "advancement.hpp"
#include "objective_history.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"
#include "studio_access.hpp"
#include "playtest_pool.hpp"
#include <thread>
#include <chrono>
#include "authoring_plan.hpp"
#include "authoring_source.hpp"
#include "authoring_trial.hpp"
#include "studio_support.hpp"

namespace worldloom::apps {
using namespace studio_detail;

std::optional<std::string> ScopedWorldKey(const std::string& authority, const CommonResourceRef& world, const CommonScope& scope) {
    if (world.authority != authority || world.kind != "world" || !scope.world || *scope.world != world)
        return std::nullopt;
    if (scope.branch && (scope.branch->kind != "branch" || scope.branch->authority != authority))
        return std::nullopt;
    const auto key = world.id + "@" + (scope.branch ? scope.branch->id : "main");
    if (scope.instance && *scope.instance != CommonResourceRef{authority, "instance", key}) return std::nullopt;
    return key;
}

CommonVersionRef HostedCheckpointRef(const std::string& authority, const HostedWorldSession& session, const HostSavedCheckpoint& ck) {
    return {{authority, "checkpoint", session.world_key + "/" + ck.checkpoint_id}, "1", ck.content_sha256};
}

std::string HostResponseError(const external::WorldHttpApiResponse& response) {
    Value body;
    std::string reason;
    if (ParseJson(response.body, body) == JsonError::NONE && common_detail::ReadString(body, "error", reason)) return reason;
    return "Host operation failed";
}

WorldLoomHostApp::WorldLoomHostApp(WorldLoomHostConfig cfg)
    : PlayerRuntime({cfg.authority.empty() ? "worldloom.local" : cfg.authority, cfg.data_dir,
                     cfg.manual_world_clock}),
      config_(std::move(cfg)),
      wb_(config_.authority.empty() ? "worldloom.local" : config_.authority),
      ext_wb_(wb_, model_exec_),
      mcp_transport_(mcp_bridge_) {
    if (config_.authority.empty()) config_.authority = "worldloom.local";
}

WorldLoomHostApp::~WorldLoomHostApp() {
    Stop();
}

RuntimeWorld* WorldLoomHostApp::LookupWorldLocked(const std::string& key) {
    const auto found=worlds_.find(key);
    return found==worlds_.end() ? nullptr : &found->second;
}

void WorldLoomHostApp::VisitWorldsLocked(const VisitWorld& visit) {
    for (auto& [_,world]:worlds_) visit(world);
}

bool WorldLoomHostApp::HasFullView(const CommonPrincipalRef& caller, const RuntimeWorld& world) {
    return CanAccessHostedWorld(caller,world,"draft:edit");
}

std::uint64_t WorldLoomHostApp::TotalKinematicSteps() const {
    std::lock_guard<std::mutex> lock(worlds_mutex_);
    std::uint64_t sum = 0;
    for (const auto& [_, s] : worlds_) sum += s.kinematics.TotalKinematicSteps();
    return sum;
}

std::uint64_t WorldLoomHostApp::TotalCausalFlushes() const {
    std::lock_guard<std::mutex> lock(worlds_mutex_);
    std::uint64_t sum = 0;
    for (const auto& [_, s] : worlds_) sum += s.kinematics.TotalCausalFlushes();
    return sum;
}

void WorldLoomHostApp::EnsureDefaultPrincipalsLocked() {
    auto& auth = wb_.Authorization();
    const CommonScope root_scope{CommonResourceRef{config_.authority, "project", "*"}};
    const CommonScope studio_scope{CommonResourceRef{config_.authority, "project", "studio"}};

    std::erase_if(principal_directory_,[](const auto& entry){
        const auto& role=entry.second.first;
        return role=="author" || role=="reviewer" || role=="agent" || role=="observer";
    });
    // Generate cryptographically-seeded per-instance random bootstrap tokens if none exist
    if (bootstrap_author_token_.empty()) bootstrap_author_token_ = GenerateBootstrapToken("aut");
    if (bootstrap_reviewer_token_.empty()) bootstrap_reviewer_token_ = GenerateBootstrapToken("rev");
    if (bootstrap_agent_token_.empty()) bootstrap_agent_token_ = GenerateBootstrapToken("agt");
    if (bootstrap_observer_token_.empty()) bootstrap_observer_token_ = GenerateBootstrapToken("obs");

    principal_directory_[auth.CredentialBinding(bootstrap_author_token_)] = {"author", "工作室主创 (Author)"};
    principal_directory_[auth.CredentialBinding(bootstrap_reviewer_token_)] = {"reviewer", "独立审阅官 (Reviewer)"};
    principal_directory_[auth.CredentialBinding(bootstrap_agent_token_)] = {"agent", "创作统筹"};
    principal_directory_[auth.CredentialBinding(bootstrap_observer_token_)] = {"observer", "受限观察者 (Observer)"};

    auth.RenewBootstrap({config_.authority,"studio-author"},bootstrap_author_token_);
    auth.RenewBootstrap({config_.authority,"studio-reviewer"},bootstrap_reviewer_token_);
    auth.RenewBootstrap({config_.authority,"mcp-agent"},bootstrap_agent_token_);
    auth.RenewBootstrap({config_.authority,"perspective-observer"},bootstrap_observer_token_);

    const CommonResourceRef budget_root{config_.authority, "budget", "studio-root"};
    tracked_budgets_.insert(budget_root);
    if (!wb_.Budgets().GetBudget(budget_root).has_value()) {
        (void)wb_.Budgets().CreateRootBudget(
            budget_root, CommonResourceRef{config_.authority, "source", "host-quota"},
            "compute_units", 100000ULL);
    }

    // 1. Author: full authoring, world, extension, bootstrap, adopt, budget & auth admin — NO policy:review (separation of duties!)
    {
        CommonPrincipalRef existing;
        if (!auth.ResolvePrincipal(bootstrap_author_token_, existing)) {
            CommonPrincipalRef p{config_.authority, "studio-author"};
            auth.RegisterPrincipalCredential(bootstrap_author_token_, p);
            for (const char* act : {
                     "capability:list", "definition:compile", "definition:register", "definition:read",
                     "draft:create", "draft:read", "draft:edit", "draft:validate",
                     "world:preview", "world:publish", "world:create", "world:query", "world:action", "world:interact",
                     "world:checkpoint", "world:restore", "world:migrate", "runtime:read",
                     "operation:read", "operation:recover", "task:manage",
                     "extension:develop", "extension:build", "extension:test", "model:register",
                     "model_task:request", "model_task:claim", "model_task:submit",
                     "policy:admin", "policy:adopt", "budget:manage", "auth:manage",
                     "runtime:manage", "runtime:advance", "binding:read", "binding:manage", "budget:read",
                     "control:manage", "subscription:manage", "connection:manage", "external:manage",
                     "external:input", "external:execute", "policy:read",
                     "audit:read", "retention:manage", "lifecycle:manage"}) {
                (void)auth.GrantPermission(p, act, root_scope);
            }
            (void)auth.GrantPermission(p, "operation:deliver", studio_scope);
        }
    }

    // 2. Reviewer: independent policy review & revocation + read permissions
    {
        CommonPrincipalRef existing;
        if (!auth.ResolvePrincipal(bootstrap_reviewer_token_, existing)) {
            CommonPrincipalRef p{config_.authority, "studio-reviewer"};
            auth.RegisterPrincipalCredential(bootstrap_reviewer_token_, p);
            for (const char* act : {
                     "policy:review", "policy:revoke_review", "policy:adopt", "policy:read",
                     "capability:list", "definition:read", "draft:read", "world:query",
                     "operation:read", "audit:read"}) {
                (void)auth.GrantPermission(p, act, root_scope);
            }
        }
    }

    // Authoring agents design and preview changes. Only the author may adopt them.
    {
        CommonPrincipalRef existing;
        if (!auth.ResolvePrincipal(bootstrap_agent_token_, existing)) {
            CommonPrincipalRef p{config_.authority, "mcp-agent"};
            auth.RegisterPrincipalCredential(bootstrap_agent_token_, p);
            for (const auto& action:access::Find("creator_agent")->policy.actions) {
                if (action!="operation:deliver") (void)auth.GrantPermission(p,action,root_scope);
            }
            (void)auth.GrantPermission(p, "operation:deliver", studio_scope);
        }
    }

    // 4. Observer: strictly read-only permissions
    {
        CommonPrincipalRef existing;
        if (!auth.ResolvePrincipal(bootstrap_observer_token_, existing)) {
            CommonPrincipalRef p{config_.authority, "perspective-observer"};
            auth.RegisterPrincipalCredential(bootstrap_observer_token_, p);
            for (const char* act : {
                     "capability:list", "definition:read", "draft:read", "world:query",
                     "operation:read", "audit:read"}) {
                (void)auth.GrantPermission(p, act, root_scope);
            }
        }
    }

    for (const auto& [token,description]:principal_directory_) {
        CommonPrincipalRef owner;
        const auto& role=description.first;
        const auto* duty=role=="agent" ? access::Find("creator_agent") :
            role.starts_with("managed/") ? access::Find(std::string_view(role).substr(8)) : nullptr;
        if (duty && auth.DescribeBinding(token,owner)) auth.BindRolePolicy(owner,duty->policy);
    }


}

void WorldLoomHostApp::AppendAuditEntryLocked(
    observability::AuditOpcode opcode,
    std::uint64_t tick,
    std::uint64_t actor_guid,
    std::string_view payload
) {
    const auto* bytes = reinterpret_cast<const u8*>(payload.data());
    ext_wb_.AppendAudit(opcode, actor_guid, static_cast<u32>(tick), std::span<const u8>(bytes, payload.size()));
}

bool WorldLoomHostApp::Initialize(std::string* err_out) {
    if (initialized_.load()) return true;
    resource_reaper_=std::jthread([this](std::stop_token stop){ReclaimDraftResources(stop);});
    pages::Open(config_.data_dir.empty()?std::filesystem::path{}:config_.data_dir/"resources");
    auto installed=std::make_shared<package::native::Catalog>(config_.extensions_dir,true,
        std::vector{sdk::RuntimeService(),sdk::StudioService(),pages::Service()});
    package::native::Configure(installed);
    package_loader_.UseExtensions(installed);

    std::error_code ec;
    {
        std::lock_guard<std::mutex> lock(worlds_mutex_);
        EnsureDefaultPrincipalsLocked();
        PlatformServiceBindings pbind;
        pbind.build_scalar=&WorldLoomHostApp::BuildScalar;
        pbind.hosted_exchange=[this](std::string_view tool,const CommonRequestContext& context,
                                      const CommonPrincipalRef& actor,const Value& input) {
            return ExchangeOperation(tool,context,actor,input);
        };
        pbind.authored_boundary=[this](const CommonPrincipalRef& actor,const CommonSnapshotRef& pin,const CommonScope& scope) {
            if (!scope.world || !scope.branch || !scope.instance) return false;
            const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
            if (!key) return false;
            CommonSnapshotRef boundary;
            const auto source=Value(Value::Object{{"world_key",Value(*key)},{"trial_revision",Value(pin.revision)},
                {"content_id",Value(pin.resource.id)}});
            return OpenCalculationSource(actor,source,boundary,nullptr).status==200 && boundary==pin;
        };
        pbind.hosted_snapshot = [this](const CommonResourceRef& world, const CommonScope& scope) -> std::optional<WorldSnapshot> {
            const auto key = ScopedWorldKey(config_.authority, world, scope);
            if (!key) return std::nullopt;
            std::lock_guard<std::mutex> guard(worlds_mutex_);
            const auto it = worlds_.find(*key);
            if (it == worlds_.end() || !it->second.ActiveRuntime()) return std::nullopt;
            return it->second.ActiveRuntime()->Snapshot();
        };
        pbind.hosted_observation = [this](const CommonResourceRef& world, const CommonScope& scope, const CommonPrincipalRef& who) -> std::optional<WorldSnapshot> {
            const auto key = ScopedWorldKey(config_.authority, world, scope);
            if (!key) return std::nullopt;
            std::lock_guard guard(worlds_mutex_);
            const auto it = worlds_.find(*key);
            if (it == worlds_.end() || !it->second.ActiveRuntime()) return std::nullopt;
            auto snapshot = it->second.ActiveRuntime()->Snapshot();
            const auto observer = it->second.UsesRoleActions() ? blueprint_play::Observer(it->second,who) :
                who.subject.starts_with("player:") ? FindPlayerEntityByName(it->second,snapshot, who.subject.substr(7)) : PersistentIdentity{};
            RestrictParticipantSnapshot(snapshot,it->second,observer,blueprint_play::ObserverRole(it->second,who));
            return snapshot;
        };
        pbind.objective_history=[this](const CommonResourceRef& world,const CommonScope& scope,
                const CommonPrincipalRef& who,const Value& interval,const std::vector<package::ObjectiveCondition>& conditions,
                bool any,Value& report,std::string& problem,const std::atomic_bool* cancellation) {
            ObjectiveHistory range;
            if (!range.Read(interval,problem)) return false;
            const auto key=ScopedWorldKey(config_.authority,world,scope);
            if (!key) {problem="请选择目标所属的实例和分支";return false;}
            {
                std::lock_guard guard(worlds_mutex_);
                const auto it=worlds_.find(*key);
                if (it==worlds_.end() || !it->second.ActiveRuntime() ||
                    !CanAccessHostedWorld(who,it->second,"world:query") ||
                    !CanAccessHostedWorld(who,it->second,"draft:edit")) {
                    problem="无法读取该世界的创作视角历史";
                    return false;
                }
                range.Capture(it->second);
            }
            return range.Evaluate(conditions,any,report,problem,cancellation);
        };
        pbind.model_opening=[this](const CommonSnapshotRef& pin,const CommonScope& scope,
                const CommonPrincipalRef& actor)->std::optional<WorldSnapshot> {
            if (pin.resource.authority!=config_.authority) return {};
            Value::Object source;
            if (pin.resource.kind=="world_draft") {
                if (scope.world || scope.instance || scope.branch) return {};
                source.emplace_back("draft_id",Value(pin.resource.id));
                source.emplace_back("expected_revision",Value(pin.revision));
            } else if (pin.resource.kind=="world_definition" && scope.world) {
                const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
                if (!key) return {};
                source.emplace_back("world_key",Value(*key));
            } else return {};
            auto scene=std::make_unique<HostedWorldSession>();
            CommonSnapshotRef boundary;
            if (OpenCalculationSource(actor,Value(std::move(source)),boundary,scene.get()).status!=200 || pin!=boundary) return {};
            return ObjectiveSnapshot(*scene,actor,true);
        };
        pbind.objective_snapshot=[this](const CommonResourceRef& world,const CommonScope& scope,
                const CommonPrincipalRef& who,bool author)->std::optional<WorldSnapshot> {
            const auto key=ScopedWorldKey(config_.authority,world,scope);
            if (!key) return std::nullopt;
            std::lock_guard guard(worlds_mutex_);
            const auto it=worlds_.find(*key);
            if (it==worlds_.end() || !it->second.ActiveRuntime() ||
                !CanAccessHostedWorld(who,it->second,"world:query") ||
                (author && !CanAccessHostedWorld(who,it->second,"draft:edit"))) return std::nullopt;
            if (scope.application_binding && (!it->second.ApplicationFor(scope.application_binding->id,who) ||
                !CanAccessHostedWorld(who,it->second,"binding:read"))) return std::nullopt;
            return ObjectiveSnapshot(it->second,who,author);
        };
        pbind.hosted_execution=[this](std::string_view tool,const CommonRequestContext& context,
                const CommonPrincipalRef& principal,const Value& input,const CommonResourceRef* operation,
                const std::shared_ptr<std::atomic_bool>& cancellation)->std::optional<CommonToolResult> {
            return ManageInstance(tool,context,principal,input,operation,cancellation);
        };
        pbind.hosted_action_head=[this](const CommonResourceRef& world,const CommonScope& scope,
                const CommonPrincipalRef& who)->core::u64 {
            const auto key=ScopedWorldKey(config_.authority,world,scope);
            if (!key || !scope.instance || !scope.branch) return 0;
            std::lock_guard guard(worlds_mutex_);
            const auto found=worlds_.find(*key);
            if (found==worlds_.end() || !found->second.ActiveRuntime() ||
                !CanAccessHostedWorld(who,found->second,"world:action") ||
                !CanAccessHostedWorld(who,found->second,"world:query")) return 0;
            return found->second.ActiveRuntime()->GetRevision();
        };
        pbind.hosted_action_result=[this](const CommonResourceRef& world,const CommonScope& scope,
            const CommonPrincipalRef& principal,ActionId action)->std::optional<ActionRecord> {
            const auto key=ScopedWorldKey(config_.authority,world,scope);
            if (!key || !scope.instance || !scope.branch) return {};
            std::lock_guard guard(worlds_mutex_);
            const auto found=worlds_.find(*key);
            if (found==worlds_.end() || !found->second.ActiveRuntime() ||
                !CanAccessHostedWorld(principal,found->second,"world:query")) return {};
            return found->second.ActiveRuntime()->GetAction(action);
        };
        pbind.hosted_action = [this](const CommonSnapshotRef& target, const CommonRequestContext& context,
                                     const CommonPrincipalRef& principal, ActionRequest req, bool long_action,
                                     const Value::Array& evaluations,bool& coordinated) -> ActionReceipt {
            const auto reject = [](ErrorCode code, std::string reason) {
                ActionReceipt receipt;
                receipt.error_code = code;
                receipt.state = ActionState::REJECTED;
                receipt.reason = std::move(reason);
                return receipt;
            };
            if (wb_.Authorization().ProposalsOnly(principal))
                return reject(ErrorCode::ERR_WORLD_ACTION_INVALID, "创作 Agent 只能编辑试运行，参与游玩请使用玩家身份");
            const auto& scope = context.scope;
            const auto key = ScopedWorldKey(config_.authority, target.resource, scope);
            if (!key || !scope.branch || !scope.instance)
                return reject(ErrorCode::ERR_WORLD_INVALID_ID, "Action requires a matching world, instance and branch");
            std::lock_guard<std::mutex> guard(worlds_mutex_);
            const auto it = worlds_.find(*key);
            if (it == worlds_.end() || !it->second.ActiveRuntime() || it->second.world_id != target.resource.id ||
                it->second.branch_id != scope.branch->id)
                return reject(ErrorCode::ERR_WORLD_INVALID_ID, "World instance not found");
            auto& session = it->second;
            auto* rt = session.ActiveRuntime();
            if (scope.application_binding) {
                const auto* app=session.ApplicationFor(scope.application_binding->id,principal);
                if (!app || !app->can_trigger_completion || !CanAccessHostedWorld(principal,session,"binding:read"))
                    return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"当前应用没有执行行动的授权");
            }
            if (target.revision != "0" && target.revision != FormatRevisionU64(rt->GetRevision()))
                return reject(ErrorCode::ERR_WORLD_STALE_REVISION, "Target world revision mismatch");
            if (!CanAccessHostedWorld(principal,session,"world:action") || (!session.definition_session && req.rule_id==AuthorMutationRule))
                return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"此操作需要独立试运行");
            if (!session.definition_session && session.Advances(req.rule_id))
                return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"请通过世界推进工具控制时钟");
            if (!evaluations.empty()) {
                if (!CanAccessHostedWorld(principal,session,"world:query") ||
                    !CanAccessHostedWorld(principal,session,"model_task:request"))
                    return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"当前身份没有采用此求值结果的权限");
                std::optional<WorldSnapshot> visible,opening;
                for (const auto& trace:evaluations) {
                    CommonSnapshotRef boundary;
                    if (!common_detail::ReadStruct(trace,"boundary",boundary) || boundary!=target ||
                        boundary.revision!=FormatRevisionU64(rt->GetRevision()))
                        return reject(ErrorCode::ERR_WORLD_STALE_REVISION,"求值来源和本次行动的世界修订不同");
                    const auto* readings=Member(trace,"readings");
                    if (!readings) continue;
                    std::string view;
                    if (!common_detail::ReadString(*readings,"view",view) || (view!="actor" && view!="author") ||
                        (view=="author" && !CanAccessHostedWorld(principal,session,"draft:edit")))
                        return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"当前身份无法读取行动参数的来源");
                    auto& snapshot=view=="author"?opening:visible;
                    if (!snapshot) snapshot=ObjectiveSnapshot(session,principal,view=="author");
                    const auto* pins=Member(*readings,"ports");
                    const auto* ports=pins?std::get_if<Value::Object>(&pins->data):nullptr;
                    if (!ports) return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"参数来源缺少端口");
                    for (const auto& [_,source]:*ports) {
                        if (source==Value("time") || source==Value("revision")) continue;
                        u64 entity{},property{};
                        if (!sub_detail::ReadU64Json(source,"entity_id",entity) ||
                            !sub_detail::ReadU64Json(source,"field_id",property) || !std::in_range<u32>(property) ||
                            !snapshot->ReadField(PersistentIdentity{entity},static_cast<u32>(property)))
                            return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"当前视角无法读取求值使用的对象属性");
                    }
                }
            }
            if (blueprint_play::Autonomous(session,req.actor.value))
                return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"该角色由世界时钟调度");
            if (session.subsystems) {
                const auto actor_id=std::to_string(req.actor.value);
                const auto binding=session.subsystems->control_handoff.GetControlBinding(actor_id);
                if (!binding && std::any_of(context.expected.begin(),context.expected.end(),[](const auto& item) {
                        return item.resource.kind=="control_binding";
                    })) return reject(ErrorCode::ERR_WORLD_STALE_REVISION,"原控制绑定已失效");
                if (binding) {
                    if (!binding->Accepts(req.rule_id,rt->GetWorldTime()))
                        return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"行动不属于当前控制授权范围或已过期");
                    const auto expected=std::find_if(context.expected.begin(),context.expected.end(),[&](const auto& match) {
                        return match.resource==CommonResourceRef{config_.authority,"control_binding",binding->binding_id} &&
                               match.revision==FormatRevisionU64(binding->revision);
                    });
                    CommonServiceError reason;
                    if (expected==context.expected.end() || !session.subsystems->control_handoff.ValidateActorActionAuthority(
                            actor_id,principal.subject,binding->binding_id,&reason))
                        return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"缺少当前控制绑定或控制权限");
                }
            }
            if (req.action_id) {
                const auto active=rt->GetActiveLongAction(req.action_id);
                if (!active || active->request.actor!=req.actor || active->request.rule_id!=req.rule_id)
                    return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"行动、法则和行动者不匹配");
                if (session.PendingRule(*active) && req.requested_state!=ActionState::CANCELLED)
                    return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"定时行动只能主动取消");
                const auto before=rt->Snapshot();
                session.CaptureComputation(req.rule_id,req.action_id);
                if (!req.request_id) req.request_id=session.next_action_req_seq++;
                ActionReceipt advanced;
                if (session.definition_session) {
                    std::shared_ptr<const ActionReceipt> outcome;
                    std::string issue;
                    const auto code=session.definition_session->AdvanceLongAction(req.action_id,req.requested_state,
                        std::nullopt,req.request_id,&outcome,&issue);
                    if (!outcome) return reject(code,std::move(issue));
                    advanced=*outcome;
                } else advanced=rt->AdvanceLongAction(req.action_id,req.requested_state,std::nullopt,req.request_id);
                if (advanced.Succeeded()) {
                    const auto after=rt->Snapshot();
                    if (session.projection) session.projection->SyncFromSnapshot(after);
                    RecordSnapshotTransitionLocked(session,before,after,advanced.action_id,req.rule_id,req.actor,
                                                   active->request.target,principal.subject,false);
                    PersistSessionDeltaLocked(session,before,after);
                    if (!SettleDueLocked(session)) advanced.reason=session.clock_error;
                    advanced.revision=rt->GetRevision();
                    advanced.time=rt->GetWorldTime();
                }
                return advanced;
            }
            if (session.definition_session) {
                Value params;
                std::string operation;
                if (!req.parameters.empty()) {
                    if (ParseJson(req.parameters,params)!=JsonError::NONE || !std::holds_alternative<Value::Object>(params.data))
                        return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"世界包行动参数需要 JSON 对象");
                    (void)common_detail::ReadString(params,"op",operation);
                }
                if (session.generic_shared && session.generic_shared->Restricted(req.rule_id,operation) &&
                    !CanAccessHostedWorld(principal,session,"policy:admin"))
                    return reject(ErrorCode::ERR_WORLD_ACTION_INVALID,"没有策略修改权限");
            }
            if (session.generic_shared && session.generic_shared->coordinated_operations.contains(req.rule_id)) {
                Value payload;
                std::string op;
                if (ParseJson(req.parameters, payload) == JsonError::NONE && common_detail::ReadString(payload, "op", op) && session.generic_shared->Coordinated(req.rule_id,op)) {
                    coordinated=true;
                    if (long_action) return reject(ErrorCode::ERR_WORLD_ACTION_INVALID, "Coordinated operations are instant actions");
                    Value::Object args;
                    if (context.business_key) common_detail::PutField(args, "idempotency_key", Value(*context.business_key));
                    ActionReceipt completed;
                    const auto response = CoordinateActionLocked(session, req.actor.value, {}, payload, Value(std::move(args)), principal, &completed);
                    if (response.status_code != 200) return reject(response.status_code == 409 ? ErrorCode::ERR_WORLD_STALE_REVISION :
                        ErrorCode::ERR_WORLD_ACTION_INVALID, HostResponseError(response));
                    completed.state = ActionState::COMPLETED;
                    completed.revision = rt->GetRevision();
                    completed.time = rt->GetWorldTime();
                    Value result;
                    if (ParseJson(response.body, result) == JsonError::NONE)
                        (void)common_detail::ReadBool(result, "effects_applied", completed.effects_applied);
                    return completed;
                }
            }
            if (session.definition_session) req.parameters = EncodePackageOpParams(req.parameters);
            req.address = rt->GetAddress();
            if (!req.request_id) req.request_id = session.next_action_req_seq++;
            const auto before = rt->Snapshot();
            session.CaptureComputation(req.rule_id);
            ActionReceipt receipt;
            if (long_action && !session.definition_session) {
                if (runtime_detail::TimedRule(session,req.rule_id)) req.requested_state=ActionState::RUNNING;
                receipt=rt->StartLongAction(req);
            } else if (long_action) {
                std::string reason;
                std::shared_ptr<const ActionReceipt> started;
                const auto code = session.definition_session->StartLongAction(req, &started, &reason);
                if (!started) return reject(code, std::move(reason));
                receipt = *started;
            } else {
                receipt = SubmitSessionAction(session, req);
            }
            if (receipt.Succeeded()) {
                const auto after = rt->Snapshot();
                if (session.projection) session.projection->SyncFromSnapshot(after);
                RecordSnapshotTransitionLocked(session,before,after,receipt.action_id,req.rule_id,req.actor,req.target,principal.subject,long_action || receipt.state==ActionState::RUNNING);
                if (!evaluations.empty() && after.revision>before.revision) {
                    const auto event=session.event_audits.find(after.revision);
                    if (event!=session.event_audits.end() && event->second.action_id==receipt.action_id)
                        event->second.evaluations=evaluations;
                }
                PersistSessionDeltaLocked(session, before, after);
                if (!SettleDueLocked(session,true,session.Advances(req.rule_id))) receipt.reason=session.clock_error;
                receipt.revision=rt->GetRevision();
                receipt.time=rt->GetWorldTime();
            }
            return receipt;
        };
        pbind.hosted_branch = [this](const CommonScope& scope, const CommonPrincipalRef& principal,
                                     const Value& input) -> std::optional<CommonToolResult> {
            if (!scope.world) return std::nullopt;
            const auto key = ScopedWorldKey(config_.authority, *scope.world, scope);
            const auto reject = [&](ServiceErrorCode code, std::string reason) {
                CommonToolResult result;
                result.error = CommonServiceError::Make(code, "execute", std::move(reason), {*scope.world});
                return result;
            };
            std::lock_guard<std::mutex> guard(worlds_mutex_);
            const auto main = worlds_.find(scope.world->id + "@main");
            const bool hosted = main != worlds_.end() && main->second.ActiveRuntime();
            if (key && unloaded_.contains(*key))
                return reject(ServiceErrorCode::WL_RULE_REJECTED,"请先装载来源实例");
            if (!hosted && (!key || !worlds_.contains(*key))) return std::nullopt;
            if (!key || !scope.branch || !scope.instance)
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "Branch requires a matching world, instance and source branch");
            const auto it = worlds_.find(*key);
            if (it == worlds_.end()) return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "Source branch not found");
            auto& parent = it->second;
            std::string source = parent.branch_id, branch, checkpoint_id;
            (void)common_detail::ReadString(input, "source_branch", source);
            CommonResourceRef requested_world;
            if ((Member(input, "world") && (!common_detail::ReadStruct(input, "world", requested_world) || requested_world != *scope.world)) ||
                (source != parent.branch_id && source != *key) || parent.world_id != scope.world->id ||
                !common_detail::ReadString(input, "new_branch_id", branch) || branch.empty() || SanitizeId(branch) != branch)
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "Branch target or source does not match the requested scope");
            if (const auto* raw = Member(input, "checkpoint")) {
                CommonVersionRef checkpoint;
                if (!CommonVersionRef::FromValue(*raw, checkpoint)) return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "Invalid checkpoint reference");
                const auto found = std::find_if(parent.checkpoints.begin(), parent.checkpoints.end(),
                    [&](const HostSavedCheckpoint& ck) { return HostedCheckpointRef(config_.authority, parent, ck) == checkpoint; });
                if (found == parent.checkpoints.end()) return reject(ServiceErrorCode::WL_RULE_REJECTED, "Checkpoint does not belong to this source branch");
                checkpoint_id = found->checkpoint_id;
            }
            const auto response = CreateBranchLocked(parent, branch, checkpoint_id, principal);
            if (response.status_code != 200) return reject(ServiceErrorCode::WL_RULE_REJECTED, HostResponseError(response));
            Value body;
            if (ParseJson(response.body, body) != JsonError::NONE) return reject(ServiceErrorCode::WL_EXECUTION_FAILED, "Invalid branch response");
            UpsertField(std::get<Value::Object>(body.data), "source_branch_id", Value(source));
            CommonToolResult result;
            result.data = CommonTypedValue{wb_.SchemaRefFor("TypedValue"), std::move(body)};
            return result;
        };
        pbind.hosted_retention=[this](std::string_view name,const CommonRequestContext& context,
            const CommonPrincipalRef& principal,const Value& input) {
            return RetainCheckpoint(name,context,principal,input);
        };
        pbind.hosted_access=[this](std::string_view name,const CommonRequestContext& context,
                                    const CommonPrincipalRef& actor,const Value& input) {
            return AccessOperation(name,context,actor,input);
        };
        pbind.hosted_history=[this](std::string_view name,const CommonRequestContext& context,
                                     const CommonPrincipalRef& actor,const Value& input) {
            return HistoryOperation(name,context,actor,input);
        };
        pbind.dispatch_task=[this](std::function<void()> work){return DispatchProgram(std::move(work));};
        pbind.notify_operation=[this](const CommonOperationSnapshot& operation) {
            mcp_bridge_.NotifyOperation(operation);
            for (const auto& [_,server]:creation_servers_) server->bridge.NotifyOperation(operation);
        };
        pbind.task_step=[this](const CommonPrincipalRef& actor,const CommonRequestContext& context,
            std::string_view tool,Value input,std::shared_ptr<std::atomic_bool> cancelled,Value& output,std::string& error) {
            const auto now=CurrentIso8601Utc();
            if (cancelled->load() || persistence_failed_.load()) {error="任务已停止或存储不可用";return false;}
            if (!wb_.Authorization().HasActiveGrant(actor,"task:manage",context.scope,now)) {
                error="当前身份没有该任务的执行权限";
                return false;
            }
            if (std::find(package::TaskProgram::tools.begin(),package::TaskProgram::tools.end(),tool)==package::TaskProgram::tools.end()) {
                error="此工具不能在创作任务中运行";
                return false;
            }
            const auto tools=AgentMcpTools(PrincipalRole(actor));
            if (tool.starts_with("worldloom_authoring_")) {
                if (context.scope.world && Member(input,"world_key")) {
                    const auto key=ScopedWorldKey(config_.authority,*context.scope.world,context.scope);
                    std::string name;
                    if (!key || !common_detail::ReadString(input,"world_key",name) || name!=*key) {
                        error="步骤不能改变任务的世界范围";
                        return false;
                    }
                }
                const auto collaboration=package::TaskProgram::Collaboration(tool,input);
                auto answer=tools.call(actor,tool,input,now,std::move(cancelled));
                if (!answer || answer->is_error) {
                    if (!answer || !common_detail::ReadString(answer->structured_content,"error",error))
                        error="步骤未被创作工具接受";
                    return false;
                }
                if (!collaboration.empty()) {
                    const auto* document=Member(answer->structured_content,collaboration=="brief"?"brief":"receipt");
                    const auto* origin=document?Member(*document,"source"):nullptr;
                    std::string key;
                    if (origin) (void)common_detail::ReadString(*origin,"world_key",key);
                    if (!origin || (context.scope.instance?context.scope.instance->id!=key:!key.empty())) {
                        error="只能在对应的任务范围读取提议回执或需求";
                        return false;
                    }
                }
                output=std::move(answer->structured_content);
                return true;
            }
            Value envelope(Value::Object{{"contract_version",Value("1")},{"context",context.ToValue()},{"input",std::move(input)}});
            if (tools.call(actor,tool,envelope,now,cancelled)) {error="步骤超出当前身份可用工具范围";return false;}
            auto managed=HostedWorkbenchTool(actor,tool,envelope,now,cancelled.get());
            auto result=managed ? std::move(*managed) : ext_wb_.InvokeToolValue(tool,envelope,actor,now);
            if (!result.Succeeded() || !result.data) {
                error=result.error ? result.error->reason : "步骤未返回业务结果";
                return false;
            }
            if (tool=="worldloom_get_model_task") {
                std::string stage;
                if (!common_detail::ReadString(result.data->value,"status",stage) || stage!="completed" ||
                    !Member(result.data->value,"result")) {
                    output=Value(Value::Object{{"status",Value(stage)}});
                    error=stage=="cancelled" || stage=="rejected" ? "依赖的提供者任务已结束，请修改来源" :
                        "等待提供者完成并接收结果，完成后可继续任务";
                    return false;
                }
            }
            output=std::move(result.data->value);
            return true;
        };
        ext_wb_.BindPlatformServices(pbind);
        wb_.BindHostedCheckpoints([this](const CommonPrincipalRef& principal,const CommonScope& scope,
                                         const CommonSnapshotRef& target,const CommonVersionRef* restore,
                                         const CommonVersionRef* execution,const CommonTypedValue* destination,
                                         CommonVersionRef& result,CommonSnapshotRef& boundary,
                                         PersistenceLevel& level) -> std::optional<CommonServiceError> {
            const auto key = ScopedWorldKey(config_.authority, target.resource, scope);
            const auto reject = [&](ServiceErrorCode code, std::string reason) {
                return CommonServiceError::Make(code, "execute", std::move(reason), {target.resource});
            };
            if (!key || !scope.branch || !scope.instance)
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "Checkpoint requires a matching world, instance and branch");
            std::unique_lock storage(storage_mutex_);
            std::unique_lock guard(worlds_mutex_);
            const auto it = worlds_.find(*key);
            if (it == worlds_.end() || !it->second.ActiveRuntime() || it->second.world_id != target.resource.id ||
                it->second.branch_id != scope.branch->id)
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID, "World not found");
            auto& session = it->second;
            if (wb_.Authorization().ProposalsOnly(principal) || !CanAccessHostedWorld(principal,session,restore?"world:restore":"world:checkpoint"))
                return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份无权改变实例存档");
            const auto profile=session.ActiveRuntime()->GetProfile()==WorldRuntimeProfile::RELATIONS?
                wb_.RelationsExecutionProfileRef():wb_.DefaultExecutionProfileRef();
            if (restore && (!execution || *execution!=profile))
                return reject(ServiceErrorCode::WL_CONTENT_CONFLICT,"执行配置与实例的世界语义不同");
            std::string label;
            if (destination) {
                if (const auto* value=std::get_if<std::string>(&destination->value.data)) label=*value;
                else if (!common_detail::ReadString(destination->value,"label",label))
                    return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择存档名称");
                if (label.find_first_not_of(" \t\n\r")==std::string::npos || !core::ValidUtf8(label,160))
                    return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"存档名称需要 1 至 160 字节文字");
            }
            if (target.revision != "0" && target.revision != FormatRevisionU64(session.ActiveRuntime()->GetRevision()))
                return reject(ServiceErrorCode::WL_REVISION_CONFLICT, "Target world revision mismatch");
            const auto reference = [&](const HostSavedCheckpoint& ck) {
                return HostedCheckpointRef(config_.authority, session, ck);
            };
            external::WorldHttpApiResponse response;
            if (restore) {
                const auto ck = std::find_if(session.checkpoints.begin(), session.checkpoints.end(),
                    [&](const HostSavedCheckpoint& saved) { return reference(saved) == *restore; });
                if (ck == session.checkpoints.end())
                    return reject(ServiceErrorCode::WL_RULE_REJECTED, "Checkpoint does not belong to this instance or content revision");
                response = RestoreCheckpointLocked(session, *ck);
                result = *restore;
            } else {
                response = CreateCheckpointLocked(session,label);
                if (response.status_code == 200) result = reference(session.checkpoints.back());
            }
            if (response.status_code != 200) {
                return reject(response.status_code >= 500 ? ServiceErrorCode::WL_PERSISTENCE_FAILED : ServiceErrorCode::WL_RULE_REJECTED,
                              HostResponseError(response));
            }
            boundary = {target.resource,FormatRevisionU64(session.ActiveRuntime()->GetRevision())};
            guard.unlock();
            if (!config_.data_dir.empty()) {
                std::string reason;
                if (!SaveWithStorageLock(config_.data_dir,&reason)) {
                    persistence_failed_.store(true);
                    return reject(ServiceErrorCode::WL_PERSISTENCE_FAILED,"实例已改变，存储尚未完成 "+reason);
                }
                level=PersistenceLevel::RECOVERABLE;
            }
            return std::nullopt;
        });
        if (!config_.data_dir.empty()) {
            std::filesystem::create_directories(config_.data_dir / "archives", ec);
            ext_wb_.Retention().ConfigureDiskBacking(
                config_.data_dir / "archives",
                config_.data_dir / "archives" / "index.json");
            (void)ext_wb_.Retention().LoadDiskIndex();
        }
    }

    (void)package_loader_.Discover(config_.packages_dir);

    if (!config_.data_dir.empty()) {
        if (std::filesystem::is_directory(config_.data_dir, ec) &&
            (std::filesystem::is_regular_file(config_.data_dir / "workbench.json", ec) ||
             std::filesystem::is_regular_file(config_.data_dir / "hosted_worlds" / "manifest.json", ec))) {
            std::string load_err;
            if (!LoadAllFromDirectory(config_.data_dir, &load_err)) {
                if (err_out) *err_out = load_err;
                return false;
            }
        }
    }

    // New workspaces need the same durable draft boundary as reopened ones.
    if (!config_.data_dir.empty() && wb_.PersistenceDirectory().empty() &&
        !wb_.SetPersistenceDirectory(config_.data_dir.string())) {
        if (err_out) *err_out = "failed to open authoring workspace";
        return false;
    }
    if (config_.auto_instantiate_packages) {
        for (const auto* pkg : package_loader_.ListPackages()) {
            if (!pkg) continue;
            bool already_loaded = false;
            {
                std::lock_guard<std::mutex> lock(worlds_mutex_);
                already_loaded = HasInstance(pkg->package_id + "@main");
            }
            if (!already_loaded) {
                std::string wkey, perr;
                if (!InstantiateWorldPackage(pkg->package_id, pkg->package_id, pkg->display_name, Value{Value::Object{}}, &wkey, &perr)) {
                    if (err_out) *err_out = "failed auto-instantiating package '" + pkg->package_id + "': " + perr;
                    return false;
                }
            }
        }
    }

    const auto limits=authoring_pipeline::StudioLimits();
    wb_.SetProfileLimits(wb_.ScalarProfileRef(),limits);
    wb_.SetProfileLimits(wb_.RelationsProfileRef(),limits);
    InitializeCreationServers();
    mcp_bridge_.BindWorkbench(ext_wb_);
    mcp_bridge_.BindTools([this]{return AgentMcpTools();});
    if (!config_.studio_root.empty() && std::filesystem::is_directory(config_.studio_root, ec)) {
        server_.SetWebRoot(config_.studio_root);
    }
    if (!config_.client_root.empty() && std::filesystem::is_directory(config_.client_root, ec)) {
        presentation::Mount(server_,config_.client_root,true,package_loader_.Extensions());
    }
    server_.SetMcpHandler([this](const external::McpHttpRequest& request) {
        return HandleAgentMcp(request);
    });
    server_.SetDownloadHandler("/api/v1/authoring/download",[this](std::string_view body) {
        return ClaimDownload(body);
    });
    server_.SetApiHandlerWithHeaders(
        [this](std::string_view m, std::string_view p, std::string_view q, std::string_view b,
               const std::map<std::string, std::string>& hdrs) {
            if (persistence_failed_.load() && m != "GET")
                return ErrorResponse(503, "Storage failure; reconcile the saved boundary before continuing", "persistence_failed");
            try { return HandleApi(m, p, q, b, hdrs); }
            catch (const HostPersistenceError& ex) { return ErrorResponse(503, ex.what(), "persistence_failed"); }
        });
    playtests_ = std::make_unique<PlaytestPool>();
    if (!BindSimulation(err_out)) return false;
    initialized_.store(true);
    ext_wb_.ResumeReadyPrograms();
    return true;
}

bool WorldLoomHostApp::Start() {
    if (!initialized_.load()) {
        if (!Initialize(nullptr)) return false;
    }
    {
        std::lock_guard guard(programs_mutex_);
        accepting_programs_=true;
    }
    if (!server_.Start(config_.bind_host, config_.port)) return false;
    const std::string pstr = std::to_string(server_.BoundPort());
    const std::set<std::string> origins{
        "http://localhost",
        "http://127.0.0.1",
        "https://localhost",
        "http://localhost:" + pstr,
        "http://127.0.0.1:" + pstr,
        "https://localhost:" + pstr,
        "http://" + config_.bind_host + ":" + pstr,
    };
    mcp_transport_.SetAllowedOrigins(origins);
    for (auto& [_,server]:creation_servers_) server->transport.SetAllowedOrigins(origins);
    StartSimulation();
    ext_wb_.ResumeReadyPrograms();
    return true;
}

void WorldLoomHostApp::OnInstanceBoundary(const RuntimeWorld& session) {
    const auto* runtime=session.ActiveRuntime();
    if (runtime) WakeReaders(session.world_key,runtime->GetRevision(),runtime->GetWorldTime(),false);
}

void WorldLoomHostApp::WakeReaders(const std::string& instance,core::u64 revision,core::i64 time,bool force) {
    if (!ext_wb_.SignalInstance(instance,revision,time,force)) return;
    if (!DispatchProgram([this]{ext_wb_.ProcessSignals();},true)) ext_wb_.ReleaseSignal();
}

bool WorldLoomHostApp::DispatchProgram(std::function<void()> work,bool signal) {
    std::lock_guard guard(programs_mutex_);
    if (!accepting_programs_) return false;
    std::erase_if(running_programs_,[](const auto& slot) {
        return !slot.valid() || slot.wait_for(std::chrono::seconds{0})==std::future_status::ready;
    });
    const auto capacity=config_.task_workers?config_.task_workers:
        static_cast<std::size_t>((std::max)(1u,std::thread::hardware_concurrency()/2));
    if (active_workers_>=capacity) {
        if (!signal && pending_programs_.size()>=capacity*32) return false;
        pending_programs_.push_back(std::move(work));
        return true;
    }
    auto& slot=running_programs_.emplace_back();
    ++active_workers_;
    try {
        slot=std::async(std::launch::async,[this,action=std::move(work)]() mutable {
            for (;;) {
                try {action();} catch (...) {
                    std::lock_guard lock(programs_mutex_);
                    --active_workers_;
                    throw;
                }
                std::lock_guard lock(programs_mutex_);
                if (pending_programs_.empty()) {--active_workers_;return;}
                action=std::move(pending_programs_.front());
                pending_programs_.pop_front();
            }
        });
    } catch (...) {
        --active_workers_;
        throw;
    }
    return true;
}

void WorldLoomHostApp::DrainPrograms() {
    std::vector<std::future<void>> active;
    {
        std::lock_guard guard(programs_mutex_);
        accepting_programs_=false;
        running_programs_.swap(active);
    }
    ext_wb_.PauseProgramExecution();
    for (auto& work:active) if (work.valid()) work.wait();
}

void WorldLoomHostApp::Stop() {
    if (resource_reaper_.joinable()) {
        resource_reaper_.request_stop();
        resource_reaper_.join();
    }
    DrainPrograms();
    StopSimulation();
    playtests_.reset();
    {std::lock_guard guard(sample_mutex_);sample_cache_.clear();}
    {std::lock_guard guard(patch_mutex_);staged_resources_.clear();}
    {std::lock_guard guard(transfer_guard_);transfers_.reset();}
}

bool WorldLoomHostApp::RunOnceHealthCheck(std::string* err_out) {
    if (!server_.IsRunning()) {
        if (err_out) *err_out = "server is not running";
        return false;
    }
    const auto port = server_.BoundPort();
    const auto status_resp = external::WorldHttpWsTestClient::HttpRequest(
        "127.0.0.1", port, "GET", "/api/v1/status");
    if (status_resp.status_code != 200 || status_resp.body.find("\"ok\":true") == std::string::npos) {
        if (err_out) *err_out = "status endpoint check failed";
        return false;
    }
    // Verify mandatory Bearer RBAC rejects unauthenticated requests with 401
    const auto unauth_resp = external::WorldHttpWsTestClient::HttpRequest(
        "127.0.0.1", port, "GET", "/api/v1/worlds");
    if (unauth_resp.status_code != 401) {
        if (err_out) *err_out = "unauthenticated /api/v1/worlds did not return 401 (got " + std::to_string(unauth_resp.status_code) + ")";
        return false;
    }
    const auto auth_resp = external::WorldHttpWsTestClient::HttpRequest(
        "127.0.0.1", port, "GET", "/api/v1/worlds", "",
        {{"Authorization", "Bearer " + bootstrap_author_token_}});
    if (auth_resp.status_code != 200 || auth_resp.body.find("\"ok\":true") == std::string::npos) {
        if (err_out) *err_out = "authenticated /api/v1/worlds check failed";
        return false;
    }
    if (!config_.studio_root.empty()) {
        const auto index_resp = external::WorldHttpWsTestClient::HttpRequest(
            "127.0.0.1", port, "GET", "/");
        if (index_resp.status_code != 200 || index_resp.body.find("WorldLoom Studio") == std::string::npos) {
            if (err_out) *err_out = "studio index endpoint check failed";
            return false;
        }
    }
    return true;
}

bool WorldLoomHostApp::CanAccessHostedWorld(const CommonPrincipalRef& caller, const RuntimeWorld& session, std::string_view action) {
    const CommonResourceRef target{config_.authority, "world", session.world_id};
    const CommonScope scope{{config_.authority, "project", "studio"}, target,
        CommonResourceRef{config_.authority, "instance", session.world_key}, CommonResourceRef{config_.authority, "branch", session.branch_id}};
    return wb_.Authorization().HasActiveGrant(caller, action, scope, CurrentIso8601Utc());
}

bool WorldLoomHostApp::RequireAuthorizedPrincipal(
    const std::map<std::string, std::string>& headers,
    const Value* body_doc,
    std::string_view query,
    std::string_view required_action,
    CommonPrincipalRef* out_principal,
    int* out_http_status,
    std::string* out_error
) {
    const std::string token = ExtractRequestToken(headers, body_doc, query);
    if (token.empty()) {
        if (out_http_status) *out_http_status = 401;
        if (out_error) *out_error = "Missing Bearer authorization token";
        return false;
    }

    CommonPrincipalRef p;
    if (!wb_.Authorization().ResolvePrincipal(token, p)) {
        if (out_http_status) *out_http_status = 401;
        if (out_error) *out_error = "Invalid or unregistered authorization token";
        return false;
    }
    if (out_principal) *out_principal = p;
    if (required_action.empty()) return true;
    const CommonScope scope{CommonResourceRef{config_.authority, "project", "studio"}};
    const CommonResourceRef target{config_.authority, "service", "host"};
    const auto now = CurrentIso8601Utc();
    if ((required_action == "world:query" || required_action == "runtime:read") &&
        wb_.Authorization().HasActiveGrant(p, required_action, scope, now)) return true;
    const auto dec = wb_.Authorization().EvaluateAuthorization(
        CommonAuthorizationRequest{
            target, p, std::string(required_action), {target}, scope,
            "host_api_guard", Sha256::HashPrefixedHex(std::string(required_action) + "|" + p.subject),
            AuthorizationPhase::DECIDE},
        now);
    if (dec.outcome != AuthorizationOutcome::ALLOWED) {
        if (out_http_status) *out_http_status = 403;
        if (out_error) {
            *out_error = dec.error.has_value()
                ? dec.error->reason
                : ("Principal '" + p.subject + "' lacks permission '" + std::string(required_action) + "'");
        }
        return false;
    }
    return true;
}

void WorldLoomHostApp::EmitStudioEvent(std::string_view topic,const Value& data) {
    Value::Object identity;
    if (const auto* key=Member(data,"world_key")) identity.emplace_back("world_key",*key);
    if (topic=="trial_changed") {
        if (const auto* revision=Member(data,"revision")) identity.emplace_back("revision",*revision);
    }
    // Subscribers fetch the underlying record through its own permission boundary.
    Value event(Value::Object{{"topic",Value(std::string(topic))},
        {"timestamp",Value(CurrentIso8601Utc())},{"data",Value(std::move(identity))}});
    mcp_bridge_.NotifyStudio(event);
    for (const auto& [_,server]:creation_servers_) server->bridge.NotifyStudio(event);
}

void WorldLoomHostApp::RecordApiSample(std::uint32_t metric_id, std::uint64_t duration_ns) noexcept {
    observability::TelemetryMetricSamplePOD sample{};
    sample.metric_id = metric_id;
    sample.metric_type = observability::MetricType::METRIC_HISTOGRAM;
    sample.stage_id = 1;
    sample.duration_ns = duration_ns;
    sample.timestamp_ns = static_cast<core::u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    sample.counter_value = total_api_requests_.load();
    std::lock_guard<std::mutex> lock(telemetry_mutex_);
    telemetry_ring_.RecordSample(sample);
    telemetry_agg_.ProcessSample(sample);
    last_eval_us_.store(duration_ns / 1000ULL);
}


bool WorldLoomHostApp::ResolveSessionToken(const std::string& token, CommonPrincipalRef& caller) const {
    return wb_.Authorization().ResolvePrincipal(token,caller);
}




void WorldLoomHostApp::OnWorldProjected(RuntimeWorld& sess, const WorldSnapshot& snap) {
    if (const auto* editor=Editor(sess);editor && editor->projected) editor->projected(sess,snap);
}

} // namespace worldloom::apps
