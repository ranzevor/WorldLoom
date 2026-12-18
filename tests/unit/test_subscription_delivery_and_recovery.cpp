#include <worldloom/sensory/subscription_delivery_service.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace worldloom::core;
using namespace worldloom::sensory;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
    }
}

void TestDelivery01EventStateDualModes() {
    SubscriptionDeliveryService svc;
    svc.SetInitialState(0, 100);
    svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-1", 1, 1});
    svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-2", 2, 1});

    svc.RegisterSubscription(SubscriptionSpec{"sub-ev", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, true});
    svc.RegisterSubscription(SubscriptionSpec{"sub-coal", "main", "b1", "v1", DeliveryMode::STATE_SNAPSHOT_COALESCING, true});
    svc.RegisterSubscription(SubscriptionSpec{"sub-noncoal", "main", "b1", "v1", DeliveryMode::STATE_SNAPSHOT_COALESCING, false});
    svc.RegisterSubscription(SubscriptionSpec{"sub-dual", "main", "b1", "v1", DeliveryMode::DUAL_MODE, true});

    auto ev_res = svc.PollDelivery("sub-ev", 1);
    Check(ev_res.ok && ev_res.events.size() == 2 && ev_res.events[0].state_after == 1 &&
              ev_res.events[1].state_after == 2 && ev_res.coverage_start == 1 && ev_res.coverage_end == 2,
          "EX-DELIVERY-01 EVENT_STREAM delivers 2 ordered events with coverage [1..2]");

    auto coal_res = svc.PollDelivery("sub-coal", 1);
    Check(coal_res.ok && coal_res.state_value == 2 && coal_res.events.empty() &&
              coal_res.undelivered_event_intervals.size() == 1 &&
              coal_res.undelivered_event_intervals[0] == std::pair<std::uint64_t, std::uint64_t>{1, 2},
          "EX-DELIVERY-01 STATE_SNAPSHOT_COALESCING delivers N=2 and flags undelivered event interval [1..2]");

    auto noncoal_res = svc.PollDelivery("sub-noncoal", 1);
    Check(noncoal_res.ok && noncoal_res.events.size() == 2 && noncoal_res.state_value == 2,
          "EX-DELIVERY-01 non-coalescing state subscription preserves event contract");

    auto dual_res = svc.PollDelivery("sub-dual", 1);
    Check(dual_res.ok && dual_res.events.size() == 2 && dual_res.state_value == 2 &&
              dual_res.aligned_position == 2,
          "EX-DELIVERY-01 DUAL_MODE delivers both events and aligned state N=2 at pos=2");
}

void TestDelivery02SnapshotAndStreamContinuity() {
    SubscriptionDeliveryService svc;
    auto retained = svc.PrepareSnapshotAndContinue(100, 0, 100, true, 102);
    Check(retained.ok && retained.snapshot_revision == 100 && retained.snapshot_state == 0 &&
              retained.next_position == 101,
          "EX-DELIVERY-02 retained history provides snapshot rev=100 plus continuation pos=101");

    svc.SetInitialState(0, 100);
    svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-101", 101, 1});
    svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-102", 102, 1});
    svc.RegisterSubscription(SubscriptionSpec{"sub-cont", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, true});
    auto tail = svc.PollDelivery("sub-cont", retained.next_position);
    Check(tail.ok && tail.events.size() == 2 && tail.events.back().state_after == 2,
          "EX-DELIVERY-02 client consumes 101..102 reaching N=2");

    auto lost_hist = svc.PrepareSnapshotAndContinue(100, 0, 100, false, 102);
    Check(!lost_hist.ok && lost_hist.missing_interval == std::pair<std::uint64_t, std::uint64_t>{101, 102} &&
              lost_hist.error && lost_hist.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              !lost_hist.recovery_contract.empty(),
          "EX-DELIVERY-02 unretained prep history returns exact gap [101..102] and recovery contract");
}

void TestDelivery04AuthRevocationAndEpistemicReveal() {
    SubscriptionDeliveryService svc;
    DeliveryEventRecord unknown_ev;
    unknown_ev.position = 1;
    unknown_ev.action_id = "act-42";
    unknown_ev.projection_revision = 1;
    unknown_ev.epistemic_knowledge = "UNKNOWN";
    unknown_ev.visible_summary = "footsteps heard";
    unknown_ev.hidden_author_reason = "secret trapdoor mechanism";
    svc.AppendAdoptedEvent(unknown_ev);

    svc.RegisterSubscription(SubscriptionSpec{
        "sub-auth", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, true, false, false, 64, {}, true});
    auto before_revoke = svc.PollDelivery("sub-auth", 1);
    Check(before_revoke.events.size() == 1 &&
              before_revoke.events[0].hidden_author_reason == "secret trapdoor mechanism",
          "EX-DELIVERY-04 authorized subscription reads hidden reason before revocation");

    svc.SetHiddenAuthorPermission("sub-auth", false);
    auto after_revoke = svc.PollDelivery("sub-auth", 1);
    Check(after_revoke.events.size() == 1 && after_revoke.events[0].hidden_author_reason.empty() &&
              after_revoke.events[0].epistemic_knowledge == "UNKNOWN",
          "EX-DELIVERY-04 revoked permission filters hidden author reason from queued delivery");

    auto revealed = svc.EmitEpistemicRevealRevision(
        unknown_ev, "trapdoor observed open", "still hidden from actor");
    auto rev_poll = svc.PollDelivery("sub-auth", 1);
    Check(rev_poll.events.size() == 2 &&
              rev_poll.events[1].action_id == "act-42" &&
              rev_poll.events[1].projection_revision == 2 &&
              rev_poll.events[1].prior_projection_revision == 1 &&
              rev_poll.events[1].epistemic_knowledge == "KNOWN" &&
              rev_poll.events[1].hidden_author_reason.empty(),
          "EX-DELIVERY-04 subsequent KNOWN reveal shares action_id with linked projection rev 2");
}

void TestDelivery05And06WindowGapArchiveAndSlowReceiver() {
    // EX-DELIVERY-05: Processed 10, resume 11, online starts at 20 -> archive hit vs archive miss
    {
        SubscriptionDeliveryService svc;
        for (std::uint64_t p = 1; p <= 30; ++p) {
            svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-" + std::to_string(p), p, 1});
        }
        svc.CompactOnlineWindow(20, true);
        svc.RegisterSubscription(SubscriptionSpec{"s-ev", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, true});
        auto hit = svc.PollDelivery("s-ev", 11);
        Check(hit.ok && hit.archive_available && hit.events.size() == 20 &&
                  hit.events.front().position == 11 && hit.events.back().position == 30,
              "EX-DELIVERY-05 available archive backfills 11..19 then streams 20..30");

        svc.CompactOnlineWindow(20, false); // drop archive
        auto miss_ev = svc.PollDelivery("s-ev", 11);
        Check(!miss_ev.ok && miss_ev.has_event_gap &&
                  miss_ev.missing_interval == std::pair<std::uint64_t, std::uint64_t>{11, 19},
              "EX-DELIVERY-05 missing archive reports exact gap [11..19]");

        svc.RegisterSubscription(SubscriptionSpec{"s-state", "main", "b1", "v1", DeliveryMode::STATE_SNAPSHOT_COALESCING, true});
        auto miss_state = svc.PollDelivery("s-state", 11);
        Check(miss_state.ok && miss_state.state_value == 30 && miss_state.baseline_position == 30,
              "EX-DELIVERY-05 state subscription gets fresh baseline at pos=30");

        svc.RegisterSubscription(SubscriptionSpec{"s-dual", "main", "b1", "v1", DeliveryMode::DUAL_MODE, true});
        auto miss_dual = svc.PollDelivery("s-dual", 11);
        Check(!miss_dual.ok && miss_dual.has_event_gap && miss_dual.state_value == 30,
              "EX-DELIVERY-05 DUAL_MODE records both event gap and recovered state 30");
    }

    // EX-DELIVERY-06: Slow receiver with queue budget 2 + spillover + query-trigger scope
    {
        SubscriptionDeliveryService svc;
        svc.RegisterSubscription(SubscriptionSpec{
            "slow-ev", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, false, true, false, 2, {}, false});
        svc.PauseSubscriptionDelivery("slow-ev");
        svc.AppendAdoptedEvent(DeliveryEventRecord{"e1", 1, 1});
        svc.AppendAdoptedEvent(DeliveryEventRecord{"e2", 2, 1});
        svc.AppendAdoptedEvent(DeliveryEventRecord{"e3", 3, 1});
        Check(svc.PendingQueueSize("slow-ev") == 2 && svc.HasArchivedPosition(1),
              "EX-DELIVERY-06 queue budget 2 spills pos 1 to fetchable archive while world advances");

        auto no_trig = svc.PollDelivery("slow-ev", 1, "room:alpha", "tk-1");
        Check(!no_trig.ok && no_trig.query_trigger_denied &&
                  no_trig.error && no_trig.error->code == ServiceErrorCode::WL_AUTH_DENIED,
              "EX-DELIVERY-06 empty query-trigger scope rejects trigger advance");

        svc.SetQueryTriggerScope("slow-ev", {"room:alpha"});
        auto ok_trig = svc.PollDelivery("slow-ev", 1, "room:alpha", "tk-1");
        auto replay_trig = svc.PollDelivery("slow-ev", 1, "room:alpha", "tk-1");
        Check(ok_trig.ok && ok_trig.events.size() == 3 &&
                  replay_trig.ok && replay_trig.events.size() == 3,
              "EX-DELIVERY-06 authorized query trigger recovers archive+online idempotently");

        // ResumeSubscriptionDelivery clears paused_subscriptions_ and stops pending_queues_ leaks
        Check(svc.IsSubscriptionPaused("slow-ev"),
              "ResumeSubscriptionDelivery: slow-ev starts paused");
        svc.ResumeSubscriptionDelivery("slow-ev");
        Check(!svc.IsSubscriptionPaused("slow-ev") && svc.PendingQueueSize("slow-ev") == 0,
              "ResumeSubscriptionDelivery: clears paused state and drains pending queue");
        svc.AppendAdoptedEvent(DeliveryEventRecord{"e4", 4, 2});
        Check(svc.PendingQueueSize("slow-ev") == 0,
              "ResumeSubscriptionDelivery: subsequent events do not leak into pending_queues_");

        // SnapshotToValue / RestoreFromValue roundtrip across cold restart
        svc.RegisterCursor(CursorState{"cur-slow", "slow-ev", "main", "b1", "v1", 3, {}, {}, 3, 2});
        const auto snap_val = svc.SnapshotToValue();
        SubscriptionDeliveryService restored;
        Check(restored.RestoreFromValue(snap_val),
              "SubscriptionDeliveryService::RestoreFromValue succeeds");
        CursorState restored_cur{};
        Check(restored.ValidateOrMigrateCursor("cur-slow", "main", "b1", "v1", false, restored_cur) &&
                  restored_cur.continuous_ack_pos == 3 && !restored.IsSubscriptionPaused("slow-ev"),
              "SubscriptionDeliveryService snapshot preserves cursor, continuous ack, and unpaused state");
        const auto restored_poll = restored.PollDelivery("slow-ev", 4);
        Check(restored_poll.ok && restored_poll.events.size() == 1 && restored_poll.events[0].delivery_id == "e4",
              "SubscriptionDeliveryService snapshot preserves adopted event tail for resume poll");
    }
}

void TestDelivery07And08CursorsAndCrossDomainBridge() {
    SubscriptionDeliveryService svc;
    svc.RegisterSubscription(SubscriptionSpec{
        "S1", "A", "B1", "v1", DeliveryMode::EVENT_STREAM, false, false, true});
    svc.RegisterCursor(CursorState{"cur-1", "S1", "A", "B1", "v1", 10, {}, {}, 10, 10});

    CursorState cur_out;
    CommonServiceError err;
    Check(!svc.ValidateOrMigrateCursor("cur-1", "B", "B1", "v1", false, cur_out, &err) &&
              err.code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-DELIVERY-07 wrong branch rejected with cursor context conflict");
    Check(!svc.ValidateOrMigrateCursor("cur-1", "A", "B2", "v1", false, cur_out, &err) &&
              err.code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-DELIVERY-07 wrong binding rejected");
    Check(!svc.ValidateOrMigrateCursor("cur-1", "A", "B1", "v2", false, cur_out, &err) &&
              err.code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-DELIVERY-07 wrong view version rejected");
    Check(svc.ValidateOrMigrateCursor("cur-1", "B", "B1", "v2", true, cur_out),
          "EX-DELIVERY-07 explicit migration rebinds cursor to branch B/v2");

    // Out-of-order ack: ack 12 -> continuous=10, hole={11}; then ack 11 -> continuous=12, holes={}
    auto after_12 = svc.AckSubscriptionPosition("cur-1", 12, 12, 99);
    Check(after_12.continuous_ack_pos == 10 && after_12.holes.size() == 1 && after_12.holes[0] == 11 &&
              after_12.last_network_seq == 12 && after_12.last_state_revision == 99,
          "EX-DELIVERY-07 out-of-order ack 12 holds continuous at 10 with hole 11");
    auto after_11 = svc.AckSubscriptionPosition("cur-1", 11, 13, 12);
    Check(after_11.continuous_ack_pos == 12 && after_11.holes.empty() &&
              after_11.last_network_seq == 13 && after_11.last_state_revision == 12,
          "EX-DELIVERY-07 ack 11 advances continuous ack to 12 while keeping seq vs revision distinct");

}

void TestCumulativeAckPersistenceAndWatermarkPreservation() {
    // 1. AckSubscriptionCumulative advances continuous_ack_pos over multi-event batches
    {
        SubscriptionDeliveryService svc;
        svc.RegisterSubscription(SubscriptionSpec{"s-cum", "main", "b1", "v1", DeliveryMode::DUAL_MODE, true});
        svc.RegisterCursor(CursorState{"cur-cum", "s-cum", "main", "b1", "v1", 0, {}, {}, 0, 0});
        const auto after_batch = svc.AckSubscriptionCumulative("cur-cum", 15, 2, 5);
        Check(after_batch.continuous_ack_pos == 15 && after_batch.holes.empty() &&
                  after_batch.last_network_seq == 2 && after_batch.last_state_revision == 5,
              "AckSubscriptionCumulative advances continuous_ack_pos to 15 in one batch ACK");
    }

    // 2. Snapshot truncation (>1024 events) advances online_min_position to oldest persisted event + preserves pending_queues/holes/user_replay_contexts
    {
        SubscriptionDeliveryService svc;
        svc.RegisterSubscription(SubscriptionSpec{"s-big", "main", "b1", "v1", DeliveryMode::EVENT_STREAM, false, true, true, 4, {}, false});
        svc.RegisterCursor(CursorState{"cur-big", "s-big", "main", "b1", "v1", 10, {}, {}, 10, 10});
        static_cast<void>(svc.AckSubscriptionPosition("cur-big", 12, 12, 12)); // creates hole at 11
        svc.InvokeUserReplay("app-replay", "ctx-replay-1");

        for (std::uint64_t p = 1; p <= 1050; ++p) {
            DeliveryEventRecord ev{"ev-" + std::to_string(p), p, 1};
            ev.projection_revision = 2;
            ev.prior_projection_revision = 1;
            svc.AppendAdoptedEvent(ev);
        }
        svc.PauseSubscriptionDelivery("s-big");
        svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-1051", 1051, 1});
        svc.AppendAdoptedEvent(DeliveryEventRecord{"ev-1052", 1052, 1});

        const auto snap = svc.SnapshotToValue();
        SubscriptionDeliveryService restored;
        Check(restored.RestoreFromValue(snap), "RestoreFromValue succeeds on truncated >1024 event stream");

        // Polling a truncated position (pos 5) MUST detect a gap instead of silently skipping 5..28!
        const auto gap_poll = restored.PollDelivery("s-big", 5);
        Check(!gap_poll.ok && gap_poll.has_event_gap && gap_poll.missing_interval.has_value(),
              "Truncated snapshot advances online_min_position and reports event gap for pruned range");

        // Polling from latest persisted tail succeeds and preserves prior_projection_revision
        const auto tail_poll = restored.PollDelivery("s-big", 1050);
        Check(tail_poll.ok && tail_poll.events.size() == 3 && tail_poll.events[0].prior_projection_revision == 1,
              "Restored event tail preserves prior_projection_revision");

        // Paused pending queue, cursor holes, and user_replay_contexts all survived roundtrip!
        Check(restored.IsSubscriptionPaused("s-big") && restored.PendingQueueSize("s-big") == 2,
              "RestoreFromValue preserves paused_subscriptions_ and pending_queues_");
        const auto& replay_ctxs = restored.InspectConsumer("app-replay").user_replay_contexts;
        Check(std::find(replay_ctxs.begin(), replay_ctxs.end(), std::string("ctx-replay-1")) != replay_ctxs.end(),
              "RestoreFromValue preserves user_replay_contexts");
        const auto after_11 = restored.AckSubscriptionPosition("cur-big", 11, 13, 13);
        Check(after_11.continuous_ack_pos == 12 && after_11.holes.empty(),
              "RestoreFromValue recomputes cursor holes so filling hole 11 advances continuous_ack_pos to 12");
    }

    // 3. BindWorldRuntime(..., preserve_synced_revision=true) prevents duplicate event replay on cold restore
    {
        worldloom::kernel::WorldRuntime rt(worldloom::kernel::WorldAddress{1, 1}, 1, 0, 1, 1);
        Check(rt.CreateEntity(worldloom::kernel::PersistentIdentity{1}, {{1u, worldloom::kernel::PropertyValue(worldloom::core::i64{0})}}).Succeeded(),
              "Create entity for watermark preservation test");
        Check(rt.RegisterRule(1u, [](const worldloom::kernel::ActionSnapshot&) -> worldloom::kernel::ActionEvaluation {
            worldloom::kernel::ActionEvaluation ev;
            ev.state = worldloom::kernel::ActionState::COMPLETED;
            ev.mutations.push_back({worldloom::kernel::PersistentIdentity{1}, 1u, worldloom::kernel::MutationOp::ADD,
                                    worldloom::kernel::PropertyValue(worldloom::core::i64{1})});
            return ev;
        }) == worldloom::core::ErrorCode::SUCCESS, "Register rule 1 for watermark preservation test");
        worldloom::kernel::ActionRequest req;
        req.address = worldloom::kernel::WorldAddress{1, 1};
        req.actor = worldloom::kernel::PersistentIdentity{1};
        req.rule_id = 1;
        req.request_id = 1;
        Check(rt.SubmitAction(req).Succeeded(), "Submit action rev 1");
        req.request_id = 2;
        Check(rt.SubmitAction(req).Succeeded(), "Submit action rev 2");

        SubscriptionDeliveryService svc;
        svc.BindWorldRuntime(&rt, worldloom::kernel::PersistentIdentity{1}, 1u, false);
        const auto synced1 = svc.SyncFromWorldRuntime();
        Check(synced1 == 3u, "Initial SyncFromWorldRuntime appends 3 events (CreateEntity + 2 SubmitActions)");

        const auto snap = svc.SnapshotToValue();
        SubscriptionDeliveryService restored;
        Check(restored.RestoreFromValue(snap), "RestoreFromValue before rebind");
        restored.BindWorldRuntime(&rt, worldloom::kernel::PersistentIdentity{1}, 1u, true);
        const auto synced2 = restored.SyncFromWorldRuntime();
        Check(synced2 == 0u, "Rebind with preserve_synced_revision=true emits 0 duplicate events");

        req.request_id = 3;
        Check(rt.SubmitAction(req).Succeeded(), "Submit action rev 3");
        const auto synced3 = restored.SyncFromWorldRuntime();
        Check(synced3 == 1u, "Subsequent action emits exactly 1 new event after preserved rebind");
    }
}

} // namespace

int main() {
    TestDelivery01EventStateDualModes();
    TestDelivery02SnapshotAndStreamContinuity();
    TestDelivery04AuthRevocationAndEpistemicReveal();
    TestDelivery05And06WindowGapArchiveAndSlowReceiver();
    TestDelivery07And08CursorsAndCrossDomainBridge();
    TestCumulativeAckPersistenceAndWatermarkPreservation();

    std::printf("Subscription delivery and recovery contract checks: %u/%u passed\n",
                g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
