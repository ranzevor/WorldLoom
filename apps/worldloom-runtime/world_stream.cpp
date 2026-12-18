#include "runtime_support.hpp"
#include "blueprint_play.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <unordered_set>

namespace worldloom::apps {
using namespace runtime_detail;

namespace runtime_detail {
struct ParticipantStreamIndex {
    using Restricted=StreamPolicy::Visibility;
    const StreamPolicy* policy{};
    struct Container { u64 id; double x, y, z; };
    struct RelationAccess { u64 id; const kernel::RelationFact* holding; };
    std::array<core::u8, 256> fields{};
    std::unordered_map<u32, core::u8> other_fields;
    std::unordered_map<u64, Restricted> restricted;
    std::unordered_map<u64, std::vector<RelationAccess>> by_endpoint;
    std::vector<Container> containers;
    const std::unordered_map<u64, u64>* field_versions{};
    bool is_3d;

    static double Coordinate(const WorldSnapshot& snap, PersistentIdentity id, u32 fid) {
        const auto value = snap.ReadField(id, fid);
        if (value) {
            if (const auto* real = std::get_if<double>(&value->StorageValue())) return *real;
            if (const auto* integer = std::get_if<i64>(&value->StorageValue())) return static_cast<double>(*integer);
        }
        return 0.0;
    }

    ParticipantStreamIndex(const WorldSnapshot& snap, const RuntimeWorld& session, bool include_closed = true)
        : policy(session.play?&session.play->stream:nullptr),is_3d(session.projection && session.projection->Dimensions()==3) {
        if (session.stream_snapshot && &snap == &*session.stream_snapshot)
            field_versions = &session.stream_field_versions;
        for (const auto& [id, definition] : session.field_defs) {
            if (definition.visibility=="author_only" || (policy && policy->hidden_fields.contains(id))) continue;
            const auto flags=static_cast<core::u8>(1u | (definition.visibility=="affiliated"?2u:0u) |
                (policy && policy->personal_fields.contains(id)?4u:0u));
            if (id < fields.size()) fields[id] = flags;
            else other_fields.emplace(id, flags);
        }
        // An ownership relation grants visibility only from the designated role.
        // HTTP inspection can include history, while WLST sends active relations only.
        if (const auto* relations = snap.relations.Get()) {
            for (const auto& [rid, fact] : relations->facts) {
                if (!include_closed && RelationModel::Query(*relations,rid,snap.time).status!=RelationQueryStatus::ACTIVE) continue;
                const bool holds=policy && policy->ownership.contains(fact.spec.type);
                for (const auto& ep : fact.spec.endpoints) {
                    if (holds && ep.role_id != policy->owner_role) continue;
                    by_endpoint[ep.entity.value].push_back({rid.value, holds ? &fact : nullptr});
                }
            }
        }
        if (session.UsesRoleActions()) {
            for (const auto& [id,label]:session.entity_labels) if (label.retired)
                restricted.emplace(id.value,Restricted::Hidden);
            return;
        }
        if (!policy || !policy->visibility) return;
        const auto& schema=policy->schema;
        for (const auto& [id,ent]:snap.entities) {
            const auto scope=policy->visibility(ent);
            if (scope==Restricted::Proximity) {
                containers.push_back({id.value,Coordinate(snap,id,schema.field_cell_x)+policy->offset,
                    Coordinate(snap,id,schema.field_cell_y)+policy->offset,
                    is_3d?Coordinate(snap,id,schema.field_cell_z)+policy->offset:0.});
            } else if (scope!=Restricted::Public) restricted.emplace(id.value,scope);
        }
    }
};

class ParticipantStreamView final : public external::WorldStreamViewFilter {
public:
    ParticipantStreamView(const WorldSnapshot& snap,const ParticipantStreamIndex& index,PersistentIdentity observer,
                          const RuntimeWorld& session,const blueprint_play::Role* role)
        : index_(index), observer_(observer.value) {
        if (session.UsesRoleActions() && session.gameplay) {
            if (role && role->actor!=observer.value) role=nullptr;
            sight_.emplace(session,snap,role);
            if (role) owned_.insert(role->actor);
            if (const auto* relations=snap.relations.Get()) for (const auto& [id,fact]:relations->facts) {
                if (!RelationTerm::Open(fact,snap.time) || (fact.spec.begin>snap.time && !sight_->Scheduled())) continue;
                u64 from{},to{};
                bool visible=true;
                for (const auto& endpoint:fact.spec.endpoints) {
                    if (!sight_->Entity(endpoint.entity.value)) {visible=false;break;}
                    if (endpoint.role_id==1) from=endpoint.entity.value;
                    if (endpoint.role_id==2) to=endpoint.entity.value;
                }
                if (from && to && visible && sight_->Link(from,to,blueprint_play::RelationLabel(session,fact)))
                    relations_.insert(id.value);
            }
            return;
        }
        if (!observer.IsValid()) return;
        owned_.insert(observer.value);
        const auto collect = [&](u64 entity, bool container_only) {
            const auto found = index.by_endpoint.find(entity);
            if (found == index.by_endpoint.end()) return;
            for (const auto& [rid, holding] : found->second) {
                if (container_only && !holding) continue;
                relations_.insert(rid);
                if (holding && holding->spec.begin<=snap.time && RelationTerm::Open(*holding,snap.time))
                    for (const auto& ep : holding->spec.endpoints) if (ep.role_id == index.policy->dependent_role) owned_.insert(ep.entity.value);
            }
        };
        collect(observer.value, false);
        if (index.policy && !index.containers.empty()) {
            const auto& schema=index.policy->schema;
            const auto ox = index.Coordinate(snap, observer, schema.field_pos_x), oy = index.Coordinate(snap, observer, schema.field_pos_y);
            const auto oz = index.is_3d ? index.Coordinate(snap, observer, schema.field_pos_z) : 0.0;
            for (const auto& c : index.containers) {
                const double dx = c.x - ox, dy = c.y - oy, dz = c.z - oz;
                if (dx*dx + dy*dy + dz*dz <= index.policy->radius*index.policy->radius) collect(c.id, true);
            }
        }
    }

    bool EntityVisible(u64 entity) const noexcept override {
        if (sight_ && !sight_->Entity(entity)) return false;
        const auto it = index_.restricted.find(entity);
        return it == index_.restricted.end() ||
            (it->second == ParticipantStreamIndex::Restricted::Owned && owned_.contains(entity));
    }
    bool RelationVisible(u64 relation) const noexcept override { return relations_.contains(relation); }
    u64 VisibleFieldsVersion(u64 entity) const noexcept override {
        if (sight_ || !index_.field_versions) return 0;
        const auto it = index_.field_versions->find(entity);
        if (it == index_.field_versions->end()) return 0;
        return it->second | (owned_.contains(entity) ? 1u : 0u) | (entity == observer_ ? 2u : 0u);
    }
    bool FieldVisible(u64 entity, u32 field) const noexcept override {
        core::u8 flags = 0;
        if (field < index_.fields.size()) flags = index_.fields[field];
        else if (const auto it = index_.other_fields.find(field); it != index_.other_fields.end()) flags = it->second;
        return flags && ((flags & 2u) ? owned_.contains(entity) : !sight_ || sight_->Field(field)) &&
            (!(flags & 4u) || entity == observer_);
    }
private:
    const ParticipantStreamIndex& index_;
    u64 observer_;
    std::unordered_set<u64> owned_, relations_;
    std::optional<blueprint_play::Perception> sight_;
};

void RestrictParticipantSnapshot(WorldSnapshot& snap, const RuntimeWorld& session,PersistentIdentity observer,
                                 const blueprint_play::Role* role) {
    const ParticipantStreamIndex index(snap, session);
    const ParticipantStreamView view(snap,index,observer,session,role);
    if (auto* relations = snap.relations.Get())
        std::erase_if(relations->facts, [&](const auto& fact) { return !view.RelationVisible(fact.first.value); });
    std::erase_if(snap.entities, [&](const auto& entity) { return !view.EntityVisible(entity.first.value); });
    for (auto& [id, ent] : snap.entities)
        std::erase_if(ent.fields, [&](const auto& field) { return !view.FieldVisible(id.value, field.first); });
}

} // namespace runtime_detail

void PlayerRuntime::OnWsOpen(std::uint64_t conn_id, std::string_view query) {
    const std::string req_world = QueryParam(query, "world");
    const std::string req_proto = QueryParam(query, "protocol");
    if (!req_world.empty() || req_proto == "wlst") {
        WsWorldClientSession cli;
        cli.conn_id = conn_id;
        cli.is_binary_world_client = true;
        cli.world_key = req_world;

        const std::string tok = QueryParam(query, "token");
        cli.authenticated = !tok.empty() && ResolveSessionToken(tok, cli.principal);
        server_.SetClientRoom(conn_id, "pending:" + std::to_string(conn_id));
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        ws_clients_[conn_id] = std::move(cli);
        return;
    }

    server_.SetClientRoom(conn_id,"pending:"+std::to_string(conn_id));
}

void PlayerRuntime::OnWsMessage(std::uint64_t conn_id, std::string_view msg) {
    if (msg.find("\"ping\"") != std::string::npos) {
        (void)server_.SendToClient(conn_id, R"({"type":"pong"})");
    }
}

void PlayerRuntime::HandleClientHelloSubscribe(
    std::uint64_t conn_id,
    const external::WorldStreamClientHello& hello
) {
    WsWorldClientSession cli_copy;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        auto it = ws_clients_.find(conn_id);
        if (it == ws_clients_.end()) {
            WsWorldClientSession created;
            created.conn_id = conn_id;
            created.is_binary_world_client = true;
            it = ws_clients_.emplace(conn_id, std::move(created)).first;
        }
        if (!it->second.authenticated) {
            // Mandatory Bearer RBAC: reject unauthenticated binary world subscription
            return;
        }
        cli_copy = it->second;
        // Keep the previous subscription inactive until the new hello has
        // been accepted. Never carry queued inputs between subscriptions.
        it->second.subscribed = false;
        std::erase_if(pending_ws_commands_,[conn_id](const auto& cmd) { return cmd.conn_id == conn_id; });
    }

    std::string target_wkey = !hello.requested_world_id.empty()
        ? (hello.requested_world_id.find('@') != std::string::npos
            ? hello.requested_world_id
            : (hello.requested_world_id + "@" + (hello.requested_branch_id.empty() ? "main" : hello.requested_branch_id)))
        : cli_copy.world_key;

    std::vector<core::u8> hello_bytes;
    core::u64 actor_eid = 0;
    std::string resolved_wkey;
    std::string sub_id;
    std::string cur_id;
    std::int32_t rxz = std::clamp<std::int32_t>(static_cast<std::int32_t>(hello.view_radius_xz), 1, 10);
    std::int32_t ry = std::clamp<std::int32_t>(static_cast<std::int32_t>(hello.view_radius_y), 0, 4);
    std::string pname = hello.participant_name.empty()
        ? (cli_copy.principal.subject.empty() ? ("player-" + std::to_string(conn_id)) : cli_copy.principal.subject)
        : hello.participant_name;
    // Security: bind least-privilege 'player:<name>' credentials strictly to their own entity identity
    if (cli_copy.principal.subject.starts_with("player:")) {
        const std::string bound_name = cli_copy.principal.subject.substr(7u);
        if (!bound_name.empty()) pname = bound_name;
    }

    {
        std::lock_guard<std::mutex> wlock(worlds_mutex_);
        ClosePlayAgentsLocked(conn_id);
        auto* sess = FindRuntimeLocked(target_wkey);
        if (!sess && target_wkey.empty())
            VisitWorldsLocked([&](RuntimeWorld& first) { if (!sess) sess=&first; });
        if (!sess || !sess->ActiveRuntime() || !CanAccessHostedWorld(cli_copy.principal, *sess, "world:query")) return;
        const bool observing=cli_copy.principal.subject.starts_with("player:") &&
            IsObserverPackage(*sess,package_loader_);
        cli_copy.can_interact = !observing && CanAccessHostedWorld(cli_copy.principal, *sess, "world:interact");

        resolved_wkey = sess->world_key;
        auto* rt = sess->ActiveRuntime();
        WorldSnapshot snap;

        if (!sess->UsesRoleActions() && cli_copy.can_interact && sess->generic_shared && sess->generic_shared->join_rule) {
            SessionActionBoundary boundary(*sess);
            Value::Object jpayload;
            common_detail::PutField(jpayload, "op", Value{sess->generic_shared->join_operation});
            common_detail::PutField(jpayload, sess->generic_shared->participant_property, Value{pname});
            ActionRequest req;
            req.address = rt->GetAddress();
            req.actor = PersistentIdentity{sess->definition_session->WorldDefinition().authority};
            req.rule_id = sess->generic_shared->join_rule;
            req.request_id = sess->next_action_req_seq++;
            req.parameters = EncodePackageOpParams(SerializeCompactJson(common_detail::MakeObject(std::move(jpayload))));
            const auto rc = SubmitSessionAction(*sess, req);
            snap = boundary.After();
            if (rc.Succeeded()) {
                if (sess->projection) sess->projection->SyncFromSnapshot(snap);
                RecordSnapshotTransitionLocked(
                    *sess, boundary.before, snap, rc.action_id, req.rule_id, req.actor, {}, cli_copy.principal.subject, false);
                PersistSessionDeltaLocked(*sess, boundary.before, snap);
            }
            const auto found_pid = FindPlayerEntityByName(*sess,snap, pname);
            if (found_pid.IsValid()) actor_eid = found_pid.value;
        } else {
            snap = rt->Snapshot();
        }
        if (sess->UsesRoleActions() && cli_copy.principal.subject.starts_with("player:")) {
            actor_eid = blueprint_play::Observer(*sess,cli_copy.principal).value;
            std::lock_guard clients(ws_clients_mutex_);
            for (auto& [id,old] : ws_clients_) {
                if (id!=conn_id && old.subscribed && old.world_key==resolved_wkey && old.principal==cli_copy.principal) {
                    ClosePlayAgentsLocked(id);
                    old.can_interact=false;
                }
            }
        } else if (actor_eid == 0 && !snap.entities.empty()) {
            const auto found_pid = FindPlayerEntityByName(*sess,snap, pname);
            if (found_pid.IsValid()) actor_eid = found_pid.value;
        }

        const bool is_spatial = (sess->projection != nullptr && sess->projection->IsSpatial());
        const bool is_3d = (is_spatial && sess->projection->Dimensions() == 3);
        const auto psize = is_spatial ? sess->projection->PartitionSize() : std::array<std::int32_t, 3>{0, 0, 0};

        core::f32 obs_x = 0.0f, obs_y = 0.0f, obs_z = 0.0f;
        if (actor_eid != 0 && is_spatial && sess->kinematics.Get()) {
            if (const auto* prior = sess->kinematics.FindActor(actor_eid);
                prior && prior->conn_id && prior->conn_id != conn_id)
                ClosePlayAgentsLocked(prior->conn_id);
            sess->kinematics.Get()->AttachOrSyncActor(actor_eid, conn_id, is_3d, snap, NowMonotonicMs());
            if (const auto* st = sess->kinematics.FindActor(actor_eid)) {
                obs_x = st->pos.x;
                obs_y = st->pos.y;
                obs_z = st->pos.z;
            }
        }
        if (!is_3d) ry = std::min<std::int32_t>(ry, 2);
        else if (psize[1] >= 64) ry = 0; // Full-height 3D column partitions only populate cy == 0

        sess->aoi_stream.RegisterClient(conn_id, actor_eid, obs_x, obs_y, obs_z, rxz, ry);

        // Register durable subscription + cursor for 3-stage CLIENT_DELIVERY_ACK (0x85)
        sub_id = "sub-ws-" + std::to_string(conn_id);
        cur_id = "cur-ws-" + std::to_string(conn_id);
        if (sess->subsystems) {
            sensory::SubscriptionSpec sspec;
            sspec.subscription_id = sub_id;
            sspec.branch_id = sess->branch_id;
            sspec.app_binding_id = "wlst-" + std::to_string(conn_id);
            sspec.mode = sensory::DeliveryMode::DUAL_MODE;
            sspec.allow_out_of_order_ack = true;
            sess->subsystems->delivery.RegisterSubscription(sspec);
            sensory::CursorState cstate;
            cstate.cursor_id = cur_id;
            cstate.subscription_id = sub_id;
            cstate.branch_id = sess->branch_id;
            cstate.app_binding_id = sspec.app_binding_id;
            cstate.view_version = "v1";
            sess->subsystems->delivery.RegisterCursor(cstate);
        }

        external::WorldStreamServerHello sh;
        sh.is_3d = is_3d;
        sh.partition_sx = static_cast<core::u16>(std::max<std::int32_t>(0, psize[0]));
        sh.partition_sy = static_cast<core::u16>(std::max<std::int32_t>(0, psize[1]));
        sh.partition_sz = static_cast<core::u16>(std::max<std::int32_t>(0, psize[2]));
        sh.tick_hz = 60u;
        sh.participant_entity_id = actor_eid;
        sh.world_revision = snap.revision;
        sh.world_time = snap.time;
        sh.view_mode = static_cast<core::u8>(external::WorldStreamViewMode::PARTICIPANT_EPISTEMIC);
        sh.world_id = sess->world_id;
        sh.branch_id = sess->branch_id;
        (void)external::WorldStreamCodec::EncodeServerHello(sh, hello_bytes);

        // Force projection sync on next tick so initial frames include newly spawned actor
        sess->last_stream_synced_rev = 0;
    }

    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        auto it = ws_clients_.find(conn_id);
        if (it != ws_clients_.end()) {
            it->second.world_key = resolved_wkey;
            it->second.can_interact = cli_copy.can_interact;
            it->second.participant_name = pname;
            it->second.actor_entity_id = actor_eid;
            it->second.subscription_id = sub_id;
            it->second.cursor_id = cur_id;
            it->second.view_rxz = rxz;
            it->second.view_ry = ry;
            it->second.subscribed = !hello_bytes.empty() && server_.QueueBinaryToClient(conn_id, hello_bytes);
            it->second.needs_initial_sync = true;
        }
    }
    server_.SetClientRoom(conn_id, "world:" + resolved_wkey);
}

void PlayerRuntime::OnWsBinaryMessage(std::uint64_t conn_id, std::span<const core::u8> payload) {
    external::WorldStreamFrameType ftype{};
    if (external::WorldStreamCodec::PeekFrameType(payload, ftype) != ErrorCode::SUCCESS) {
        return;
    }
    if (ftype == external::WorldStreamFrameType::CLIENT_HELLO_SUBSCRIBE) {
        external::WorldStreamClientHello hello;
        if (external::WorldStreamCodec::DecodeClientHelloSubscribe(payload, hello) == ErrorCode::SUCCESS) {
            HandleClientHelloSubscribe(conn_id, hello);
        }
        return;
    }

    PendingWsCommand cmd;
    cmd.conn_id = conn_id;
    cmd.type = ftype;
    bool valid = false;
    switch (ftype) {
        case external::WorldStreamFrameType::CLIENT_INPUT_CMD:
            valid = (external::WorldStreamCodec::DecodeClientInputCmd(payload, cmd.input) == ErrorCode::SUCCESS);
            break;
        case external::WorldStreamFrameType::CLIENT_SPATIAL_ACTION:
            valid = (external::WorldStreamCodec::DecodeClientSpatialAction(payload, cmd.spatial) == ErrorCode::SUCCESS);
            break;
        case external::WorldStreamFrameType::CLIENT_CONTAINER_ACTION:
            valid = (external::WorldStreamCodec::DecodeClientContainerAction(payload, cmd.container) == ErrorCode::SUCCESS);
            break;
        case external::WorldStreamFrameType::CLIENT_DELIVERY_ACK:
            valid = (external::WorldStreamCodec::DecodeClientDeliveryAck(payload, cmd.ack) == ErrorCode::SUCCESS);
            break;
        default:
            return;
    }
    if (!valid) return;

    std::lock_guard<std::mutex> lk(ws_clients_mutex_);
    const auto it = ws_clients_.find(conn_id);
    if (it == ws_clients_.end() || !it->second.authenticated || !it->second.subscribed) return;
    if (pending_ws_commands_.size() < 4096u) {
        pending_ws_commands_.push_back(std::move(cmd));
    }
}

void PlayerRuntime::OnWsClose(std::uint64_t conn_id) {
    WsWorldClientSession closed;
    bool was_world_client = false;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        auto it = ws_clients_.find(conn_id);
        if (it != ws_clients_.end()) {
            closed = std::move(it->second);
            was_world_client = closed.is_binary_world_client;
            ws_clients_.erase(it);
        }
    }
    if (!was_world_client || closed.world_key.empty()) return;

    // Causal Sync Boundary #3 (Disconnect): flush actor pose into WorldRuntime + WAL1 before detaching
    std::lock_guard<std::mutex> wlock(worlds_mutex_);
    ClosePlayAgentsLocked(conn_id);
    auto* sess = FindRuntimeLocked(closed.world_key);
    if (!sess) return;
    if (auto* rt = sess->ActiveRuntime(); rt && closed.actor_entity_id != 0) {
        // Multi-tab safety: only flush & detach actor if this closing connection still owns the actor
        if (const auto* st = sess->kinematics.FindActor(closed.actor_entity_id); st && st->conn_id == conn_id) {
            if (sess->kinematics.FlushActorPoseToRuntime(closed.actor_entity_id, *rt, NowMonotonicMs())) {
                PersistSessionBoundaryLocked(*sess);
            }
            sess->kinematics.DetachActor(closed.actor_entity_id);
        }
    }
    sess->aoi_stream.RemoveClient(conn_id);
    if (sess->subsystems && !closed.subscription_id.empty()) {
        (void)sess->subsystems->delivery.CloseSubscription(closed.subscription_id);
    }
}

void PlayerRuntime::ExecuteStage5Broadcast(core::u64 tick_num) {
    struct PoseFrames {
        external::WorldStreamPoseSnapshot snapshot;
        std::map<u64, std::vector<core::u8>> encoded;
    };
    // Map nodes keep the encoded views alive through per-connection queueing.
    std::map<std::string, PoseFrames> poses_by_world;
    struct OutboundFrame {
        std::uint64_t conn_id{0};
        std::vector<core::u8> bytes{};
        const std::vector<core::u8>* shared_pose{};
    };
    std::vector<OutboundFrame> outbound;

    std::vector<WsWorldClientSession> active_clients;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        active_clients.reserve(ws_clients_.size());
        for (auto& [_, c] : ws_clients_) {
            if (c.is_binary_world_client && c.subscribed && !c.world_key.empty()) {
                active_clients.push_back(c);
                c.needs_initial_sync = false;
                c.pending_events.clear();
            }
        }
    }
    if (active_clients.empty()) return;

    outbound.reserve(active_clients.size() * 2);
    std::rotate(active_clients.begin(), active_clients.begin() + (tick_num / 3) % active_clients.size(), active_clients.end());
    {
        std::lock_guard<std::mutex> wlock(worlds_mutex_);
        std::map<std::string, kernel::WorldSnapshot> snap_by_world;
        std::map<std::string, ParticipantStreamIndex> visibility_by_world;

        std::chrono::steady_clock::duration generation_budget = std::chrono::milliseconds(4);
        for (const auto& cli : active_clients) {
            auto* sess = FindRuntimeLocked(cli.world_key);
            if (!sess || !sess->ActiveRuntime()) continue;
            if (!CanAccessHostedWorld(cli.principal, *sess, "world:query")) continue;
            const auto cur_rev = sess->ActiveRuntime()->GetRevision();

            // 1. Encode each exact pose visibility set once for this world and tick.
            if (sess->kinematics.ActiveActorCount() > 0) {
                auto [it, inserted] = poses_by_world.try_emplace(cli.world_key);
                auto& batch = it->second;
                if (inserted) batch.snapshot = sess->kinematics.Get()->BuildPoseSnapshot(tick_num, cur_rev);
                const auto& all = batch.snapshot.poses;
                const auto hidden = [&](const auto& pose) {
                    return !sess->aoi_stream.IsEntityVisible(cli.conn_id, pose.entity_id);
                };
                if (all.size() <= 64) {
                    u64 excluded = 0;
                    for (std::size_t i = 0; i < all.size(); ++i)
                        if (hidden(all[i])) excluded |= u64{1} << i;
                    auto [frame, fresh] = batch.encoded.try_emplace(excluded);
                    if (fresh) {
                        external::WorldStreamPoseSnapshot subset{batch.snapshot.server_tick, batch.snapshot.world_revision, {}};
                        if (excluded) {
                            subset.poses.reserve(all.size());
                            for (std::size_t i = 0; i < all.size(); ++i)
                                if (!(excluded & (u64{1} << i))) subset.poses.push_back(all[i]);
                        }
                        if (external::WorldStreamCodec::EncodeServerPoseSnapshot(
                                excluded ? subset : batch.snapshot, frame->second) != ErrorCode::SUCCESS)
                            frame->second.clear();
                    }
                    if (!frame->second.empty()) outbound.push_back({cli.conn_id, {}, &frame->second});
                } else {
                    auto poses = batch.snapshot;
                    std::erase_if(poses.poses, hidden);
                    std::vector<core::u8> bytes;
                    if (external::WorldStreamCodec::EncodeServerPoseSnapshot(poses, bytes) == ErrorCode::SUCCESS)
                        outbound.push_back({cli.conn_id, std::move(bytes)});
                }
            }

            // 2. Emit AOI partitions (0x02/0x04) + entity/relation deltas (0x05) at 20 Hz (or immediately on initial sync)
            if (cli.needs_initial_sync || tick_num % 3ULL == cli.conn_id % 3ULL) {
                const kernel::WorldSnapshot* current = nullptr;
                if (sess->stream_snapshot && sess->stream_snapshot->revision == cur_rev &&
                    sess->last_stream_synced_rev == cur_rev) {
                    current = &*sess->stream_snapshot;
                } else {
                    auto [it, inserted] = snap_by_world.try_emplace(cli.world_key);
                    if (inserted) {
                        const bool generic_projection = sess->generic_shared && sess->projection &&
                            sess->generic_shared->projection.get() == sess->projection.get();
                        it->second = generic_projection ? sess->ActiveRuntime()->FilteredSnapshot(sess->SnapshotFilter()) :
                            sess->ActiveRuntime()->Snapshot();
                    }
                    current = &it->second;
                }
                const auto& snap = *current;
                std::optional<ParticipantStreamView> view;
                if (!HasFullView(cli.principal, *sess)) {
                    const auto it = visibility_by_world.try_emplace(cli.world_key, snap, *sess, false).first;
                    const auto observer = !sess->UsesRoleActions() ? PersistentIdentity{cli.actor_entity_id} :
                        blueprint_play::Observer(*sess,cli.principal);
                    view.emplace(snap,it->second,observer,*sess,blueprint_play::ObserverRole(*sess,cli.principal));
                }
                const auto* filter = view ? &*view : nullptr;
                const auto aoi_cfg=sess->play?sess->play->stream.schema:external::WorldAoiSchemaConfig{};
                std::vector<std::vector<core::u8>> frames;
                if (sess->projection) {
                    std::pair<u64, u64> versions{};
                    if (sess->generic_shared && sess->generic_shared->projection &&
                        sess->generic_shared->projection.get() == sess->projection.get())
                        versions = sess->generic_shared->projection->PartitionChangeVersions();
                    frames = sess->aoi_stream.BuildTickFramesForProjection(
                        cli.conn_id, snap, sess->csr_graph, *sess->projection, aoi_cfg, &generation_budget, filter, versions);
                } else {
                    package::NonSpatialDefaultProjectionAdapter non_spatial(sess->title);
                    frames = sess->aoi_stream.BuildTickFramesForProjection(
                        cli.conn_id, snap, sess->csr_graph, non_spatial, aoi_cfg, nullptr, filter);
                }
                for (auto& f : frames) {
                    outbound.push_back({cli.conn_id, std::move(f)});
                }
            }

            // 3. Emit attenuated WORLD_EVENT_BATCH (0x06) if Stage 1 produced cues for this client
            if (!cli.pending_events.empty()) {
                std::vector<core::u8> ebytes;
                if (external::WorldStreamCodec::EncodeWorldEventBatch(cli.pending_events, ebytes) == ErrorCode::SUCCESS) {
                    outbound.push_back({cli.conn_id, std::move(ebytes)});
                }
            }
        }
    }

    // Each connection drains its frames in order outside the simulation thread.
    for (const auto& item : outbound) {
        (void)server_.QueueBinaryToClient(item.conn_id, item.shared_pose ? *item.shared_pose : item.bytes);
    }
}


} // namespace worldloom::apps
