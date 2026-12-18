#pragma once
#include "host_app.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_trial.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"
#include "../worldloom-runtime/runtime_support.hpp"

#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/host_ffi_binding.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>


namespace worldloom::apps::studio_detail {
using namespace runtime_detail;

template<class Catalog>
[[nodiscard]] auto* FindWorldSessionByKey(Catalog& worlds, std::string_view key) {
    auto it=worlds.find(std::string(key));
    if (it==worlds.end() && key.find('@')==std::string_view::npos)
        it=worlds.find(std::string(key)+"@main");
    return it==worlds.end() ? nullptr : &it->second;
}

[[nodiscard]] inline Value MakeToolArgs(
    const CommonScope& scope,
    const CommonVersionRef& profile_ref,
    std::optional<std::string> bkey,
    Value input,
    std::string_view purpose = "worldloom_host_studio"
) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = profile_ref;
    ctx.purpose = std::string(purpose);
    ctx.business_key = std::move(bkey);
    return Value(Value::Object{
        {"contract_version", Value{"1"}},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

[[nodiscard]] inline std::uint64_t SubjectToAuditGuid(std::string_view subject) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : subject) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h == 0 ? 1ULL : h;
}

[[nodiscard]] inline Value SanitizeAuthStateForHttp(const Value& auth_doc) {
    const auto* obj = std::get_if<Value::Object>(&auth_doc.data);
    if (!obj) return auth_doc;
    Value::Object out = *obj;
    for (auto& [k, v] : out) {
        if (k != "credentials") continue;
        if (const auto* arr = std::get_if<Value::Array>(&v.data)) {
            Value::Array masked;
            for (const auto& item : *arr) {
                if (const auto* co = std::get_if<Value::Object>(&item.data)) {
                    Value::Object m;
                    std::string raw_tok;
                    bool had_tok = false;
                    for (const auto& [ck, cv] : *co) {
                        if (ck == "token") {
                            had_tok = true;
                            if (const auto* ts = std::get_if<std::string>(&cv.data)) raw_tok = *ts;
                        } else {
                            m.emplace_back(ck, cv);
                        }
                    }
                    if (had_tok) {
                        common_detail::PutField(m, "token_hint", Value{MaskTokenHint(raw_tok)});
                    }
                    masked.push_back(common_detail::MakeObject(std::move(m)));
                }
            }
            v = Value{std::move(masked)};
        }
    }
    return common_detail::MakeObject(std::move(out));
}

inline bool RetirePairDecision(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::remove(path, ec) && !ec && SyncDirectory(path.parent_path().string());
}

inline bool InitializePackagePolicy(AdoptionPolicyService& policies, const std::string& authority,
                             const HostedWorldSession& session, const LoadedWorldPackage& pkg) {
    const auto scope_id = "world:" + session.world_id;
    policies.SetScopeParent(scope_id, "studio");
    policies.SetScopeParent("instance:" + session.world_key, scope_id);
    if (const auto* categories = Member(pkg.initial_adoption_policy_json, "categories")) {
        ScopedPolicyDefinition policy;
        policy.scope_id = scope_id;
        policy.policy_ref = {{authority, "policy", "initial-" + session.world_id}, pkg.version_text, pkg.content_digest};
        std::string mode;
        (void)common_detail::ReadString(pkg.initial_adoption_policy_json, "mode", mode);
        for (const auto& v : std::get<Value::Array>(categories->data)) {
            const auto& name = std::get<std::string>(v.data);
            auto& rule = policy.categories[name];
            rule.category = name;
            rule.adoption_mode = mode == "AUTO_ADOPT" ? AdoptionMode::AUTO_ADOPT : AdoptionMode::MANUAL_CONFIRM;
        }
        return policies.InstallInitialPolicyIfMissing(std::move(policy));
    }
    return true;
}

// A batch is a world-originating write on the isolated installation. The
// authoring slot is restored before the installation becomes selectable.
inline bool ApplyOpeningBatches(RuntimeWorld& scene,const std::vector<HostRuleSpec>& previous,
                                std::string& error) {
    std::set<std::string> issued;
    for (const auto& rule:previous) for (const auto& item:rule.population_changes)
        if (!item.opening.empty()) issued.insert(item.opening);
    bool changed=false;
    for (const auto& rule:scene.rules) {
        if (!rule.IsAdvance()) continue;
        std::size_t index=0;
        for (const auto& item:rule.population_changes) {
            ++index;
            if (item.opening.empty() || issued.contains(item.opening)) continue;
            HostRuleSpec action;
            action.rule_id=AuthorMutationRule;
            action.name="opening";
            action.title="开局 · "+item.opening;
            action.timeline=rule.timeline;
            action.population_changes.push_back(item);
            action.population_changes.back().opening.clear();
            auto evaluator=BuildDeclarativeRuleDefinition(action,scene.rule_bridge,computation::SemanticBoundary::OpeningBatch);
            evaluator.allow_world_origin=true;
            if (scene.runtime->RegisterRuleSet(AuthorMutationRule,evaluator)!=ErrorCode::SUCCESS) {
                error=action.title+" 无法装入开局计算";
                return false;
            }
            const auto before=scene.runtime->Snapshot();
            ActionRequest request;
            request.address=before.address;
            request.rule_id=AuthorMutationRule;
            request.expected_revision=before.revision;
            request.request_id=scene.next_action_req_seq++;
            scene.rule_bridge->model_trace.emplace();
            const auto receipt=scene.runtime->SubmitAction(request);
            if (!receipt.Succeeded() || receipt.state!=ActionState::COMPLETED) {
                error=action.title+" 未完成 "+receipt.reason;
                return false;
            }
            if (auto& records=scene.rule_bridge->model_trace;records) for (auto& record:*records) {
                auto& row=std::get<Value::Object>(record.data);
                for (auto& [key,value]:row) if (key=="population") value=sub_detail::DecU64(index);
                row.emplace_back("opening",Value(item.opening));
            }
            const auto after=scene.runtime->Snapshot();
            PlayerRuntime::RecordSnapshotTransitionLocked(scene,before,after,receipt.action_id,
                AuthorMutationRule,{},{},action.name,false);
            if (auto found=scene.event_audits.find(after.revision);found!=scene.event_audits.end()) {
                auto& event=found->second;
                event.rule_title=action.title;
                event.summary=action.title+" · r"+std::to_string(after.revision);
            }
            changed=true;
        }
    }
    if (changed && scene.runtime->RegisterRuleSet(AuthorMutationRule,MakeAuthorMutateRuleDef())!=ErrorCode::SUCCESS) {
        error="开局写入结束后无法绑定作者编辑操作";
        return false;
    }
    return true;
}

[[nodiscard]] inline std::unique_ptr<WorldRuntime> PrepareUpdatedRuntime(
    const RuntimeWorld& world, bool bump_definition_version, std::string* err_out
) {
    const auto& bridge=world.rule_bridge;
    const auto& rules=world.rules;
    WorldCheckpoint cp=world.ActiveRuntime()->ExportCheckpoint();
    if (bump_definition_version) {
        ++cp.definition_version;
    }
    const auto new_rel_opts = BuildSessionRelationOptions(bridge->relation_types);
    if (cp.relations.IsPresent() && cp.relations.Get() != nullptr) {
        cp.relations.Get()->options = new_rel_opts;
    }

    WorldRuntimeInstallation inst;
    inst.address = cp.address;
    inst.time_domain = cp.time_domain;
    inst.definition_version = cp.definition_version;
    inst.time_domain_version = cp.time_domain_version;
    inst.profile = cp.profile;
    inst.relations = new_rel_opts;
    for (const auto& rs : rules) {
        inst.rules[rs.rule_id] = BuildExecutableRuleDefinition(rs, bridge);
    }
    if (!inst.rules.contains(AuthorMutationRule)) inst.rules[AuthorMutationRule] = MakeAuthorMutateRuleDef();

    world.BindActionTerms(cp,inst);
    std::unique_ptr<WorldRuntime> rebuilt;
    std::string rerr;
    const auto result = WorldRuntime::CreateFromCheckpoint(cp, inst, &rebuilt, &rerr);
    if (result != ErrorCode::SUCCESS || !rebuilt) {
        if (err_out) *err_out = "runtime rebuild failed: " + (rerr.empty() ? std::string(GetErrorMessage(result)) : rerr);
        return nullptr;
    }
    return rebuilt;
}


} // namespace worldloom::apps::studio_detail
