#include "../worldloom-runtime/blueprint_play.hpp"
#include "studio_support.hpp"

namespace worldloom::apps {
using namespace studio_detail;

bool authoring::BindHistory(HostedWorldSession& session,const HostSavedCheckpoint& record,
                             const WorldCheckpoint& checkpoint,std::string& error) {
    if (record.revision!=checkpoint.revision || record.world_time!=checkpoint.time ||
        checkpoint.address!=WorldAddress{session.numeric_world_id,session.numeric_branch_id}) {
        error="存档不属于该世界、分支或时间边界";
        return false;
    }
    if (!session.ReadActionTerms(record.action_terms)) {
        error="无法读取在途行动的条款";
        return false;
    }
    session.world_tick_phase=record.tick_phase;
    session.last_turn=record.turns;
    session.role_activity=record.role_activity;
    session.votes.clear();
    if (!session.subsystems) session.subsystems=std::make_unique<HostWorldDomainSubsystems>();
    if (std::holds_alternative<Value::Object>(record.cognition.data) &&
        !session.subsystems->RestoreCognitionPersistence(record.cognition)) {
        error="无法读取该边界的认知与经历";
        return false;
    }
    if (!record.definition) return true;
    session.authored_opening=*record.definition;
    session.workbench_release_ref=record.release;
    session.adopted_release.reset();
    if (!session.package_id.empty()) return true;
    const auto layout=authoring_pipeline::ReadBlueprint("history",*record.definition,
        checkpoint.profile==WorldRuntimeProfile::RELATIONS,error);
    if (!layout) return false;
    session.title=layout->title;
    session.summary=layout->summary;
    session.domain=layout->domain;
    session.domain_label=layout->domain_label;
    session.categories.clear();
    for (const auto& item:layout->categories) session.categories.emplace(item.id,item);
    session.relation_types.clear();
    for (const auto& item:layout->relation_types) session.relation_types.emplace(item.type_id,item);
    session.field_defs.clear();
    for (const auto& item:layout->fields) session.field_defs.emplace(item.field_id,item);
    session.entity_labels.clear();
    for (const auto& object:layout->entities) {
        auto& label=session.entity_labels[object.id];
        label.name=object.name;
        label.category=object.category;
        label.grid_x=object.grid_x;
        label.grid_y=object.grid_y;
    }
    session.rules=layout->rules;
    session.gameplay=layout->gameplay;
    session.views=layout->views;
    session.native_extensions=layout->native_extensions;
    session.application=layout->application;
    auto& bridge=session.rule_bridge;
    bridge=std::make_shared<HostRuleRuntimeBridge>();
    bridge->fields=session.field_defs;
    bridge->entity_labels=session.entity_labels;
    bridge->relation_types=session.relation_types;
    bridge->semantics=layout->semantics;
    return true;
}

bool authoring::InstallRuntime(const WorldPackageLoader& loader, HostedWorldSession& session,
                               const WorldCheckpoint& cp, std::string& error) {
    if (!session.package_id.empty()) return RestorePackageInstance(loader, session, cp, error);
    WorldRuntimeInstallation inst;
    inst.address = cp.address;
    inst.time_domain = cp.time_domain;
    inst.definition_version = cp.definition_version;
    inst.time_domain_version = cp.time_domain_version;
    inst.profile = cp.profile;
    inst.relations = cp.relations.Get() ? cp.relations.Get()->options : BuildSessionRelationOptions(session.relation_types);
    for (const auto& rs : session.rules)
        inst.rules[rs.rule_id] = BuildExecutableRuleDefinition(rs, session.rule_bridge);
    if (!inst.rules.contains(AuthorMutationRule)) inst.rules[AuthorMutationRule] = MakeAuthorMutateRuleDef();
    session.BindActionTerms(cp,inst);
    if (WorldRuntime::CreateFromCheckpoint(cp,inst,&session.runtime,&error)!=ErrorCode::SUCCESS || !session.runtime)
        return false;
    session.ReleaseFinishedTerms();
    if (!cp.entities.empty() && cp.entities.rbegin()->first.value>=population::first_identity)
        population::Synchronize(session,session.runtime->Snapshot());
    if (!cp.receipts.empty() && cp.receipts.rbegin()->first!=(std::numeric_limits<u64>::max)())
        session.next_action_req_seq=(std::max)(session.next_action_req_seq,cp.receipts.rbegin()->first+1);
    return true;
}

bool authoring::BindPreview(HostedWorldSession& session, const LoadedWorldPackage& pkg,
                            WorldPackageInstantiationResult instance,std::string& error) {
    if (!BindPackageInstance(session,pkg,std::move(instance),error)) return false;
    blueprint_play::NoticeOpening(session);
    return true;
}

bool authoring::StepPackage(HostedWorldSession& session, std::string& error) {
    std::map<RuleId,u64> durations,calls;
    u64 failures = 0;
    const auto step = AdvancePackageTickLocked(session, durations, calls, failures);
    error = step.error;
    if (!step.advanced || !error.empty() || failures) return false;
    if (session.projection)
        session.projection->SyncFromSnapshot(session.ActiveRuntime()->FilteredSnapshot(session.SnapshotFilter()));
    CompactPackageHistoryLocked(session, session.ActiveRuntime()->GetRevision());
    return true;
}

void WorldLoomHostApp::SyncSessionBridgeLocked(HostedWorldSession& sess) {
    if (!sess.rule_bridge) {
        sess.rule_bridge = std::make_shared<HostRuleRuntimeBridge>();
    }
    std::lock_guard<std::mutex> lk(sess.rule_bridge->mtx);
    sess.rule_bridge->fields = sess.field_defs;
    sess.rule_bridge->entity_labels = sess.entity_labels;
    sess.rule_bridge->relation_types = sess.relation_types;
    sess.rule_bridge->controlled.clear();
    if (sess.subsystems) for (const auto& [id,_]:sess.subsystems->control_handoff.Bindings()) {
        u64 number{};
        if (core::ParseJsonInteger(id,number)) sess.rule_bridge->controlled.insert(number);
    }
}

bool WorldLoomHostApp::InstallSessionRulesLocked(HostedWorldSession& sess, std::string* err_out) {
    if (!sess.runtime) return false;
    SyncSessionBridgeLocked(sess);
    bool has_platform_editor = false;
    for (const auto& rs : sess.rules) {
        if (rs.rule_id == AuthorMutationRule) has_platform_editor = true;
        const auto rdef = BuildExecutableRuleDefinition(rs, sess.rule_bridge);
        const auto rc = sess.runtime->RegisterRuleSet(rs.rule_id, rdef);
        if (rc != ErrorCode::SUCCESS) {
            if (err_out) *err_out = "failed registering rule " + std::to_string(rs.rule_id);
            return false;
        }
    }
    if (!has_platform_editor) {
        HostRuleSpec mut_spec;
        mut_spec.rule_id = AuthorMutationRule;
        mut_spec.name = "author_mutate_state";
        mut_spec.title = "单权威结构与属性变更";
        mut_spec.mode = "immediate";
        mut_spec.engine_kind = "author_mutate";
        sess.rules.push_back(mut_spec);
        if (sess.runtime->RegisterRuleSet(AuthorMutationRule, MakeAuthorMutateRuleDef()) != ErrorCode::SUCCESS) {
            if (err_out) *err_out = "failed registering the authoring operation";
            return false;
        }
    }
    return true;
}

void WorldLoomHostApp::InstallBlueprintLocked(const BlueprintDescriptor& bp,HostedWorldSession&& sess,
        std::string_view requested_title,const CommonVersionRef& bound_release_ref) {
    const auto world_key=sess.world_key;
    const auto final_id=sess.world_id;
    ++next_world_num_;
    sess.template_id = bp.id;
    sess.domain = bp.domain.empty() ? "custom" : bp.domain;
    sess.domain_label = bp.domain_label.empty() ? "自定义通用世界" : bp.domain_label;
    sess.title = requested_title.empty() ? bp.title : std::string(requested_title);
    sess.summary = bp.summary;
    sess.workbench_release_ref=bound_release_ref;
    pagination_svc_.BindWorldRuntime(
        world_key, sess.runtime.get(),
        bp.entities.empty() ? PersistentIdentity{} : bp.entities.front().id,
        bp.fields.empty() ? 1u : bp.fields.front().field_id,
        sess.template_id, true);
    ext_wb_.Branches().BindLiveWorldRuntime(world_key, sess.runtime.get());
    if (!branch_tree_.TrunkAddress().IsValid()) {
        (void)branch_tree_.InitTrunk(*sess.runtime);
    }
    OpenDurableStoreLocked(sess);
    AppendAuditEntryLocked(
        observability::AuditOpcode::OP_CREATOR_SPAWN_CLASS,
        0,
        SubjectToAuditGuid("studio-author"),
        "instantiate_blueprint:" + world_key);

    worlds_.emplace(world_key, std::move(sess));
    wb_.Policies().SetScopeParent("world:" + final_id, "studio");
    wb_.Policies().SetScopeParent("instance:"+world_key,"world:"+final_id);
}

bool WorldLoomHostApp::PrepareBlueprintSessionLocked(
        const BlueprintDescriptor& bp, HostedWorldSession& sess, std::string* err_out) {
    for (const auto& c : bp.categories) sess.categories.insert_or_assign(c.id, c);
    for (const auto& r : bp.relation_types) sess.relation_types.insert_or_assign(r.type_id, r);
    for (const auto& f : bp.fields) sess.field_defs.emplace(f.field_id, f);
    sess.rules = bp.rules;
    sess.gameplay = bp.gameplay;
    sess.views = bp.views;
    sess.native_extensions=bp.native_extensions;
    sess.application = bp.application;
    sess.rule_bridge = std::make_shared<HostRuleRuntimeBridge>();
    sess.rule_bridge->semantics=bp.semantics;
    sess.subsystems = std::make_unique<HostWorldDomainSubsystems>();
    auto rt = std::make_unique<WorldRuntime>(
        WorldAddress{sess.numeric_world_id, sess.numeric_branch_id}, 1u, 0, 1ULL, 1ULL,
        BuildSessionRelationOptions(sess.relation_types));
    sess.runtime = std::move(rt);

    for (const auto& ent : bp.entities) {
        const auto er = sess.runtime->CreateEntity(ent.id, ent.fields);
        if (!er.Succeeded()) {
            if (err_out) *err_out = "failed to create seed entity " + ent.name;
            return false;
        }
        sess.entity_labels.emplace(
            er.identity,
            HostEntityLabelSpec{ent.name, ent.category, ent.grid_x, ent.grid_y, std::nullopt, std::nullopt, false});
    }

    if (!InstallSessionRulesLocked(sess, err_out)) {
        return false;
    }

    const auto seed=[&](bool roster,std::string& problem) {
        for (const auto& rel:bp.relations) {
            if ((rel.from.value>=population::first_identity || rel.to.value>=population::first_identity)!=roster) continue;
            if (!sess.runtime->HasEntity(rel.from) || !sess.runtime->HasEntity(rel.to)) {
                problem="开局关系「"+rel.note+"」所需的成员没有产生";
                return false;
            }
            ActionRequest req;
            req.address=sess.runtime->GetAddress();
            req.actor=rel.from;
            req.target=rel.to;
            req.rule_id=AuthorMutationRule;
            req.request_id=sess.next_action_req_seq++;
            req.parameters=rel.term.Request(rel.type_id,sub_detail::HexEncode(rel.note));
            std::optional<kernel::WorldSnapshot> before;
            if (roster) before.emplace(sess.runtime->Snapshot());
            const auto receipt=sess.runtime->SubmitAction(req);
            if (!receipt.Succeeded() || receipt.state!=kernel::ActionState::COMPLETED) {
                problem="无法建立开局关系「"+rel.note+"」 "+receipt.reason;
                return false;
            }
            if (before) {
                const auto after=sess.runtime->Snapshot();
                PlayerRuntime::RecordSnapshotTransitionLocked(sess,*before,after,receipt.action_id,
                    AuthorMutationRule,rel.from,rel.to,"opening",false);
                if (auto entry=sess.event_audits.find(after.revision);entry!=sess.event_audits.end()) {
                    entry->second.rule_title="建立开局关系 "+rel.note;
                    entry->second.summary=entry->second.rule_title+" · r"+std::to_string(after.revision);
                }
            }
        }
        return true;
    };
    std::string constraint_error;
    if (!seed(false,constraint_error) || !ApplyOpeningBatches(sess,{},constraint_error) || !seed(true,constraint_error) ||
        !sess.rule_bridge->AcceptState(*sess.runtime,constraint_error)) {
        if (err_out) *err_out=constraint_error;
        return false;
    }

    blueprint_play::NoticeOpening(sess);
    sess.subsystems->delivery.BindWorldRuntime(sess.runtime.get());
    return true;
}

bool WorldLoomHostApp::InstantiateWorldPackage(
    std::string_view package_id,
    std::string_view requested_world_id,
    std::string_view requested_title,
    const Value& params,
    std::string* out_world_key,
    std::string* err_out
) {
    const auto issues=package_loader_.Discover(config_.packages_dir);
    if (!issues.empty() && !package_loader_.FindPackage(package_id)) {
        if (err_out) *err_out=issues.front();
        return false;
    }
    std::lock_guard<std::mutex> lock(worlds_mutex_);
    return InstantiateWorldPackageLocked(
        package_id, requested_world_id, requested_title, params, out_world_key, err_out);
}

bool WorldLoomHostApp::InstantiateWorldPackageLocked(
    std::string_view package_id,
    std::string_view requested_world_id,
    std::string_view requested_title,
    const Value& params,
    std::string* out_world_key,
    std::string* err_out, std::string_view content_digest,
    WorldPackageInstantiationResult* prepared
) {
    const LoadedWorldPackage* pkg = package_loader_.FindPackage(package_id, content_digest);
    if (!pkg) {
        if (err_out) *err_out = "unknown package_id: " + std::string(package_id);
        return false;
    }

    std::string base_id = requested_world_id.empty() ? pkg->package_id : SanitizeId(requested_world_id);
    std::string final_id = base_id;
    std::uint64_t suffix = 1;
    while (HasInstance(final_id + "@main")) {
        ++suffix;
        final_id = base_id + "-" + std::to_string(suffix);
    }
    const std::string world_key = final_id + "@main";
    const std::uint64_t num_wid = next_world_num_++;

    auto inst = prepared ? std::move(*prepared) : package_loader_.InstantiatePackage(
        package_id, WorldAddress{num_wid, 1ULL}, params, {}, pkg->content_digest);
    if (!inst.ok || !inst.session || !inst.session->MutableRuntime()) {
        if (err_out) *err_out = inst.error_message.empty() ? "package instantiation failed" : inst.error_message;
        return false;
    }

    HostedWorldSession sess;
    sess.world_key = world_key;
    sess.world_id = final_id;
    sess.branch_id = "main";
    sess.template_id = pkg->package_id;
    sess.package_id = pkg->package_id;
    sess.package_params = params;
    sess.domain=pkg->extension.empty()?"objects":pkg->extension;
    if (!common_detail::ReadString(pkg->definition_catalog_json,"domain_label",sess.domain_label))
        sess.domain_label=pkg->display_name;
    sess.title = requested_title.empty()
        ? (pkg->display_name.empty() ? pkg->package_id : pkg->display_name)
        : std::string(requested_title);
    sess.summary = "Package " + pkg->package_id + " v" + pkg->version_text + " (digest=" + pkg->content_digest + ")";
    sess.numeric_world_id = num_wid;
    sess.numeric_branch_id = 1ULL;
    sess.categories = DefaultCategories();
    sess.relation_types = DefaultRelationTypes();
    sess.rule_bridge=std::make_shared<HostRuleRuntimeBridge>();
    sess.subsystems=std::make_unique<HostWorldDomainSubsystems>();
    std::string bind_error;
    if (!BindPackageInstance(sess,*pkg,std::move(inst),bind_error)) {
        if (err_out) *err_out=std::move(bind_error);
        return false;
    }
    blueprint_play::NoticeOpening(sess);
    if (!InitializePackagePolicy(wb_.Policies(), config_.authority, sess, *pkg)) {
        if (err_out) *err_out = "Could not persist initial package policy";
        return false;
    }

    auto* rt = sess.ActiveRuntime();
    const auto snap = rt->Snapshot();
    for (const auto& [pid, est] : snap.entities) {
        if (sess.entity_labels.contains(pid)) continue;
        const auto get=[&](u32 field,const std::string& fallback) {
            const auto it=est.fields.find(field);
            if (it!=est.fields.end()) if (const auto* text=std::get_if<std::string>(&it->second.StorageValue());
                text && !text->empty()) return *text;
            return fallback;
        };
        const auto cat=get(ObjectMetadata::ClassTag,"entity");
        const auto ename=get(ObjectMetadata::Name,cat+" #"+std::to_string(pid.value));
        sess.entity_labels.emplace(
            pid,
            HostEntityLabelSpec{ename, cat, 0, 0, std::nullopt, std::nullopt, false});
    }

    sess.subsystems->delivery.BindWorldRuntime(rt);
    const PersistentIdentity first_ent = snap.entities.empty() ? PersistentIdentity{1} : snap.entities.begin()->first;
    pagination_svc_.BindWorldRuntime(world_key, rt, first_ent, 1u, pkg->package_id, true);
    ext_wb_.Branches().BindLiveWorldRuntime(world_key, rt);
    if (!branch_tree_.TrunkAddress().IsValid()) {
        (void)branch_tree_.InitTrunk(*rt);
    }
    OpenDurableStoreLocked(sess);
    AppendAuditEntryLocked(
        observability::AuditOpcode::OP_CREATOR_SPAWN_CLASS,
        static_cast<u64>(std::max<WorldTime>(0, snap.time)),
        SubjectToAuditGuid("studio-author"),
        "instantiate_package:" + pkg->package_id + "->" + world_key);

    worlds_.emplace(world_key, std::move(sess));
    if (out_world_key) *out_world_key = world_key;
    return true;
}

} // namespace worldloom::apps
