#include "studio_support.hpp"

namespace worldloom::apps {
using namespace studio_detail;

// A full inspection retains historical entities and the source of every field.
// Encode one entity at a time so the JSON tree never holds every source at once.
constexpr std::size_t kMaxInspectionBytes = 128u * 1024u * 1024u;

[[nodiscard]] external::WorldHttpApiResponse InspectionResponse(Value::Object metadata, std::string entities) {
    // Preserve canonical ordering without searching for a placeholder in user data.
    Value::Object before, after;
    for (auto& field : metadata) {
        (Utf8ByteLess(field.first, "entities") ? before : after).push_back(std::move(field));
    }
    std::string prefix, suffix;
    if (SerializeCanonicalJson(Value{std::move(before)}, prefix, nullptr, HostJsonLimits()) != JsonError::NONE ||
        SerializeCanonicalJson(Value{std::move(after)}, suffix, nullptr, HostJsonLimits()) != JsonError::NONE) {
        return ErrorResponse(500, "Cannot encode world inspection metadata", "serialization_failed");
    }
    prefix.pop_back();
    if (prefix.size() > 1) prefix += ',';
    prefix += "\"entities\":";
    if (suffix.size() > 2) suffix.front() = ',';
    else suffix = "}";
    if (prefix.size() + entities.size() + suffix.size() > kMaxInspectionBytes)
        return ErrorResponse(500, "World inspection exceeds the response limit", "capacity_exceeded");
    entities.insert(0, prefix);
    entities += suffix;
    return {200, "application/json; charset=utf-8", std::move(entities)};
}

[[nodiscard]] std::string KnowledgeName(WorldObservationKnowledge k) {
    switch (k) {
        case WorldObservationKnowledge::KNOWN: return "KNOWN";
        case WorldObservationKnowledge::UNKNOWN: return "UNKNOWN";
        case WorldObservationKnowledge::UNAVAILABLE: return "UNAVAILABLE";
    }
    return "UNKNOWN";
}

Value HostedWorldSession::DescribeCognition(const WorldSnapshot& snap,u64 actor_id) const {
    if (!actor_id) {
        std::set<u64> ids;
        for (const auto& [id,_]:subsystems->actor_beliefs) ids.insert(id);
        for (const auto& [id,_]:subsystems->actor_memories) ids.insert(id);
        if (gameplay) for (const auto& role:gameplay->roles) ids.insert(role.actor);
        for (const auto& [_,event]:event_audits) if (event.actor_id) ids.insert(event.actor_id);
        Value::Array actors;
        for (const auto id:ids) {
            const PersistentIdentity entity{id};
            if (!snap.HasEntity(entity)) continue;
            const auto label=entity_labels.find(entity);
            if (label!=entity_labels.end() && label->second.retired) continue;
            actors.emplace_back(Value::Object{{"id",Value(std::to_string(id))},
                {"name",Value(label==entity_labels.end() ? "#"+std::to_string(id) : label->second.name)}});
        }
        return Value(Value::Object{{"actors",Value(std::move(actors))}});
    }
    Value::Array b_arr;
    if (const auto bit = this->subsystems->actor_beliefs.find(actor_id); bit != this->subsystems->actor_beliefs.end()) {
        for (const auto& [bk, rec] : bit->second.Records()) {
            Value::Object bo;
            common_detail::PutField(bo, "subject_id", MakeDecimalU64(bk.subject.value));
            const auto slit = this->entity_labels.find(bk.subject);
            common_detail::PutField(bo, "subject_name", Value{slit != this->entity_labels.end() ? slit->second.name : ("#" + std::to_string(bk.subject.value))});
            common_detail::PutField(bo, "predicate_field_id", MakeDecimalU64(bk.predicate_id));
            const auto fdef = this->field_defs.find(static_cast<u32>(bk.predicate_id));
            common_detail::PutField(bo, "predicate_name", Value{fdef != this->field_defs.end() ? fdef->second.label : ("field_" + std::to_string(bk.predicate_id))});
            common_detail::PutField(bo, "claim_value", sub_detail::PropToJson(rec.claim_value));
            common_detail::PutField(bo,"source_revision",Value(std::to_string(rec.source_fact_id)));
            common_detail::PutField(bo, "raw_confidence", MakeDecimalF64(rec.confidence));
            common_detail::PutField(bo, "decayed_confidence", MakeDecimalF64(narrative::ComputeDecayedConfidence(rec, snap.time)));
            common_detail::PutField(bo, "last_observed_time", MakeDecimalI64(rec.last_observed_time));
            common_detail::PutField(bo, "is_direct", Value{rec.is_direct_observation});
            common_detail::PutField(bo, "is_debunked", Value{rec.is_debunked});
            const auto gt = snap.ReadField(bk.subject, static_cast<u32>(bk.predicate_id));
            common_detail::PutField(bo, "ground_truth_value", gt.has_value() ? sub_detail::PropToJson(*gt) : Value{});
            common_detail::PutField(bo, "matches_ground_truth", Value{gt.has_value() && *gt == rec.claim_value});
            b_arr.push_back(common_detail::MakeObject(std::move(bo)));
        }
    }

    Value::Array m_arr;
    if (const auto mit = this->subsystems->actor_memories.find(actor_id); mit != this->subsystems->actor_memories.end()) {
        for (const auto& m : mit->second.Records()) {
            Value::Object mo;
            common_detail::PutField(mo, "memory_id", MakeDecimalU64(m.memory_id));
            common_detail::PutField(mo, "timestamp", MakeDecimalI64(m.timestamp));
            common_detail::PutField(mo, "x", MakeDecimalF64(m.spatial_pos.x));
            common_detail::PutField(mo, "y", MakeDecimalF64(m.spatial_pos.y));
            common_detail::PutField(mo, "significance", MakeDecimalF64(m.significance));
            common_detail::PutField(mo, "primary_actor", MakeDecimalU64(m.primary_actor.value));
            common_detail::PutField(mo, "summary", Value{m.summary});
            common_detail::PutField(mo, "permanent", Value{(m.flags & narrative::MEMORY_FLAG_PERMANENT) != 0});
            m_arr.push_back(common_detail::MakeObject(std::move(mo)));
        }
    }

    const std::string akey = std::to_string(actor_id);
    const auto binding=this->subsystems->control_handoff.GetControlBinding(akey);
    Value::Array ah_arr,hh_arr;
    for (const auto& [_,event]:this->event_audits) {
        if (!actor_id || event.actor_id!=actor_id) continue;
        ah_arr.emplace_back(Value::Object{{"action_id",MakeDecimalU64(event.action_id)},
            {"rule_id",MakeDecimalU64(event.rule_id)},{"revision",MakeDecimalU64(event.revision)},
            {"world_time",MakeDecimalI64(event.world_time)},{"summary",Value(event.summary)}});
    }
    for (const auto& hh : this->subsystems->control_handoff.QueryHandoffHistory(akey)) {
        Value::Object o;
        common_detail::PutField(o, "handoff_id", Value{hh.handoff_id});
        common_detail::PutField(o, "ok", Value{hh.ok});
        common_detail::PutField(o, "from_controller", Value{hh.from_controller});
        common_detail::PutField(o, "to_controller", Value{hh.to_controller});
        common_detail::PutField(o, "old_binding_id", Value{hh.old_binding_id});
        common_detail::PutField(o, "new_binding_id", Value{hh.new_binding_id});
        common_detail::PutField(o, "new_revision", MakeDecimalU64(hh.new_revision));
        hh_arr.push_back(common_detail::MakeObject(std::move(o)));
    }

    Value::Object ctrl_obj;
    common_detail::PutField(ctrl_obj, "actor_key", Value{akey});
    common_detail::PutField(ctrl_obj,"bound",Value(binding.has_value()));
    if (binding) {
        common_detail::PutField(ctrl_obj,"binding_id",Value(binding->binding_id));
        common_detail::PutField(ctrl_obj,"controller_id",Value(binding->controller_id));
        common_detail::PutField(ctrl_obj,"revision",MakeDecimalU64(binding->revision));
        const auto mode=binding->mode==narrative::ControlMode::EXCLUSIVE ? "EXCLUSIVE" :
            binding->mode==narrative::ControlMode::COLLABORATIVE_PROPOSE_CONFIRM ? "COLLABORATIVE_PROPOSE_CONFIRM" :
            binding->mode==narrative::ControlMode::ARBITRATED_PRIORITY ? "ARBITRATED_PRIORITY" : "UNASSIGNED";
        common_detail::PutField(ctrl_obj,"mode",Value(mode));
    }
    common_detail::PutField(ctrl_obj, "action_history", Value{std::move(ah_arr)});
    common_detail::PutField(ctrl_obj, "handoff_history", Value{std::move(hh_arr)});

    Value::Object out;
    common_detail::PutField(out, "ok", Value{true});
    common_detail::PutField(out, "world_key", Value{this->world_key});
    common_detail::PutField(out, "actor_id", MakeDecimalU64(actor_id));
    common_detail::PutField(out, "world_time", MakeDecimalI64(snap.time));
    if (gameplay) {
        Value::Array roles;
        for (const auto& role:gameplay->roles) if (role.actor==actor_id && !role.memory_scope.empty()) {
            auto recalled=blueprint_play::Recall(*this,role,snap.time,128);
            std::get<Value::Object>(recalled.data).emplace_back("title",Value(role.title));
            roles.push_back(std::move(recalled));
        }
        if (!roles.empty()) out.emplace_back("roles",Value(std::move(roles)));
    }
    common_detail::PutField(out, "beliefs", Value{std::move(b_arr)});
    common_detail::PutField(out, "memories", Value{std::move(m_arr)});
    common_detail::PutField(out, "control", common_detail::MakeObject(std::move(ctrl_obj)));
    return common_detail::MakeObject(std::move(out));
}

external::WorldHttpApiResponse WorldLoomHostApp::WorldInspection(
        std::string_view path, std::string_view query, const CommonPrincipalRef& caller) {
    if (path == "/api/v1/worlds/inspect") {
        std::string world_key = QueryParam(query, "world_key");
        if (world_key.empty()) world_key = QueryParam(query, "world");
        std::string perspective = QueryParam(query, "perspective");
        if (!perspective.empty() && perspective != "actor" && perspective != "author") return ErrorResponse(400, "Unknown observation perspective");
        const bool include_closed = (QueryParam(query, "include_closed_relations") == "1");
        const bool include_retired = (QueryParam(query, "include_retired") == "1");
        const std::string obs_str = QueryParam(query, "observer_entity");
        std::uint64_t observer_id = 0;
        if (!obs_str.empty()) {
            std::int64_t parsed = 0;
            if (sub_detail::ParseI64Text(obs_str, parsed) && parsed > 0) {
                observer_id = static_cast<std::uint64_t>(parsed);
            }
        }

        std::unique_lock<std::mutex> lock(worlds_mutex_);
        const auto* sess_ptr = FindWorldSessionByKey(worlds_, world_key);
        if (!sess_ptr || !sess_ptr->ActiveRuntime()) {
            return ErrorResponse(404, "world not found: " + world_key, "not_found");
        }
        const auto& sess = *sess_ptr;
        const auto* active_rt = sess.ActiveRuntime();
        if (!CanAccessHostedWorld(caller, sess, "world:query")) return ErrorResponse(403, "World query denied", "forbidden");
        const bool author_allowed = CanAccessHostedWorld(caller, sess, "draft:edit");
        if (perspective.empty()) perspective = author_allowed ? "author" : "actor";
        if (perspective == "author" && !author_allowed) return ErrorResponse(403, "Author view denied", "forbidden");
        auto snap = active_rt->Snapshot();
        if (!author_allowed) {
            const auto bound = !sess.definition_session ? blueprint_play::Observer(sess,caller) :
                caller.subject.starts_with("player:") ? FindPlayerEntityByName(sess,snap, caller.subject.substr(7)) : PersistentIdentity{};
            if (observer_id && observer_id != bound.value) return ErrorResponse(403, "Observer binding mismatch", "forbidden");
            observer_id = bound.value;
        }
        if (perspective == "actor")
            RestrictParticipantSnapshot(snap,sess,PersistentIdentity{observer_id},blueprint_play::ObserverRole(sess,caller));
        const auto def_ver = active_rt->GetDefinitionVersion();

        std::set<decltype(sess.relation_types)::key_type> visible_types;
        Value::Array rel_arr;
        if (snap.relations.IsPresent() && snap.relations.Get() != nullptr) {
            for (const auto& [rid, fact] : snap.relations.Get()->facts) {
                const bool is_closed=!RelationTerm::Open(fact,snap.time);
                if ((is_closed || fact.spec.begin>snap.time) && (!include_closed || perspective=="actor")) continue;

                PersistentIdentity from_id{}, to_id{};
                for (const auto& ep : fact.spec.endpoints) {
                    if (ep.role_id == 1) from_id = ep.entity;
                    if (ep.role_id == 2) to_id = ep.entity;
                }
                if (!include_retired) {
                    const auto flit = sess.entity_labels.find(from_id);
                    const auto tlit = sess.entity_labels.find(to_id);
                    if ((flit != sess.entity_labels.end() && flit->second.retired) ||
                        (tlit != sess.entity_labels.end() && tlit->second.retired)) {
                        continue;
                    }
                }
                const auto rtit = sess.relation_types.find(fact.spec.type.type_id);
                const std::string tname = (rtit != sess.relation_types.end())
                    ? rtit->second.name : ("rel_" + std::to_string(fact.spec.type.type_id));
                const std::string tlabel = (rtit != sess.relation_types.end() && !rtit->second.label.empty())
                    ? rtit->second.label : tname;

                Value::Object ro;
                common_detail::PutField(ro, "relation_id", MakeDecimalU64(rid.value));
                common_detail::PutField(ro, "type_id", MakeDecimalU64(fact.spec.type.type_id));
                common_detail::PutField(ro, "type_name", Value{tname});
                common_detail::PutField(ro, "type_label", Value{tlabel});
                common_detail::PutField(ro, "from_entity", MakeDecimalU64(from_id.value));
                common_detail::PutField(ro, "to_entity", MakeDecimalU64(to_id.value));
                common_detail::PutField(ro, "begin_time", MakeDecimalI64(fact.spec.begin));
                common_detail::PutField(ro, "closed", Value{is_closed});
                if (is_closed) common_detail::PutField(ro,"closed_time",MakeDecimalI64(
                    fact.closed?fact.closed->time:fact.spec.planned_end.value_or(snap.time)));
                RelationTerm::Describe(ro,fact,snap.time,snap.relations.Get());
                if (const auto ait = fact.spec.attributes.find(1); ait != fact.spec.attributes.end()) {
                    common_detail::PutField(ro, "note", sub_detail::PropToJson(ait->second));
                }
                visible_types.insert(fact.spec.type.type_id);
                rel_arr.push_back(common_detail::MakeObject(std::move(ro)));
            }
        }

        const bool is_actor_view=perspective=="actor";
        const PersistentIdentity proj_observer{observer_id};
        std::set<u32> visible_fields;
        std::set<std::string> visible_categories;
        std::size_t retired_count = 0, entity_count = 0;
        const auto limits = HostJsonLimits();
        std::string entities = "[";
        for (const auto& [pid, est] : snap.entities) {
            const auto lit = sess.entity_labels.find(pid);
            const bool is_retired = (lit != sess.entity_labels.end() && lit->second.retired);
            if (is_retired) {
                ++retired_count;
                if (!include_retired) continue;
            }
            if (++entity_count > limits.max_container_items)
                return ErrorResponse(500, "World inspection exceeds the entity limit", "capacity_exceeded");

            Value::Object eo;
            common_detail::PutField(eo, "id", MakeDecimalU64(pid.value));
            common_detail::PutField(eo, "name", Value{lit != sess.entity_labels.end() ? lit->second.name : ("Entity #" + std::to_string(pid.value))});
            const std::string cat_id = lit != sess.entity_labels.end() ? lit->second.category : "entity";
            visible_categories.insert(cat_id);
            common_detail::PutField(eo, "category", Value{cat_id});
            if (const auto cit = sess.categories.find(cat_id); cit != sess.categories.end()) {
                common_detail::PutField(eo, "category_label", Value{cit->second.label});
                common_detail::PutField(eo, "category_color", Value{cit->second.color});
            }
            common_detail::PutField(eo, "grid_x", MakeDecimalI64(lit != sess.entity_labels.end() ? lit->second.grid_x : 2));
            common_detail::PutField(eo, "grid_y", MakeDecimalI64(lit != sess.entity_labels.end() ? lit->second.grid_y : 2));
            if (lit != sess.entity_labels.end() && lit->second.canvas_x.has_value()) {
                common_detail::PutField(eo, "canvas_x", MakeDecimalF64(*lit->second.canvas_x));
            }
            if (lit != sess.entity_labels.end() && lit->second.canvas_y.has_value()) {
                common_detail::PutField(eo, "canvas_y", MakeDecimalF64(*lit->second.canvas_y));
            }
            common_detail::PutField(eo, "retired", Value{is_retired});
            common_detail::PutField(eo, "born_world_id", MakeDecimalU64(est.born.address.world_id));
            common_detail::PutField(eo, "born_branch_id", MakeDecimalU64(est.born.address.branch_id));
            common_detail::PutField(eo, "born_revision", MakeDecimalU64(est.born.revision));

            Value::Object fields_obj;
            Value::Object sources_obj;
            for (const auto& [id,value]:est.fields) {
                if ((is_actor_view && !id) || (!sess.definition_session && population::Internal(id))) continue;
                const auto field=sess.field_defs.find(id);
                const auto name=field==sess.field_defs.end() ? "field_"+std::to_string(id) : field->second.name;
                visible_fields.insert(id);
                UpsertField(fields_obj,name,sub_detail::PropToJson(value));
                UpsertField(sources_obj,name,Value(Value::Object{
                    {"source_kind",Value(is_actor_view ? "participant" : "world")},
                    {"revision",MakeDecimalU64(snap.revision)},{"world_time",MakeDecimalI64(snap.time)}}));
            }
            common_detail::PutField(eo, "fields", common_detail::MakeObject(std::move(fields_obj)));
            common_detail::PutField(eo, "field_sources", common_detail::MakeObject(std::move(sources_obj)));
            std::string row;
            if (SerializeCanonicalJson(Value{std::move(eo)}, row, nullptr, limits) != JsonError::NONE)
                return ErrorResponse(500, "Cannot encode world inspection entity", "serialization_failed");
            if (entities.size() + row.size() + 2 > kMaxInspectionBytes)
                return ErrorResponse(500, "World inspection exceeds the response limit", "capacity_exceeded");
            if (entity_count > 1) entities += ',';
            entities += row;
        }
        entities += ']';

        Value::Array cat_arr, rt_arr, fdef_arr, r_arr;
        for (const auto& [id,c]:sess.categories) if (!is_actor_view || visible_categories.contains(id)) cat_arr.push_back(c.ToValue());
        for (const auto& [id,rt]:sess.relation_types) if (!is_actor_view || visible_types.contains(id)) rt_arr.push_back(rt.ToValue());
        for (const auto& [id,fd]:sess.field_defs) if (!is_actor_view || visible_fields.contains(id)) fdef_arr.push_back(fd.ToValue());
        if (!is_actor_view) for (const auto& rs:sess.rules) r_arr.push_back(rs.ToValue());

        Value::Object pparams_obj;
        if (!is_actor_view && sess.rule_bridge) {
            std::lock_guard<std::mutex> lk(sess.rule_bridge->mtx);
            for (const auto& [pk, pv] : sess.rule_bridge->policy_params) {
                common_detail::PutField(pparams_obj, pk, MakeDecimalI64(pv));
            }
        }

        Value::Array aa_arr;
        if (!is_actor_view) for (const auto& act:active_rt->ActiveActions()) {
            Value::Object ao;
            common_detail::PutField(ao, "action_id", MakeDecimalU64(act.action_id));
            common_detail::PutField(ao, "rule_id", MakeDecimalU64(act.request.rule_id));
            std::string rtitle = "Rule #" + std::to_string(act.request.rule_id);
            if (const auto* terms=sess.PendingRule(act)) {
                rtitle=terms->title.empty()?terms->name:terms->title;
                if (const auto due=terms->Due(act.started_time)) ao.emplace_back("due_at",MakeDecimalI64(*due));
                ao.emplace_back("cancellable",Value(terms->cancellable));
                ao.emplace_back("spent_at_start",MakeDecimalI64(terms->spent_at_start));
                ao.emplace_back("terms_locked",Value(sess.action_terms.contains(act.action_id)));
            }
            common_detail::PutField(ao, "rule_title", Value{rtitle});
            common_detail::PutField(ao, "actor", MakeDecimalU64(act.request.actor.value));
            common_detail::PutField(ao, "target", MakeDecimalU64(act.request.target.value));
            common_detail::PutField(ao, "parameters", Value{act.request.parameters});
            common_detail::PutField(ao, "state", Value{ActionStateName(act.state)});
            common_detail::PutField(ao, "started_time", MakeDecimalI64(act.started_time));
            common_detail::PutField(ao, "started_revision", MakeDecimalU64(act.started_revision));
            Value::Array res_arr;
            for (const auto& item:act.reservations)
                res_arr.emplace_back(Value::Object{{"entity_id",MakeDecimalU64(item.entity.value)},
                    {"field_id",MakeDecimalU64(item.field_id)},{"delta",sub_detail::PropToJson(item.value)}});
            common_detail::PutField(ao, "reservations", Value{std::move(res_arr)});
            aa_arr.push_back(common_detail::MakeObject(std::move(ao)));
        }

        // Recent events with causal diffs & formal WorldPresentationProjector::Project (NO ExportCheckpoint!)
        Value::Array ev_arr;
        const auto recent_evs = active_rt->GetEventsAfter(snap.revision > 40u ? (snap.revision - 40u) : 0u);
        const std::size_t ev_begin = recent_evs.size() > 40u ? (recent_evs.size() - 40u) : 0u;
        if (!is_actor_view) for (std::size_t i=ev_begin;i<recent_evs.size();++i) {
            const auto& e = recent_evs[i];
            Value::Object evo;
            common_detail::PutField(evo, "event_id", MakeDecimalU64(e.event_id));
            common_detail::PutField(evo, "revision", MakeDecimalU64(e.revision));
            common_detail::PutField(evo, "time", MakeDecimalI64(e.time));
            common_detail::PutField(evo, "rule_id", MakeDecimalU64(e.rule_id));
            common_detail::PutField(evo, "action_id", MakeDecimalU64(e.action_id));
            common_detail::PutField(evo, "mutations", MakeDecimalU64(e.mutation_count));
            common_detail::PutField(evo, "relation_effects", MakeDecimalU64(e.relation_effect_count));

            std::string rtitle = "Rule #" + std::to_string(e.rule_id);
            for (const auto& rs : sess.rules) {
                if (rs.rule_id == e.rule_id) { rtitle = rs.title.empty() ? rs.name : rs.title; break; }
            }
            common_detail::PutField(evo, "rule_title", Value{rtitle});

            if (e.action_id && proj_observer.IsValid()) {
                WorldPresentationFeedback fb;
                const WorldPresentationRequest preq{snap.address, proj_observer, e.action_id};
                const WorldPresentationPolicy ppol = [&](const ActionRecord& rec, const WorldPresentationRequest&) {
                    if (!is_actor_view) return WorldObservationKnowledge::KNOWN;
                    if (rec.request.rule_id == AuthorMutationRule) {
                        // Hide author-only field mutations in actor presentation feedback
                        if (const auto aud = sess.event_audits.find(e.revision); aud != sess.event_audits.end()) {
                            for (const auto& fc : aud->second.field_changes) {
                                const auto fdef = sess.field_defs.find(fc.field_id);
                                if (fdef != sess.field_defs.end() && fdef->second.visibility == "author_only") {
                                    return WorldObservationKnowledge::UNKNOWN;
                                }
                            }
                        }
                    }
                    return WorldObservationKnowledge::KNOWN;
                };
                if (WorldPresentationProjector::Project(*active_rt, preq, ppol, &fb) == ErrorCode::SUCCESS) {
                    Value::Object po;
                    common_detail::PutField(po, "knowledge", Value{KnowledgeName(fb.knowledge)});
                    common_detail::PutField(po, "truth", Value{"COMMITTED"});
                    if (fb.detail.has_value()) {
                        common_detail::PutField(po, "actor", MakeDecimalU64(fb.detail->actor.value));
                        common_detail::PutField(po, "target", MakeDecimalU64(fb.detail->target.value));
                        common_detail::PutField(po, "state", Value{ActionStateName(fb.detail->state)});
                        common_detail::PutField(po, "effects_applied", Value{fb.detail->effects_applied});
                    }
                    common_detail::PutField(evo, "presentation", common_detail::MakeObject(std::move(po)));
                }
            }

            if (const auto aud_it = sess.event_audits.find(e.revision); aud_it != sess.event_audits.end()) {
                const auto& aud = aud_it->second;
                common_detail::PutField(evo, "actor_id", MakeDecimalU64(aud.actor_id));
                common_detail::PutField(evo, "target_id", MakeDecimalU64(aud.target_id));
                if (!is_actor_view) {
                    common_detail::PutField(evo, "principal_subject", Value{aud.principal_subject});
                }
                Value::Array fc_arr, rc_arr;
                for (const auto& fc : aud.field_changes) {
                    fc_arr.push_back(fc.ToValue());
                }
                for (const auto& rc_item : aud.relation_changes) {
                    rc_arr.push_back(rc_item.ToValue());
                }
                common_detail::PutField(evo, "field_changes", Value{std::move(fc_arr)});
                common_detail::PutField(evo, "relation_changes", Value{std::move(rc_arr)});
            }
            ev_arr.push_back(common_detail::MakeObject(std::move(evo)));
        }

        Value::Array ck_arr;
        for (const auto& ck : sess.checkpoints) {
            Value::Object cko;
            common_detail::PutField(cko, "checkpoint_id", Value{ck.checkpoint_id});
            common_detail::PutField(cko, "label", Value{ck.label});
            common_detail::PutField(cko, "revision", MakeDecimalU64(ck.revision));
            common_detail::PutField(cko, "world_time", MakeDecimalI64(ck.world_time));
            common_detail::PutField(cko, "byte_count", MakeDecimalU64(ck.Size()));
            common_detail::PutField(cko, "content_sha256", Value{ck.content_sha256});
            ck_arr.push_back(common_detail::MakeObject(std::move(cko)));
        }

        const auto m = active_rt->GetRuntimeMetrics();
        Value::Object met_obj;
        common_detail::PutField(met_obj, "incremental_commits", MakeDecimalU64(m.incremental_commits));
        common_detail::PutField(met_obj, "full_world_copies", MakeDecimalU64(m.full_world_copies));
        common_detail::PutField(met_obj, "full_checkpoint_checks", MakeDecimalU64(m.full_checkpoint_checks));
        common_detail::PutField(met_obj, "occ_commits", MakeDecimalU64(m.occ_commits));
        common_detail::PutField(met_obj, "occ_conflicts", MakeDecimalU64(m.occ_conflicts));

        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "world_key", Value{sess.world_key});
        common_detail::PutField(out, "world_id", Value{sess.world_id});
        common_detail::PutField(out, "branch_id", Value{sess.branch_id});
        common_detail::PutField(out, "parent_branch", Value{sess.parent_branch});
        common_detail::PutField(out, "template_id", Value{sess.template_id});
        common_detail::PutField(out, "package_id", Value{sess.package_id});
        common_detail::PutField(out, "domain", Value{sess.domain});
        common_detail::PutField(out, "domain_label", Value{sess.domain_label});
        common_detail::PutField(out, "title", Value{sess.title});
        common_detail::PutField(out, "summary", Value{sess.summary});
        common_detail::PutField(out, "definition_version", MakeDecimalU64(def_ver));
        common_detail::PutField(out, "perspective", Value{perspective});
        common_detail::PutField(out, "observer_entity", MakeDecimalU64(observer_id));
        common_detail::PutField(out, "retired_entity_count", MakeDecimalU64(retired_count));
        common_detail::PutField(out, "revision", MakeDecimalU64(snap.revision));
        common_detail::PutField(out, "world_time", MakeDecimalI64(snap.time));
        common_detail::PutField(out, "categories", Value{std::move(cat_arr)});
        common_detail::PutField(out, "relation_types", Value{std::move(rt_arr)});
        common_detail::PutField(out, "field_schema", Value{std::move(fdef_arr)});
        common_detail::PutField(out, "relations", Value{std::move(rel_arr)});
        if (is_actor_view) { r_arr.clear(); pparams_obj.clear(); }
        common_detail::PutField(out, "rules", Value{std::move(r_arr)});
        common_detail::PutField(out, "policy_params", common_detail::MakeObject(std::move(pparams_obj)));
        if (is_actor_view) { aa_arr.clear(); ev_arr.clear(); ck_arr.clear(); }
        common_detail::PutField(out, "active_actions", Value{std::move(aa_arr)});
        common_detail::PutField(out, "recent_events", Value{std::move(ev_arr)});
        common_detail::PutField(out, "checkpoints", Value{std::move(ck_arr)});
        if (!is_actor_view) common_detail::PutField(out, "runtime_metrics", common_detail::MakeObject(std::move(met_obj)));
        if (!is_actor_view && sess.workbench_release_ref) common_detail::PutField(out, "release_ref", sess.workbench_release_ref->ToValue());
        if (!is_actor_view && sess.workbench_world_ref) common_detail::PutField(out, "workbench_world_ref", sess.workbench_world_ref->ToValue());
        lock.unlock();
        return InspectionResponse(std::move(out), std::move(entities));
    }

    if (path == "/api/v1/worlds/diff") {
        const std::string left_key = QueryParam(query, "left");
        const std::string right_key = QueryParam(query, "right");
        std::lock_guard<std::mutex> lock(worlds_mutex_);
        const auto* lsess = FindWorldSessionByKey(worlds_, left_key);
        const auto* rsess = FindWorldSessionByKey(worlds_, right_key);
        if (!lsess || !rsess || !lsess->ActiveRuntime() || !rsess->ActiveRuntime()) {
            return ErrorResponse(404, "left or right world_key not found", "not_found");
        }
        if (!CanAccessHostedWorld(caller, *lsess, "draft:edit") || !CanAccessHostedWorld(caller, *rsess, "draft:edit"))
            return ErrorResponse(403, "Author access required for full snapshot comparison", "forbidden");
        const auto lsnap = lsess->ActiveRuntime()->Snapshot();
        const auto rsnap = rsess->ActiveRuntime()->Snapshot();
        const auto lev_cnt = lsess->ActiveRuntime()->GetEventsAfter(0).size();
        const auto rev_cnt = rsess->ActiveRuntime()->GetEventsAfter(0).size();

        auto is_active = [](const HostedWorldSession& s, const WorldSnapshot& sn, PersistentIdentity pid) {
            if (!sn.entities.contains(pid)) return false;
            const auto eit = s.entity_labels.find(pid);
            return eit == s.entity_labels.end() || !eit->second.retired;
        };

        Value::Array added_ent, removed_ent, field_diffs, relation_diffs;
        for (const auto& [pid, _] : lsnap.entities) {
            if (is_active(*lsess, lsnap, pid) && !is_active(*rsess, rsnap, pid)) {
                removed_ent.push_back(MakeDecimalU64(pid.value));
            }
        }
        for (const auto& [pid, rest] : rsnap.entities) {
            if (!is_active(*rsess, rsnap, pid)) continue;
            if (!is_active(*lsess, lsnap, pid)) {
                added_ent.push_back(MakeDecimalU64(pid.value));
                continue;
            }
            const auto lfit = lsnap.entities.find(pid);
            if (lfit == lsnap.entities.end()) continue;

            std::set<u32> fids;
            for (const auto& [fid, _] : lfit->second.fields) fids.insert(fid);
            for (const auto& [fid, _] : rest.fields) fids.insert(fid);
            for (const u32 fid : fids) {
                const auto lv = lfit->second.fields.find(fid);
                const auto rv = rest.fields.find(fid);
                const bool same = (lv != lfit->second.fields.end() && rv != rest.fields.end() &&
                                   lv->second == rv->second);
                if (!same) {
                    Value::Object df;
                    common_detail::PutField(df, "entity_id", MakeDecimalU64(pid.value));
                    const auto elab = rsess->entity_labels.find(pid);
                    common_detail::PutField(df, "entity_name", Value{elab != rsess->entity_labels.end() ? elab->second.name : ("#" + std::to_string(pid.value))});
                    common_detail::PutField(df, "field_id", MakeDecimalU64(fid));
                    const HostFieldSchemaSpec* fdef_ptr = nullptr;
                    if (const auto it = rsess->field_defs.find(fid); it != rsess->field_defs.end()) fdef_ptr = &it->second;
                    else if (const auto it2 = lsess->field_defs.find(fid); it2 != lsess->field_defs.end()) fdef_ptr = &it2->second;
                    const std::string fname = fdef_ptr ? fdef_ptr->name : ("field_" + std::to_string(fid));
                    const std::string flabel = (fdef_ptr && !fdef_ptr->label.empty()) ? fdef_ptr->label : fname;
                    common_detail::PutField(df, "field_name", Value{fname});
                    common_detail::PutField(df, "field_label", Value{flabel});
                    common_detail::PutField(
                        df, "left", lv != lfit->second.fields.end() ? sub_detail::PropToJson(lv->second) : Value{});
                    common_detail::PutField(
                        df, "right", rv != rest.fields.end() ? sub_detail::PropToJson(rv->second) : Value{});
                    field_diffs.push_back(common_detail::MakeObject(std::move(df)));
                }
            }
        }

        // Relation diffs between left and right
        const auto* lrels = lsnap.relations.IsPresent() ? lsnap.relations.Get() : nullptr;
        const auto* rrels = rsnap.relations.IsPresent() ? rsnap.relations.Get() : nullptr;
        std::set<RelationIdentity> rids;
        if (lrels) for (const auto& [rid, _] : lrels->facts) rids.insert(rid);
        if (rrels) for (const auto& [rid, _] : rrels->facts) rids.insert(rid);
        for (const auto& rid : rids) {
            const bool l_open = lrels && lrels->facts.contains(rid) && !lrels->facts.at(rid).closed.has_value() && !lrels->facts.at(rid).IsCancelled();
            const bool r_open = rrels && rrels->facts.contains(rid) && !rrels->facts.at(rid).closed.has_value() && !rrels->facts.at(rid).IsCancelled();
            if (l_open == r_open) continue;
            const auto& fact = r_open ? rrels->facts.at(rid) : lrels->facts.at(rid);
            u64 fe = 0, te = 0;
            for (const auto& ep : fact.spec.endpoints) {
                if (ep.role_id == 1) fe = ep.entity.value;
                if (ep.role_id == 2) te = ep.entity.value;
            }
            const auto rtit = rsess->relation_types.find(fact.spec.type.type_id);
            const std::string tname = (rtit != rsess->relation_types.end()) ? rtit->second.name : ("rel_" + std::to_string(fact.spec.type.type_id));
            Value::Object rd;
            common_detail::PutField(rd, "relation_id", MakeDecimalU64(rid.value));
            common_detail::PutField(rd, "change", Value{r_open ? "ADDED_IN_RIGHT" : "CLOSED_IN_RIGHT"});
            common_detail::PutField(rd, "type_name", Value{tname});
            common_detail::PutField(rd, "from_entity", MakeDecimalU64(fe));
            common_detail::PutField(rd, "to_entity", MakeDecimalU64(te));
            relation_diffs.push_back(common_detail::MakeObject(std::move(rd)));
        }

        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "left", Value{left_key});
        common_detail::PutField(out, "right", Value{right_key});
        common_detail::PutField(out, "left_revision", MakeDecimalU64(lsnap.revision));
        common_detail::PutField(out, "right_revision", MakeDecimalU64(rsnap.revision));
        common_detail::PutField(out, "left_time", MakeDecimalI64(lsnap.time));
        common_detail::PutField(out, "right_time", MakeDecimalI64(rsnap.time));
        common_detail::PutField(out, "left_event_count", MakeDecimalU64(lev_cnt));
        common_detail::PutField(out, "right_event_count", MakeDecimalU64(rev_cnt));
        common_detail::PutField(out, "added_entities", Value{std::move(added_ent)});
        common_detail::PutField(out, "removed_entities", Value{std::move(removed_ent)});
        common_detail::PutField(out, "field_diffs", Value{std::move(field_diffs)});
        common_detail::PutField(out, "relation_diffs", Value{std::move(relation_diffs)});
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/worlds/resource-balance") {
        const auto key = QueryParam(query, "world_key");
        u64 id = 0, fid = 0;
        if (!ParseRevisionU64(QueryParam(query, "entity_id"), id) || !ParseRevisionU64(QueryParam(query, "field_id"), fid) ||
            fid > (std::numeric_limits<u32>::max)()) return ErrorResponse(400, "Invalid resource or field");
        std::lock_guard lock(worlds_mutex_);
        auto* session = FindWorldSessionByKey(worlds_, key);
        if (!session || !session->ActiveRuntime()) return ErrorResponse(404, "World not found");
        if (!CanAccessHostedWorld(caller, *session, "draft:edit")) return ErrorResponse(403, "Resource diagnostics denied", "forbidden");
        const auto balance = session->resource_balances.Query({id}, static_cast<u32>(fid));
        if (!balance) return ErrorResponse(404, "Balance cache has no retained boundary");
        return JsonResponse(200, Value(Value::Object{{"revision", MakeDecimalU64(balance->revision)},
            {"available", MakeDecimalI64(balance->available)}, {"reserved", MakeDecimalI64(balance->reserved)}}));
    }
    return ErrorResponse(404, "unknown API endpoint: " + std::string(path), "not_found");
}

} // namespace worldloom::apps
