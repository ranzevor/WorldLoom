#include <worldloom/sensory/subscription_delivery_service.hpp>

#include <algorithm>
#include <utility>
#include <limits>
#include <stdexcept>

namespace worldloom::sensory {

void SubscriptionDeliveryService::BindWorldRuntime(
    const kernel::WorldRuntime* runtime,
    kernel::PersistentIdentity tracked_entity,
    core::u32 tracked_field_id,
    bool preserve_synced_revision
) {
    bound_runtime_ = runtime;
    tracked_entity_ = tracked_entity;
    tracked_field_id_ = tracked_field_id;
    if (bound_runtime_ != nullptr) {
        const auto snap = bound_runtime_->Snapshot();
        current_state_ = ReadRuntimeScalar(snap, tracked_entity_, tracked_field_id_).value_or(0);
        current_revision_ = snap.revision;
        if (preserve_synced_revision) {
            if (last_synced_runtime_rev_ > snap.revision) {
                // Runtime rolled back (e.g., checkpoint restore): clamp watermark to restored revision
                last_synced_runtime_rev_ = snap.revision;
            }
        } else {
            last_synced_runtime_rev_ = 0;
        }
    } else if (!preserve_synced_revision) {
        last_synced_runtime_rev_ = 0;
    }
}

std::size_t SubscriptionDeliveryService::SyncFromWorldRuntime(std::optional<kernel::Revision> through) {
    if (bound_runtime_ == nullptr) return 0;
    const auto events = bound_runtime_->GetEventsAfter(last_synced_runtime_rev_);
    if (events.empty()) return 0;
    const auto scalar=tracked_entity_.IsValid() && tracked_field_id_ ?
        ReadRuntimeScalar(bound_runtime_->Snapshot(),tracked_entity_,tracked_field_id_) : std::optional<core::i64>{};
    std::size_t ingested = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& wev = events[i];
        if (through && wev.revision>*through) break;
        DeliveryEventRecord rec;
        rec.delivery_id = "wrev-" + std::to_string(wev.revision) + "-" + std::to_string(wev.event_id);
        rec.position = next_position_;
        rec.action_id = "act-" + std::to_string(wev.action_id);
        rec.projection_revision = wev.revision;
        rec.state_after=i+1==events.size() && scalar ? *scalar : current_state_;
        if (!((current_state_>0 && rec.state_after<(std::numeric_limits<core::i64>::min)()+current_state_) ||
              (current_state_<0 && rec.state_after>(std::numeric_limits<core::i64>::max)()+current_state_)))
            rec.delta=rec.state_after-current_state_;
        rec.epistemic_knowledge="UNKNOWN";
        rec.visible_summary = "world_event_rev_" + std::to_string(wev.revision) +
            "_kind_" + std::to_string(static_cast<unsigned>(wev.kind)) +
            "_rule_" + std::to_string(wev.rule_id) +
            "_muts_" + std::to_string(wev.mutation_count);
        if (wev.entity_identity.IsValid()) {
            rec.visible_summary += "_entity_" + std::to_string(wev.entity_identity.value);
        }
        AppendAdoptedEvent(std::move(rec));
        current_revision_ = wev.revision;
        last_synced_runtime_rev_ = wev.revision;
        ++ingested;
    }
    return ingested;
}

bool SubscriptionDeliveryService::ExportCheckpointWlc1(std::vector<core::u8>* out) const {
    if (out == nullptr) return false;
    const auto* rt = GetWorldRuntime();
    if (rt == nullptr) return false;
    return kernel::WorldCheckpointCodec::Encode(rt->ExportCheckpoint(), out) == core::ErrorCode::SUCCESS;
}

void SubscriptionDeliveryService::SetInitialState(std::int64_t value, std::uint64_t revision) {
    current_state_ = value;
    current_revision_ = revision;

}

void SubscriptionDeliveryService::AppendAdoptedEvent(DeliveryEventRecord ev) {
    if (ev.position == 0) ev.position = next_position_++;
    else next_position_ = (std::max)(next_position_, ev.position + 1);
    if (bound_runtime_) {
        current_state_=ev.state_after;
        current_revision_=ev.projection_revision;
        last_synced_runtime_rev_=(std::max)(last_synced_runtime_rev_,ev.projection_revision);
    } else {
        if ((ev.delta>0 && current_state_>(std::numeric_limits<core::i64>::max)()-ev.delta) ||
            (ev.delta<0 && current_state_<(std::numeric_limits<core::i64>::min)()-ev.delta))
            throw std::overflow_error("Delivery value is outside the exact range");
        current_state_+=ev.delta;
        ++current_revision_;
        ev.state_after=current_state_;
    }
    if (ev.delivery_id.empty()) {
        ev.delivery_id = "del-" + std::to_string(ev.position);
    }
    adopted_events_[ev.position] = ev;
    if (bound_runtime_ && adopted_events_.size()>4096) {
        const auto min_position=adopted_events_.begin()->first;
        online_min_position_=min_position+1;
        adopted_events_.erase(adopted_events_.begin());
    }
    if (online_min_position_ == 0) {
        online_min_position_ = adopted_events_.begin()->first;
    }
    for (auto& [sub_id, q] : pending_queues_) {
        const auto sit = subscriptions_.find(sub_id);
        if (sit == subscriptions_.end()) continue;
        const auto& sub = sit->second;
        if (!paused_subscriptions_.contains(sub_id)) continue;
        q.push_back(ev);
        if (q.size() > sub.queue_budget) {
            if (sub.archive_spillover_enabled) {
                const auto spilled = q.front();
                q.erase(q.begin());
                archived_events_[spilled.position] = spilled;
            } else {
                q.erase(q.begin());
            }
        }
    }
}

void SubscriptionDeliveryService::RegisterSubscription(SubscriptionSpec spec) {
    subscriptions_[spec.subscription_id] = std::move(spec);
}

bool SubscriptionDeliveryService::CloseSubscription(const std::string& subscription_id) {
    const bool erased = subscriptions_.erase(subscription_id) > 0;
    paused_subscriptions_.erase(subscription_id);
    pending_queues_.erase(subscription_id);
    std::erase_if(cursors_,[&](const auto& pair){return pair.second.subscription_id==subscription_id;});
    return erased;
}

std::vector<SubscriptionSpec> SubscriptionDeliveryService::ListSubscriptions() const {
    std::vector<SubscriptionSpec> out;
    out.reserve(subscriptions_.size());
    for (const auto& [_, spec] : subscriptions_) out.push_back(spec);
    return out;
}

std::optional<CursorState> SubscriptionDeliveryService::InspectCursor(const std::string& cursor_id) const {
    const auto it = cursors_.find(cursor_id);
    if (it == cursors_.end()) return std::nullopt;
    return it->second;
}

void SubscriptionDeliveryService::SetHiddenAuthorPermission(const std::string& subscription_id, bool allowed) {
    auto it = subscriptions_.find(subscription_id);
    if (it == subscriptions_.end()) return;
    it->second.can_read_hidden_author_reason = allowed;
}

void SubscriptionDeliveryService::SetQueryTriggerScope(const std::string& subscription_id, std::set<std::string> scope) {
    subscriptions_.at(subscription_id).query_trigger_scope = std::move(scope);
}

void SubscriptionDeliveryService::PauseSubscriptionDelivery(const std::string& subscription_id) {
    if (!subscriptions_.contains(subscription_id)) return;
    paused_subscriptions_.insert(subscription_id);
    (void)pending_queues_[subscription_id];
}

void SubscriptionDeliveryService::ResumeSubscriptionDelivery(const std::string& subscription_id) {
    paused_subscriptions_.erase(subscription_id);
    pending_queues_.erase(subscription_id);
}

bool SubscriptionDeliveryService::IsSubscriptionPaused(const std::string& subscription_id) const noexcept {
    return paused_subscriptions_.contains(subscription_id);
}

void SubscriptionDeliveryService::CompactOnlineWindow(std::uint64_t min_online_pos, bool retain_in_archive) {
    std::vector<std::uint64_t> to_erase;
    for (const auto& [pos, ev] : adopted_events_) {
        if (pos < min_online_pos) {
            if (retain_in_archive) {
                auto copy = ev;
                copy.archived = true;
                archived_events_[pos] = std::move(copy);
            } else {
                archived_events_.erase(pos);
            }
            to_erase.push_back(pos);
        }
    }
    for (std::uint64_t pos : to_erase) {
        adopted_events_.erase(pos);
    }
    if (!retain_in_archive) {
        std::erase_if(archived_events_, [min_online_pos](const auto& kv) {
            return kv.first < min_online_pos;
        });
    }
    online_min_position_ = min_online_pos;
}

DeliveryPollResult SubscriptionDeliveryService::PollDelivery(
    const std::string& subscription_id,
    std::uint64_t from_position,
    std::optional<std::string> request_query_trigger_target,
    const std::string& business_key,std::size_t page_size
) {
    DeliveryPollResult res;
    auto s_it = subscriptions_.find(subscription_id);
    if (s_it == subscriptions_.end()) {
        res.ok = false;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "deliver",
            "Unknown subscription id");
        return res;
    }
    const auto& sub = s_it->second;
    res.mode = sub.mode;

    if (request_query_trigger_target.has_value()) {
        if (!sub.query_trigger_scope.contains(*request_query_trigger_target)) {
            res.ok = false;
            res.query_trigger_denied = true;
            res.missing_permission = "query_trigger:" + *request_query_trigger_target;
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED,
                "accept",
                "Subscription query-trigger scope is empty or lacks target permission");
            return res;
        }
        if (!business_key.empty() && trigger_results_.contains(subscription_id + "|" + business_key)) {
            return trigger_results_.at(subscription_id + "|" + business_key);
        }
    }

    std::uint64_t latest_pos = adopted_events_.empty()
        ? (online_min_position_ > 0 ? online_min_position_ - 1 : 0)
        : adopted_events_.rbegin()->first;

    const bool limited=page_size && sub.mode!=DeliveryMode::STATE_SNAPSHOT_COALESCING &&
        from_position && latest_pos>=from_position && latest_pos-from_position>=page_size;
    if (limited) latest_pos=from_position+page_size-1;
    if (from_position > 0 && from_position < online_min_position_ && latest_pos >= from_position) {
        const std::uint64_t gap_end=(std::min)(latest_pos,online_min_position_-1);
        bool archive_complete = true;
        std::vector<DeliveryEventRecord> archived_slice;
        for (std::uint64_t p = from_position; p <= gap_end; ++p) {
            auto a_it = archived_events_.find(p);
            if (a_it == archived_events_.end()) {
                archive_complete = false;
                break;
            }
            archived_slice.push_back(FilterEventForSubscription(a_it->second, sub));
        }
        res.archive_handle = "archive://" + subscription_id + "/" +
            std::to_string(from_position) + "-" + std::to_string(gap_end);
        res.archive_available = archive_complete;

        if (!archive_complete) {
            res.has_event_gap = true;
            res.missing_interval = std::make_pair(from_position, gap_end);
            res.undelivered_event_intervals.push_back(*res.missing_interval);
            if (sub.mode == DeliveryMode::STATE_SNAPSHOT_COALESCING) {
                res.ok = true;
                if (!bound_runtime_ || (tracked_entity_.IsValid() && tracked_field_id_)) res.state_value=current_state_;
                res.state_revision = current_revision_;
                res.baseline_position = latest_pos;
                res.aligned_position = latest_pos;
                res.coverage_start = latest_pos;
                res.coverage_end = latest_pos;
                return res;
            }
            if (sub.mode == DeliveryMode::DUAL_MODE) {
                res.ok = false;
                if (!bound_runtime_ || (tracked_entity_.IsValid() && tracked_field_id_)) res.state_value=current_state_;
                res.state_revision = current_revision_;
                res.baseline_position = latest_pos;
                res.aligned_position = latest_pos;
                res.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                    "deliver",
                    "Archive gap prevents complete event stream backfill");
                return res;
            }
            res.ok = false;
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "deliver",
                "Requested event range pruned and archive unavailable");
            return res;
        }
        for (auto& ev : archived_slice) {
            res.events.push_back(std::move(ev));
        }
    }

    const std::uint64_t online_start = std::max(from_position, online_min_position_);
    std::vector<DeliveryEventRecord> online_slice;
    for (auto it=adopted_events_.lower_bound(online_start);it!=adopted_events_.end() && it->first<=latest_pos;++it) {
        online_slice.push_back(FilterEventForSubscription(it->second, sub));
    }

    if (sub.mode == DeliveryMode::EVENT_STREAM) {
        for (auto& ev : online_slice) res.events.push_back(std::move(ev));
        res.coverage_start = from_position;
        res.coverage_end = latest_pos;
        res.aligned_position = latest_pos;
    } else if (sub.mode == DeliveryMode::STATE_SNAPSHOT_COALESCING) {
        if (sub.coalescing_allowed) {
            if (!bound_runtime_ || (tracked_entity_.IsValid() && tracked_field_id_)) res.state_value=current_state_;
            res.state_revision = current_revision_;
            res.baseline_position = (from_position > 0) ? (from_position - 1) : 0;
            res.aligned_position = latest_pos;
            res.coverage_start = res.baseline_position;
            res.coverage_end = latest_pos;
            if (latest_pos >= from_position) {
                res.undelivered_event_intervals.emplace_back(from_position, latest_pos);
            }
        } else {
            for (auto& ev : online_slice) res.events.push_back(std::move(ev));
            if (!bound_runtime_ || (tracked_entity_.IsValid() && tracked_field_id_)) res.state_value=current_state_;
            res.state_revision = current_revision_;
            res.aligned_position = latest_pos;
            res.coverage_start = from_position;
            res.coverage_end = latest_pos;
        }
    } else {
        for (auto& ev : online_slice) res.events.push_back(std::move(ev));
        if (!bound_runtime_ || (tracked_entity_.IsValid() && tracked_field_id_)) res.state_value=current_state_;
        res.state_revision = current_revision_;
        res.aligned_position = latest_pos;
        res.coverage_start = from_position;
        res.coverage_end = latest_pos;
    }

    if (request_query_trigger_target.has_value() && !business_key.empty()) {
        trigger_results_[subscription_id + "|" + business_key] = res;
    }
    return res;
}

SnapshotContinuationResult SubscriptionDeliveryService::PrepareSnapshotAndContinue(
    std::uint64_t snapshot_rev,
    std::int64_t snapshot_value,
    std::uint64_t snapshot_position,
    bool prep_history_retained,
    std::uint64_t latest_position_after_prep
) const {
    SnapshotContinuationResult res;
    res.snapshot_revision = snapshot_rev;
    res.snapshot_state = snapshot_value;
    res.history_retained = prep_history_retained;
    res.next_position = snapshot_position + 1;
    if (!prep_history_retained && latest_position_after_prep >= res.next_position) {
        res.ok = false;
        res.missing_interval = std::make_pair(res.next_position, latest_position_after_prep);
        res.recovery_contract = "reprepare_baseline_or_fetch_archive";
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "prepare",
            "Intermediate event history not retained during snapshot preparation");
        return res;
    }
    res.ok = true;
    return res;
}

CursorState SubscriptionDeliveryService::RecordDelivery(const std::string& cursor_id,std::uint64_t position,
        std::uint64_t revision,bool snapshot,std::string state_cursor,std::uint64_t state_head) {
    auto& state=cursors_.at(cursor_id);
    if (position>=next_position_) return state;
    state.delivered_through=(std::max)(state.delivered_through,position);
    state.delivered_revision=(std::max)(state.delivered_revision,revision);
    if (snapshot) state.snapshot_position=position;
    state.state_cursor=std::move(state_cursor);
    state.state_head=state_head;
    return state;
}

std::optional<CursorState> SubscriptionDeliveryService::RecordPlayback(const std::string& cursor_id,
        std::uint64_t position,std::uint8_t channel,std::uint64_t segment,bool complete,bool restart,
        std::uint64_t network_seq,std::uint64_t revision) {
    const auto it=cursors_.find(cursor_id);
    if (it==cursors_.end() || !position || position>it->second.delivered_through ||
        revision>it->second.delivered_revision) return {};
    auto& cursor=it->second;
    const auto previous=cursor.playback.find(channel);
    if (previous!=cursor.playback.end() && !restart) {
        const auto& prior=previous->second;
        if (prior.position>position || (prior.position==position && (prior.confirmed_segment>segment ||
            (prior.complete && !complete))) || (prior.position<position && !prior.complete)) return {};
    }
    cursor.playback.insert_or_assign(channel,PlaybackCheckpoint{position,segment,complete});
    cursor.last_network_seq=(std::max)(cursor.last_network_seq,network_seq);
    cursor.last_state_revision=(std::max)(cursor.last_state_revision,revision);
    if (complete) return AckSubscriptionStage(cursor_id,AckStage::PLAYBACK,position,channel,network_seq,revision);
    return cursor;
}

std::optional<DeliveryEventRecord> SubscriptionDeliveryService::FindEvent(std::uint64_t position) const {
    if (const auto it=adopted_events_.find(position);it!=adopted_events_.end()) return it->second;
    if (const auto it=archived_events_.find(position);it!=archived_events_.end()) return it->second;
    return {};
}

DeliveryEventRecord SubscriptionDeliveryService::EmitEpistemicRevealRevision(
    const DeliveryEventRecord& prior_unknown,
    const std::string& visible_known_summary,
    const std::string& hidden_reason
) {
    DeliveryEventRecord next = prior_unknown;
    next.position = next_position_++;
    next.delivery_id = "del-" + std::to_string(next.position);
    next.prior_projection_revision=prior_unknown.projection_revision;
    next.prior_position=prior_unknown.position;
    next.projection_revision=bound_runtime_ ? bound_runtime_->GetRevision() : prior_unknown.projection_revision+1;
    next.delta=0;
    next.state_after=current_state_;
    next.archived=false;
    next.epistemic_knowledge = "KNOWN";
    next.visible_summary = visible_known_summary;
    next.hidden_author_reason = hidden_reason;
    AppendAdoptedEvent(next);
    return next;
}

std::optional<DeliveryEventRecord> SubscriptionDeliveryService::Reveal(std::uint64_t position,
        const std::string& text,const std::string& author) {
    const auto source=FindEvent(position);
    if (!source || source->epistemic_knowledge!="UNKNOWN" || text.empty() || author.empty()) return {};
    for (const auto& [_,event]:adopted_events_) if (event.prior_position==position) return {};
    return EmitEpistemicRevealRevision(*source,text,author);
}

std::size_t SubscriptionDeliveryService::PendingQueueSize(const std::string& subscription_id) const {
    auto it = pending_queues_.find(subscription_id);
    return it == pending_queues_.end() ? 0 : it->second.size();
}

bool SubscriptionDeliveryService::HasArchivedPosition(std::uint64_t pos) const {
    return archived_events_.contains(pos);
}

void SubscriptionDeliveryService::RegisterCursor(CursorState cur) {
    cursors_[cur.cursor_id] = std::move(cur);
}

bool SubscriptionDeliveryService::ValidateOrMigrateCursor(
    const std::string& cursor_id,
    const std::string& branch_id,
    const std::string& app_binding_id,
    const std::string& view_version,
    bool explicit_migration_authorized,
    CursorState& out_cursor,
    core::CommonServiceError* err_out
) {
    auto it = cursors_.find(cursor_id);
    if (it == cursors_.end()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "accept",
                "Unknown cursor id");
        }
        return false;
    }
    auto& cur = it->second;
    const bool same_ctx = (cur.branch_id == branch_id &&
                           cur.app_binding_id == app_binding_id &&
                           cur.view_version == view_version);
    if (!same_ctx) {
        if (!explicit_migration_authorized) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                    "accept",
                    "Cursor bound to different branch, application binding, or view version");
            }
            return false;
        }
        cur.branch_id = branch_id;
        cur.app_binding_id = app_binding_id;
        cur.view_version = view_version;
    }
    out_cursor = cur;
    return true;
}

CursorState SubscriptionDeliveryService::AckSubscriptionPosition(
    const std::string& cursor_id,
    std::uint64_t ack_pos,
    std::uint64_t network_seq,
    std::uint64_t state_revision
) {
    auto& cur = cursors_.at(cursor_id);
    const auto& sub = subscriptions_.at(cur.subscription_id);
    cur.last_network_seq=(std::max)(cur.last_network_seq,network_seq);
    cur.last_state_revision=(std::max)(cur.last_state_revision,state_revision);
    if (!sub.allow_out_of_order_ack) {
        if (ack_pos==cur.continuous_ack_pos+1) {
            cur.continuous_ack_pos=ack_pos;
            cur.applied_acked_pos=(std::max)(cur.applied_acked_pos,ack_pos);
            cur.transport_acked_pos=(std::max)(cur.transport_acked_pos,ack_pos);
        }
        return cur;
    }
    if (ack_pos > cur.continuous_ack_pos) {
        cur.out_of_order_acked.insert(ack_pos);
        while (cur.out_of_order_acked.contains(cur.continuous_ack_pos + 1)) {
            ++cur.continuous_ack_pos;
            cur.out_of_order_acked.erase(cur.continuous_ack_pos);
        }
        cur.holes.clear();
        if (!cur.out_of_order_acked.empty()) {
            const std::uint64_t max_acked = *cur.out_of_order_acked.rbegin();
            for (std::uint64_t p = cur.continuous_ack_pos + 1; p < max_acked; ++p) {
                if (!cur.out_of_order_acked.contains(p)) cur.holes.push_back(p);
            }
        }
    }
    if (cur.continuous_ack_pos > cur.applied_acked_pos) cur.applied_acked_pos = cur.continuous_ack_pos;
    if (cur.continuous_ack_pos > cur.transport_acked_pos) cur.transport_acked_pos = cur.continuous_ack_pos;
    return cur;
}

CursorState SubscriptionDeliveryService::AckSubscriptionCumulative(
    const std::string& cursor_id,
    std::uint64_t ack_pos,
    std::uint64_t network_seq,
    std::uint64_t state_revision
) {
    auto& cur = cursors_.at(cursor_id);
    cur.last_network_seq=(std::max)(cur.last_network_seq,network_seq);
    cur.last_state_revision=(std::max)(cur.last_state_revision,state_revision);
    if (ack_pos > cur.continuous_ack_pos) {
        cur.continuous_ack_pos = ack_pos;
        std::erase_if(cur.out_of_order_acked, [ack_pos](std::uint64_t p) { return p <= ack_pos; });
        while (cur.out_of_order_acked.contains(cur.continuous_ack_pos + 1)) {
            ++cur.continuous_ack_pos;
            cur.out_of_order_acked.erase(cur.continuous_ack_pos);
        }
        cur.holes.clear();
        if (!cur.out_of_order_acked.empty()) {
            const std::uint64_t max_acked = *cur.out_of_order_acked.rbegin();
            for (std::uint64_t p = cur.continuous_ack_pos + 1; p < max_acked; ++p) {
                if (!cur.out_of_order_acked.contains(p)) cur.holes.push_back(p);
            }
        }
    }
    if (cur.continuous_ack_pos > cur.applied_acked_pos) cur.applied_acked_pos = cur.continuous_ack_pos;
    if (cur.continuous_ack_pos > cur.transport_acked_pos) cur.transport_acked_pos = cur.continuous_ack_pos;
    return cur;
}

CursorState SubscriptionDeliveryService::AckSubscriptionStage(
    const std::string& cursor_id,
    AckStage stage,
    std::uint64_t ack_pos,
    std::uint8_t media_channel,
    std::uint64_t network_seq,
    std::uint64_t state_revision
) {
    auto& cur = cursors_.at(cursor_id);
    if (network_seq > cur.last_network_seq) cur.last_network_seq = network_seq;
    if (state_revision > cur.last_state_revision) cur.last_state_revision = state_revision;
    switch (stage) {
        case AckStage::TRANSPORT:
            if (ack_pos > cur.transport_acked_pos) cur.transport_acked_pos = ack_pos;
            break;
        case AckStage::APPLIED:
            if (ack_pos > cur.transport_acked_pos) cur.transport_acked_pos = ack_pos;
            if (ack_pos > cur.applied_acked_pos) cur.applied_acked_pos = ack_pos;
            if (ack_pos > cur.continuous_ack_pos) {
                cur.continuous_ack_pos = ack_pos;
                std::erase_if(cur.out_of_order_acked, [ack_pos](std::uint64_t p) { return p <= ack_pos; });
                while (cur.out_of_order_acked.contains(cur.continuous_ack_pos + 1)) {
                    ++cur.continuous_ack_pos;
                    cur.out_of_order_acked.erase(cur.continuous_ack_pos);
                }
                cur.holes.clear();
                if (!cur.out_of_order_acked.empty()) {
                    const std::uint64_t max_acked = *cur.out_of_order_acked.rbegin();
                    for (std::uint64_t p = cur.continuous_ack_pos + 1; p < max_acked; ++p) {
                        if (!cur.out_of_order_acked.contains(p)) cur.holes.push_back(p);
                    }
                }
            }
            break;
        case AckStage::PLAYBACK: {
            if (ack_pos > cur.playback_acked_pos) cur.playback_acked_pos = ack_pos;
            auto& ch_pos = cur.playback_channel_pos[media_channel];
            if (ack_pos > ch_pos) ch_pos = ack_pos;
            break;
        }
    }
    return cur;
}

CrossDomainBridgeResult SubscriptionDeliveryService::BridgeObservationTimeToNative(
    const CrossDomainBridgeRequest& req
) const {
    CrossDomainBridgeResult res;
    res.provenance_summary = req.domain_a + "=" + std::to_string(req.domain_a_time) +
        ";" + req.domain_b + "=" + std::to_string(req.domain_b_time) +
        (req.bridge_version ? (";bridge=" + *req.bridge_version) : "");

    if (req.domain_a.empty() || req.domain_b.empty()) {
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "prepare","观察时钟与接收时钟必须有明确的时域");
        return res;
    }
    auto pdu=req.observation;
    worldloom::sensory::WorldObservationBridgeOptions opts;
    opts.source_kind=worldloom::kernel::WorldObservationSourceKind::DERIVED;
    const bool native=req.domain_a==req.domain_b;
    if (!native && (!req.bridge_version || req.bridge_version->empty() ||
        !req.mapped_observed_time || !req.mapped_received_time)) {
        res.missing_condition="common_time_domain_bridge_mapping";
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "prepare","跨时域观察需要桥接版本与映射后的两个时刻");
        return res;
    }
    const auto observed=native ? req.domain_a_time : *req.mapped_observed_time;
    const auto received=native ? req.domain_b_time : *req.mapped_received_time;
    if (!std::in_range<decltype(pdu.timestamp_tick)>(observed) ||
        !std::in_range<worldloom::kernel::WorldTime>(received)) {
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "prepare","映射后的观察时刻超出原生时钟范围");
        return res;
    }
    pdu.timestamp_tick=static_cast<decltype(pdu.timestamp_tick)>(observed);
    opts.received_time=static_cast<worldloom::kernel::WorldTime>(received);

    std::string native_err;
    res.native_code = worldloom::sensory::ToWorldObservationSource(pdu, opts, &res.native_source, &native_err);
    if (res.native_code != worldloom::core::ErrorCode::SUCCESS) {
        res.ok = false;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "execute",
            native_err);
        return res;
    }
    res.ok = true;
    return res;
}

core::Value SubscriptionDeliveryService::SnapshotToValue() const {
    auto encode_event = [](const DeliveryEventRecord& ev) -> core::Value {
        core::Value::Object o;
        core::common_detail::PutField(o, "delivery_id", core::Value{ev.delivery_id});
        core::common_detail::PutField(o, "position", core::Value{std::to_string(ev.position)});
        core::common_detail::PutField(o, "delta", core::Value{std::to_string(ev.delta)});
        core::common_detail::PutField(o, "state_after", core::Value{std::to_string(ev.state_after)});
        core::common_detail::PutField(o, "action_id", core::Value{ev.action_id});
        core::common_detail::PutField(o, "projection_revision", core::Value{std::to_string(ev.projection_revision)});
        if (ev.prior_position) o.emplace_back("prior_position",core::Value(std::to_string(*ev.prior_position)));
        if (ev.prior_projection_revision.has_value()) {
            core::common_detail::PutField(o, "prior_projection_revision", core::Value{std::to_string(*ev.prior_projection_revision)});
        }
        core::common_detail::PutField(o, "epistemic_knowledge", core::Value{ev.epistemic_knowledge});
        core::common_detail::PutField(o, "visible_summary", core::Value{ev.visible_summary});
        core::common_detail::PutField(o, "hidden_author_reason", core::Value{ev.hidden_author_reason});
        core::common_detail::PutField(o, "archived", core::Value{ev.archived});
        return core::common_detail::MakeObject(std::move(o));
    };

    core::Value::Array subs_arr;
    for (const auto& [_, s] : subscriptions_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "subscription_id", core::Value{s.subscription_id});
        core::common_detail::PutField(o, "branch_id", core::Value{s.branch_id});
        core::common_detail::PutField(o, "app_binding_id", core::Value{s.app_binding_id});
        core::common_detail::PutField(o, "view_version", core::Value{s.view_version});
        core::common_detail::PutField(o, "mode", core::Value{std::to_string(static_cast<int>(s.mode))});
        core::common_detail::PutField(o, "coalescing_allowed", core::Value{s.coalescing_allowed});
        core::common_detail::PutField(o, "archive_spillover_enabled", core::Value{s.archive_spillover_enabled});
        core::common_detail::PutField(o, "allow_out_of_order_ack", core::Value{s.allow_out_of_order_ack});
        core::common_detail::PutField(o, "queue_budget", core::Value{std::to_string(s.queue_budget)});
        core::common_detail::PutField(o, "can_read_hidden_author_reason", core::Value{s.can_read_hidden_author_reason});
        core::Value::Array qts;
        for (const auto& t : s.query_trigger_scope) qts.push_back(core::Value{t});
        core::common_detail::PutField(o, "query_trigger_scope", core::Value{std::move(qts)});
        subs_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }

    core::Value::Array paused_arr;
    for (const auto& sid : paused_subscriptions_) paused_arr.push_back(core::Value{sid});

    core::Value::Array curs_arr;
    for (const auto& [_, c] : cursors_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "cursor_id", core::Value{c.cursor_id});
        core::common_detail::PutField(o, "subscription_id", core::Value{c.subscription_id});
        core::common_detail::PutField(o, "branch_id", core::Value{c.branch_id});
        core::common_detail::PutField(o, "app_binding_id", core::Value{c.app_binding_id});
        core::common_detail::PutField(o, "view_version", core::Value{c.view_version});
        core::common_detail::PutField(o, "continuous_ack_pos", core::Value{std::to_string(c.continuous_ack_pos)});
        core::common_detail::PutField(o, "transport_acked_pos", core::Value{std::to_string(c.transport_acked_pos)});
        core::common_detail::PutField(o, "applied_acked_pos", core::Value{std::to_string(c.applied_acked_pos)});
        core::common_detail::PutField(o, "playback_acked_pos", core::Value{std::to_string(c.playback_acked_pos)});
        core::Value::Array pchan;
        for (const auto& [ch, pos] : c.playback_channel_pos) {
            core::Value::Object co;
            core::common_detail::PutField(co, "ch", core::Value{std::to_string(static_cast<unsigned>(ch))});
            core::common_detail::PutField(co, "pos", core::Value{std::to_string(pos)});
            pchan.push_back(core::common_detail::MakeObject(std::move(co)));
        }
        core::common_detail::PutField(o, "playback_channel_pos", core::Value{std::move(pchan)});
        core::common_detail::PutField(o, "last_network_seq", core::Value{std::to_string(c.last_network_seq)});
        core::common_detail::PutField(o, "last_state_revision", core::Value{std::to_string(c.last_state_revision)});
        core::Value::Array ooo;
        for (std::uint64_t p : c.out_of_order_acked) ooo.push_back(core::Value{std::to_string(p)});
        core::common_detail::PutField(o, "out_of_order_acked", core::Value{std::move(ooo)});
        o.emplace_back("delivered_through",core::Value(std::to_string(c.delivered_through)));
        o.emplace_back("delivered_revision",core::Value(std::to_string(c.delivered_revision)));
        o.emplace_back("snapshot_position",core::Value(std::to_string(c.snapshot_position)));
        if (!c.state_cursor.empty()) {
            o.emplace_back("state_cursor",core::Value(c.state_cursor));
            o.emplace_back("state_head",core::Value(std::to_string(c.state_head)));
        }
        core::Value::Array progress;
        for (const auto& [channel,item]:c.playback)
            progress.emplace_back(core::Value::Object{{"channel",core::Value(std::to_string(channel))},
                {"position",core::Value(std::to_string(item.position))},
                {"segment",core::Value(std::to_string(item.confirmed_segment))},{"complete",core::Value(item.complete)}});
        o.emplace_back("playback",core::Value(std::move(progress)));
        curs_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }

    constexpr std::size_t kMaxPersistedEvents = 4096u;
    std::uint64_t effective_online_min = online_min_position_;
    core::Value::Array ev_arr;
    {
        std::size_t skip = adopted_events_.size() > kMaxPersistedEvents
            ? (adopted_events_.size() - kMaxPersistedEvents) : 0u;
        bool first_kept = true;
        for (const auto& [pos, ev] : adopted_events_) {
            if (skip > 0u) { --skip; continue; }
            if (first_kept) {
                effective_online_min = (std::max)(effective_online_min, pos);
                first_kept = false;
            }
            ev_arr.push_back(encode_event(ev));
        }
    }
    core::Value::Array arch_arr;
    {
        std::size_t skip = archived_events_.size() > kMaxPersistedEvents
            ? (archived_events_.size() - kMaxPersistedEvents) : 0u;
        for (const auto& [_, ev] : archived_events_) {
            if (skip > 0u) { --skip; continue; }
            arch_arr.push_back(encode_event(ev));
        }
    }

    core::Value::Array pq_arr;
    for (const auto& [sid, q] : pending_queues_) {
        core::Value::Array q_evs;
        for (const auto& ev : q) q_evs.push_back(encode_event(ev));
        core::Value::Object o;
        core::common_detail::PutField(o, "subscription_id", core::Value{sid});
        core::common_detail::PutField(o, "events", core::Value{std::move(q_evs)});
        pq_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }

    core::Value::Object root;
    core::common_detail::PutField(root, "next_position", core::Value{std::to_string(next_position_)});
    core::common_detail::PutField(root, "current_revision", core::Value{std::to_string(current_revision_)});
    core::common_detail::PutField(root, "current_state", core::Value{std::to_string(current_state_)});
    core::common_detail::PutField(root, "online_min_position", core::Value{std::to_string(effective_online_min)});
    core::common_detail::PutField(root, "last_synced_runtime_rev", core::Value{std::to_string(last_synced_runtime_rev_)});
    core::common_detail::PutField(root, "subscriptions", core::Value{std::move(subs_arr)});
    core::common_detail::PutField(root, "paused_subscriptions", core::Value{std::move(paused_arr)});
    core::common_detail::PutField(root, "pending_queues", core::Value{std::move(pq_arr)});
    core::common_detail::PutField(root, "cursors", core::Value{std::move(curs_arr)});
    core::common_detail::PutField(root, "adopted_events", core::Value{std::move(ev_arr)});
    core::common_detail::PutField(root, "archived_events", core::Value{std::move(arch_arr)});
    return core::common_detail::MakeObject(std::move(root));
}

bool SubscriptionDeliveryService::RestoreFromValue(const core::Value& v) {
    auto read_u64 = [](const core::Value& obj, std::string_view key, std::uint64_t& out) -> bool {
        std::string s;
        return core::common_detail::ReadString(obj, key, s) && core::ParseRevisionU64(s, out);
    };
    auto read_i64 = [](const core::Value& obj, std::string_view key, std::int64_t& out) -> bool {
        std::string s;
        if (!core::common_detail::ReadString(obj, key, s)) return false;
        try {
            std::size_t idx = 0;
            const long long val = std::stoll(s, &idx, 10);
            if (idx != s.size()) return false;
            out = static_cast<std::int64_t>(val);
            return true;
        } catch (...) {
            return false;
        }
    };
    auto decode_event = [&](const core::Value& elem, DeliveryEventRecord& ev) -> bool {
        if (!core::common_detail::ReadString(elem, "delivery_id", ev.delivery_id) ||
            !read_u64(elem, "position", ev.position) ||
            !read_i64(elem, "delta", ev.delta) ||
            !read_i64(elem, "state_after", ev.state_after) ||
            !core::common_detail::ReadString(elem, "action_id", ev.action_id) ||
            !read_u64(elem, "projection_revision", ev.projection_revision) ||
            !core::common_detail::ReadString(elem, "epistemic_knowledge", ev.epistemic_knowledge) ||
            !core::common_detail::ReadString(elem, "visible_summary", ev.visible_summary) ||
            !core::common_detail::ReadString(elem, "hidden_author_reason", ev.hidden_author_reason) ||
            !core::common_detail::ReadBool(elem, "archived", ev.archived)) {
            return false;
        }
        if (core::Member(elem,"prior_position") && !read_u64(elem,"prior_position",ev.prior_position.emplace())) return false;
        std::uint64_t prior_rev = 0;
        if (read_u64(elem, "prior_projection_revision", prior_rev)) {
            ev.prior_projection_revision = prior_rev;
        }
        return true;
    };

    std::uint64_t next_pos = 1, cur_rev = 0, min_pos = 1, synced_rev = 0;
    std::int64_t cur_state = 0;
    if (!read_u64(v, "next_position", next_pos) ||
        !read_u64(v, "current_revision", cur_rev) ||
        !read_i64(v, "current_state", cur_state) ||
        !read_u64(v, "online_min_position", min_pos) ||
        !read_u64(v, "last_synced_runtime_rev", synced_rev)) {
        return false;
    }

    const auto* subs_m = core::Member(v, "subscriptions");
    const auto* paused_m = core::Member(v, "paused_subscriptions");
    const auto* curs_m = core::Member(v, "cursors");
    const auto* ev_m = core::Member(v, "adopted_events");
    const auto* arch_m = core::Member(v, "archived_events");
    const auto* subs_arr = subs_m ? std::get_if<core::Value::Array>(&subs_m->data) : nullptr;
    const auto* paused_arr = paused_m ? std::get_if<core::Value::Array>(&paused_m->data) : nullptr;
    const auto* curs_arr = curs_m ? std::get_if<core::Value::Array>(&curs_m->data) : nullptr;
    const auto* ev_arr = ev_m ? std::get_if<core::Value::Array>(&ev_m->data) : nullptr;
    const auto* arch_arr = arch_m ? std::get_if<core::Value::Array>(&arch_m->data) : nullptr;
    if (!subs_arr || !paused_arr || !curs_arr || !ev_arr || !arch_arr) return false;

    std::map<std::string, SubscriptionSpec> next_subs;
    for (const auto& elem : *subs_arr) {
        SubscriptionSpec s;
        std::int64_t mode_i = 0;
        std::uint64_t qb = 64;
        if (!core::common_detail::ReadString(elem, "subscription_id", s.subscription_id) ||
            !core::common_detail::ReadString(elem, "branch_id", s.branch_id) ||
            !core::common_detail::ReadString(elem, "app_binding_id", s.app_binding_id) ||
            !core::common_detail::ReadString(elem, "view_version", s.view_version) ||
            !read_i64(elem, "mode", mode_i) ||
            !core::common_detail::ReadBool(elem, "coalescing_allowed", s.coalescing_allowed) ||
            !core::common_detail::ReadBool(elem, "archive_spillover_enabled", s.archive_spillover_enabled) ||
            !core::common_detail::ReadBool(elem, "allow_out_of_order_ack", s.allow_out_of_order_ack) ||
            !read_u64(elem, "queue_budget", qb) ||
            !core::common_detail::ReadBool(elem, "can_read_hidden_author_reason", s.can_read_hidden_author_reason)) {
            return false;
        }
        s.mode = static_cast<DeliveryMode>(mode_i);
        s.queue_budget = static_cast<std::size_t>(qb);
        if (const auto* qm = core::Member(elem, "query_trigger_scope")) {
            if (const auto* qa = std::get_if<core::Value::Array>(&qm->data)) {
                for (const auto& t : *qa) {
                    if (const auto* ts = std::get_if<std::string>(&t.data)) s.query_trigger_scope.insert(*ts);
                }
            }
        }
        next_subs[s.subscription_id] = std::move(s);
    }

    std::set<std::string> next_paused;
    for (const auto& elem : *paused_arr) {
        if (const auto* s = std::get_if<std::string>(&elem.data)) next_paused.insert(*s);
    }

    std::map<std::string, CursorState> next_curs;
    for (const auto& elem : *curs_arr) {
        CursorState c;
        if (!core::common_detail::ReadString(elem, "cursor_id", c.cursor_id) ||
            !core::common_detail::ReadString(elem, "subscription_id", c.subscription_id) ||
            !core::common_detail::ReadString(elem, "branch_id", c.branch_id) ||
            !core::common_detail::ReadString(elem, "app_binding_id", c.app_binding_id) ||
            !core::common_detail::ReadString(elem, "view_version", c.view_version) ||
            !read_u64(elem, "continuous_ack_pos", c.continuous_ack_pos) ||
            !read_u64(elem, "last_network_seq", c.last_network_seq) ||
            !read_u64(elem, "last_state_revision", c.last_state_revision)) {
            return false;
        }
        if (!read_u64(elem, "transport_acked_pos", c.transport_acked_pos)) {
            c.transport_acked_pos = c.continuous_ack_pos;
        }
        if (!read_u64(elem, "applied_acked_pos", c.applied_acked_pos)) {
            c.applied_acked_pos = c.continuous_ack_pos;
        }
        if (!read_u64(elem, "playback_acked_pos", c.playback_acked_pos)) {
            c.playback_acked_pos = 0;
        }
        if (const auto* pcm = core::Member(elem, "playback_channel_pos")) {
            if (const auto* pca = std::get_if<core::Value::Array>(&pcm->data)) {
                for (const auto& pe : *pca) {
                    std::uint64_t ch = 0, pos = 0;
                    if (read_u64(pe, "ch", ch) && read_u64(pe, "pos", pos) && ch <= 255u) {
                        c.playback_channel_pos[static_cast<std::uint8_t>(ch)] = pos;
                    }
                }
            }
        }
        if (const auto* om = core::Member(elem, "out_of_order_acked")) {
            if (const auto* oa = std::get_if<core::Value::Array>(&om->data)) {
                for (const auto& pe : *oa) {
                    std::uint64_t pv = 0;
                    if (const auto* ps = std::get_if<std::string>(&pe.data); ps && core::ParseRevisionU64(*ps, pv)) {
                        c.out_of_order_acked.insert(pv);
                    }
                }
            }
        }
        if (!c.out_of_order_acked.empty()) {
            const std::uint64_t max_acked = *c.out_of_order_acked.rbegin();
            for (std::uint64_t p = c.continuous_ack_pos + 1; p < max_acked; ++p) {
                if (!c.out_of_order_acked.contains(p)) c.holes.push_back(p);
            }
        }
        c.delivered_through=(std::max)({c.transport_acked_pos,c.continuous_ack_pos,c.playback_acked_pos});
        c.delivered_revision=c.last_state_revision;
        if (core::Member(elem,"delivered_through") &&
            (!read_u64(elem,"delivered_through",c.delivered_through) ||
             !read_u64(elem,"delivered_revision",c.delivered_revision) ||
             !read_u64(elem,"snapshot_position",c.snapshot_position))) return false;
        if (core::Member(elem,"state_cursor") && (!read_u64(elem,"state_head",c.state_head) ||
            !core::common_detail::ReadString(elem,"state_cursor",c.state_cursor))) return false;
        if (const auto* data=core::Member(elem,"playback")) {
            const auto* items=std::get_if<core::Value::Array>(&data->data);
            if (!items) return false;
            for (const auto& row:*items) {
                PlaybackCheckpoint progress;
                std::uint64_t channel{};
                if (!read_u64(row,"channel",channel) || channel>255 ||
                    !read_u64(row,"position",progress.position) || progress.position>c.delivered_through ||
                    !read_u64(row,"segment",progress.confirmed_segment) ||
                    !core::common_detail::ReadBool(row,"complete",progress.complete) ||
                    !c.playback.emplace(static_cast<std::uint8_t>(channel),progress).second) return false;
            }
        }
        next_curs[c.cursor_id] = std::move(c);
    }

    std::map<std::string, std::vector<DeliveryEventRecord>> next_pending;
    if (const auto* pqm = core::Member(v, "pending_queues")) {
        if (const auto* pqa = std::get_if<core::Value::Array>(&pqm->data)) {
            for (const auto& pe : *pqa) {
                std::string sid;
                if (!core::common_detail::ReadString(pe, "subscription_id", sid)) return false;
                auto& vec = next_pending[sid];
                if (const auto* qem = core::Member(pe, "events")) {
                    if (const auto* qea = std::get_if<core::Value::Array>(&qem->data)) {
                        for (const auto& qev_v : *qea) {
                            DeliveryEventRecord qev;
                            if (!decode_event(qev_v, qev)) return false;
                            vec.push_back(std::move(qev));
                        }
                    }
                }
            }
        }
    }
    for (const auto& sid : next_paused) {
        if (next_subs.contains(sid)) (void)next_pending[sid];
    }

    std::map<std::uint64_t, DeliveryEventRecord> next_evs;
    for (const auto& elem : *ev_arr) {
        DeliveryEventRecord ev;
        if (!decode_event(elem, ev)) return false;
        next_evs[ev.position] = std::move(ev);
    }
    std::map<std::uint64_t, DeliveryEventRecord> next_arch;
    for (const auto& elem : *arch_arr) {
        DeliveryEventRecord ev;
        if (!decode_event(elem, ev)) return false;
        next_arch[ev.position] = std::move(ev);
    }

    next_position_ = next_pos;
    current_revision_ = cur_rev;
    current_state_ = cur_state;
    online_min_position_ = min_pos;
    last_synced_runtime_rev_ = static_cast<kernel::Revision>(synced_rev);
    subscriptions_ = std::move(next_subs);
    paused_subscriptions_ = std::move(next_paused);
    pending_queues_ = std::move(next_pending);
    trigger_results_.clear();
    cursors_ = std::move(next_curs);
    adopted_events_ = std::move(next_evs);
    archived_events_ = std::move(next_arch);
    return true;
}

DeliveryEventRecord SubscriptionDeliveryService::FilterEventForSubscription(
    DeliveryEventRecord ev,
    const SubscriptionSpec& sub
) {
    if (!sub.can_read_hidden_author_reason) {
        ev.hidden_author_reason.clear();
        if (ev.epistemic_knowledge!="KNOWN") {
            ev.action_id.clear();
            ev.visible_summary.clear();
            ev.delta=0;
            ev.state_after=0;
        }
    }
    return ev;
}

std::optional<core::i64> SubscriptionDeliveryService::ReadRuntimeScalar(
    const kernel::WorldSnapshot& snap,
    kernel::PersistentIdentity id,
    core::u32 field_id
) noexcept {
    const auto v = snap.ReadField(id, field_id);
    if (!v.has_value()) return std::nullopt;
    if (const auto* s = std::get_if<core::i64>(&v->StorageValue())) return *s;
    if (const auto* u = std::get_if<core::u64>(&v->StorageValue())) return static_cast<core::i64>(*u);
    return std::nullopt;
}

} // namespace worldloom::sensory
