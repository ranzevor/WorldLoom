#include <worldloom/kernel/world_persistence.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace {

using worldloom::core::ErrorCode;
using worldloom::core::f64;
using worldloom::core::i64;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::core::u8;
using worldloom::kernel::ActionEvaluation;
using worldloom::kernel::ActionId;
using worldloom::kernel::ActionReceipt;
using worldloom::kernel::ActionRequest;
using worldloom::kernel::ActionSnapshot;
using worldloom::kernel::ActionState;
using worldloom::kernel::CheckpointPersistReceipt;
using worldloom::kernel::MutationOp;
using worldloom::kernel::PersistentIdentity;
using worldloom::kernel::PropertyValue;
using worldloom::kernel::PropertyValueKind;
using worldloom::kernel::Revision;
using worldloom::kernel::RelationAttributeDefinition;
using worldloom::kernel::RelationDefinitionSource;
using worldloom::kernel::RelationEffectKind;
using worldloom::kernel::RelationEndpoint;
using worldloom::kernel::RelationFactSpec;
using worldloom::kernel::RelationIdentity;
using worldloom::kernel::RelationOptions;
using worldloom::kernel::RelationQueryStatus;
using worldloom::kernel::RelationRoleDefinition;
using worldloom::kernel::RelationTypeDefinition;
using worldloom::kernel::RuleDefinition;
using worldloom::kernel::RuleId;
using worldloom::kernel::StateMutation;
using worldloom::kernel::WorldAddress;
using worldloom::kernel::WorldCheckpoint;
using worldloom::kernel::WorldCheckpointCodec;
using worldloom::kernel::WorldCheckpointStreamCodec;
using worldloom::kernel::WorldDeltaAppendReceipt;
using worldloom::kernel::WorldDeltaJournal;
using worldloom::kernel::WorldDeltaJournalOptions;
using worldloom::kernel::WorldDeltaRecoveryReport;
using worldloom::kernel::WorldForkSeed;
using worldloom::kernel::WorldPersistenceCoordinator;
using worldloom::kernel::WorldRuntime;
using worldloom::kernel::WorldRuntimeProfile;
using worldloom::kernel::WorldStateDelta;
using worldloom::kernel::WorldStreamCodecOptions;
using worldloom::kernel::WorldStreamWriteStats;
using worldloom::kernel::WorldTime;

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, message);
    }
}

void Require(bool condition, const char* message) {
    Check(condition, message);
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class TempDirGuard {
public:
    explicit TempDirGuard(const std::string& name)
        : path_(std::filesystem::temp_directory_path() / ("worldloom_m2p_" + name)) {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
        Require(!ec, "create temp directory for persistence tests");
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }
    [[nodiscard]] std::string Str() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

// Non-seekable streambuf that exposes bounded chunks and counts any seek attempts.
class NonSeekableInputStreambuf final : public std::streambuf {
public:
    NonSeekableInputStreambuf(const std::string& data, std::size_t step_bytes)
        : data_(data), step_bytes_(std::max<std::size_t>(1, step_bytes)) {}

    [[nodiscard]] u64 SeekAttempts() const noexcept { return seek_attempts_; }
    [[nodiscard]] std::size_t Consumed() const noexcept { return offset_; }

protected:
    int_type underflow() override {
        if (gptr() < egptr()) {
            return traits_type::to_int_type(*gptr());
        }
        if (offset_ >= data_.size()) {
            return traits_type::eof();
        }
        const std::size_t chunk = std::min(step_bytes_, data_.size() - offset_);
        std::memcpy(buffer_.data(), data_.data() + offset_, chunk);
        offset_ += chunk;
        setg(buffer_.data(), buffer_.data(), buffer_.data() + chunk);
        return traits_type::to_int_type(*gptr());
    }

    pos_type seekoff(off_type, std::ios_base::seekdir, std::ios_base::openmode) override {
        ++seek_attempts_;
        return pos_type(off_type(-1));
    }

    pos_type seekpos(pos_type, std::ios_base::openmode) override {
        ++seek_attempts_;
        return pos_type(off_type(-1));
    }

private:
    const std::string& data_;
    std::size_t step_bytes_;
    std::size_t offset_ = 0;
    u64 seek_attempts_ = 0;
    std::array<char, 256> buffer_{};
};

constexpr u32 kEnergyField = 1;
constexpr u32 kLabelField = 2;
constexpr u32 kCounterField = 3;
constexpr RuleId kInstantRule = 10;
constexpr RuleId kLongRule = 20;

struct RuleCounters {
    u64 instant_calls = 0;
    u64 long_calls = 0;
};

void BindScalarRules(WorldRuntime& runtime, RuleCounters* counters = nullptr) {
    Require(runtime.RegisterRule(kInstantRule, [counters](const ActionSnapshot& snapshot) {
        if (counters) ++counters->instant_calls;
        ActionEvaluation eval;
        eval.state = ActionState::COMPLETED;
        eval.mutations.push_back({snapshot.request.actor, kCounterField, MutationOp::ADD, PropertyValue(i64{1})});
        return eval;
    }) == ErrorCode::SUCCESS, "register scalar instant rule");

    Require(runtime.RegisterRule(kLongRule, [counters](const ActionSnapshot& snapshot) {
        if (counters) ++counters->long_calls;
        ActionEvaluation eval;
        eval.state = snapshot.request.requested_state == ActionState::PROPOSED
            ? ActionState::PREPARED
            : snapshot.request.requested_state;
        if (eval.state == ActionState::PREPARED) {
            eval.reservation_mutations.push_back(
                {snapshot.request.actor, kEnergyField, MutationOp::ADD, PropertyValue(i64{-3})});
        } else if (eval.state == ActionState::COMPLETED) {
            eval.mutations.push_back(
                {snapshot.request.target.IsValid() ? snapshot.request.target : snapshot.request.actor,
                 kCounterField, MutationOp::ADD, PropertyValue(i64{5})});
        }
        return eval;
    }) == ErrorCode::SUCCESS, "register scalar long rule");
}

RelationOptions MakeRelationOptions() {
    RelationOptions options;
    options.limits.schema_version = 1;
    options.limits.source = RelationDefinitionSource{"m2p-limits", 1, 9001};
    options.limits.max_type_declarations = 16;
    options.limits.max_roles_per_type = 8;
    options.limits.max_facts = 1024;
    options.limits.max_endpoints_per_fact = 8;
    options.limits.max_attributes_per_fact = 16;
    options.limits.max_effects_per_settlement = 16;

    RelationTypeDefinition link_type;
    link_type.key = {100, 1};
    link_type.meaning = "possession";
    link_type.source = RelationDefinitionSource{"m2p-link-type", 1, 9002};
    link_type.roles = {
        RelationRoleDefinition{1, "owner", 1, 1, false},
        RelationRoleDefinition{2, "item", 1, 1, true}
    };
    link_type.attributes.emplace(1, RelationAttributeDefinition{1, PropertyValueKind::SIGNED_INTEGER, false, "priority", "tier"});
    options.types.emplace(link_type.key, link_type);
    return options;
}

void BindRelationRules(WorldRuntime& runtime) {
    constexpr RuleId kRelCreateRule = 31;
    constexpr RuleId kRelCloseRule = 32;
    constexpr RuleId kRelLongRule = 33;

    RuleDefinition create_rule;
    create_rule.source = {"m2p-rel-create", 1, 701};
    create_rule.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation eval;
        eval.state = ActionState::COMPLETED;
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.endpoints = {
            RelationEndpoint{1, snapshot.request.actor},
            RelationEndpoint{2, snapshot.request.target}
        };
        spec.attributes.emplace(1, PropertyValue(i64{42}));
        spec.begin = snapshot.request.at_time.value_or(0);
        eval.relation_effects.push_back({RelationEffectKind::CREATE, {}, std::move(spec)});
        return eval;
    };
    Require(runtime.RegisterRuleSet(kRelCreateRule, create_rule) == ErrorCode::SUCCESS, "bind relation create rule");

    RuleDefinition close_rule;
    close_rule.source = {"m2p-rel-close", 1, 702};
    close_rule.evaluator = [](const ActionSnapshot&) {
        ActionEvaluation eval;
        eval.state = ActionState::COMPLETED;
        eval.relation_effects.push_back({RelationEffectKind::CLOSE, RelationIdentity{1}, {}});
        return eval;
    };
    Require(runtime.RegisterRuleSet(kRelCloseRule, close_rule) == ErrorCode::SUCCESS, "bind relation close rule");

    RuleDefinition long_rule;
    long_rule.source = {"m2p-rel-long", 1, 703};
    long_rule.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation eval;
        eval.state = snapshot.request.requested_state == ActionState::PROPOSED
            ? ActionState::PREPARED
            : snapshot.request.requested_state;
        if (eval.state == ActionState::PREPARED) {
            eval.reservation_mutations.push_back(
                {snapshot.request.actor, kEnergyField, MutationOp::ADD, PropertyValue(i64{-2})});
        } else if (eval.state == ActionState::COMPLETED) {
            RelationFactSpec spec;
            spec.type = {100, 1};
            spec.endpoints = {
                RelationEndpoint{1, snapshot.request.actor},
                RelationEndpoint{2, snapshot.request.target}
            };
            spec.begin = snapshot.request.at_time.value_or(0);
            eval.relation_effects.push_back({RelationEffectKind::CREATE, {}, std::move(spec)});
        }
        return eval;
    };
    Require(runtime.RegisterRuleSet(kRelLongRule, long_rule) == ErrorCode::SUCCESS, "bind relation long rule");
}

void SeedPartitionedWorld(WorldRuntime& runtime, std::size_t entity_count, std::size_t partition_count) {
    for (std::size_t i = 0; i < entity_count; ++i) {
        const PersistentIdentity id{static_cast<u64>(i + 1)};
        const u64 part_id = static_cast<u64>((i % partition_count) + 1);
        std::map<u32, PropertyValue> props;
        props.emplace(kEnergyField, PropertyValue(i64{100 + static_cast<i64>(i % 17)}));
        props.emplace(kCounterField, PropertyValue(i64{static_cast<i64>(i)}));
        if (i % 4 == 0) {
            props.emplace(kLabelField, PropertyValue("entity_" + std::to_string(i)));
        }
        Require(runtime.CreateEntityInPartition({part_id}, id, props).Succeeded(),
                "seed partitioned entity");
    }
}

void TestStreamingChunkCodecAndBounds() {
    const WorldAddress address{.world_id = 501, .branch_id = 1};
    WorldRuntime source(address, 1, 10, 2, 3);
    BindScalarRules(source);
    SeedPartitionedWorld(source, 20'000, 1'000);

    const ActionRequest instant_req{address, {1}, {2}, kInstantRule, 1001, 0, 10, "step", 0, ActionState::PROPOSED};
    Require(source.SubmitAction(instant_req).Succeeded(), "seed instant action in streamed runtime");

    const ActionRequest long_req{address, {1}, {2}, kLongRule, 1002, 0, 10, "reserve", 0, ActionState::PREPARED};
    const ActionReceipt started = source.StartLongAction(long_req);
    Require(started.Succeeded(), "seed active long action in streamed runtime");

    const WorldCheckpoint expected = source.ExportCheckpoint();

    WorldStreamCodecOptions opts;
    opts.target_chunk_bytes = 4096;
    opts.max_frame_bytes = 64u * 1024u;
    WorldStreamWriteStats stats;
    std::ostringstream out(std::ios::binary);
    Require(WorldCheckpointStreamCodec::WriteToStream(expected, out, opts, &stats) == ErrorCode::SUCCESS,
            "write 20k-entity checkpoint to WLS2 stream");
    const std::string encoded_bytes = out.str();

    Check(stats.chunks_written > 10, "streaming WLS2 splits 20k entities across >10 chunks");
    Check(stats.total_bytes == encoded_bytes.size(), "recorded total_bytes matches emitted byte size");
    Check(stats.peak_chunk_bytes <= 8192, "peak chunk bytes stays tightly bounded well below total payload");
    Check(stats.peak_chunk_bytes * 10 < stats.total_bytes, "peak chunk is orders of magnitude smaller than full payload");

    // Restore over non-seekable streambuf with eofbit exceptions enabled and 17-byte reads.
    NonSeekableInputStreambuf non_seekable(encoded_bytes, 17);
    std::istream in_stream(&non_seekable);
    in_stream.exceptions(std::ios::badbit | std::ios::failbit | std::ios::eofbit);
    WorldCheckpoint decoded;
    std::string err;
    Require(WorldCheckpointStreamCodec::ReadFromStream(in_stream, &decoded, opts, &err) == ErrorCode::SUCCESS,
            "read WLS2 stream via non-seekable streambuf with eofbit exceptions");
    Check(non_seekable.SeekAttempts() == 0, "WLS2 streaming reader performs zero stream seeks");
    Check(decoded == expected, "streamed WLS2 decode preserves complete 20k-entity checkpoint");

    WorldRuntime restored(address, 1, 10, 2, 3);
    BindScalarRules(restored);
    Require(restored.RestoreCheckpoint(decoded) == ErrorCode::SUCCESS, "restore decoded WLS2 checkpoint into runtime");
    Check(restored.GetRevision() == source.GetRevision(), "restored revision matches source");
    Check(restored.ExportCheckpoint() == expected, "restored runtime matches source checkpoint");

    // Truncated stream rejection at multiple prefix lengths without altering target runtime.
    const auto target_before = restored.ExportCheckpoint();
    for (const std::size_t prefix_len : {std::size_t{0}, std::size_t{15}, std::size_t{40}, std::size_t{45}, encoded_bytes.size() - 1}) {
        const std::string truncated = encoded_bytes.substr(0, prefix_len);
        NonSeekableInputStreambuf trunc_buf(truncated, 13);
        std::istream trunc_stream(&trunc_buf);
        WorldCheckpoint scratch_cp;
        const ErrorCode trunc_code = WorldCheckpointStreamCodec::ReadFromStream(trunc_stream, &scratch_cp, opts);
        Check(trunc_code != ErrorCode::SUCCESS, "truncated WLS2 stream rejected cleanly");
    }
    Check(restored.ExportCheckpoint() == target_before, "rejected streams preserve existing runtime");

    // Bad chunk CRC rejection.
    {
        std::string bad_crc = encoded_bytes;
        bad_crc[40 + 16 + 3] ^= 0x40u;
        NonSeekableInputStreambuf crc_buf(bad_crc, 31);
        std::istream crc_stream(&crc_buf);
        WorldCheckpoint scratch_cp;
        Check(WorldCheckpointStreamCodec::ReadFromStream(crc_stream, &scratch_cp, opts) ==
                  ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
              "corrupted WLS2 chunk CRC returns ERR_WORLD_CHECKPOINT_INVALID");
    }

    // Forged huge frame_limit header rejected strictly within first 40B header before allocation.
    {
        std::string forged_header = encoded_bytes;
        // Bytes [16..19] hold frame_limit_u32 in WLS2 header (little-endian).
        const u32 huge_frame = 128u * 1024u * 1024u;
        forged_header[16] = static_cast<char>(huge_frame & 0xFFu);
        forged_header[17] = static_cast<char>((huge_frame >> 8) & 0xFFu);
        forged_header[18] = static_cast<char>((huge_frame >> 16) & 0xFFu);
        forged_header[19] = static_cast<char>((huge_frame >> 24) & 0xFFu);
        NonSeekableInputStreambuf huge_buf(forged_header, 40);
        std::istream huge_stream(&huge_buf);
        WorldCheckpoint scratch_cp;
        WorldStreamCodecOptions tight_opts = opts;
        tight_opts.max_frame_bytes = 64u * 1024u;
        Check(WorldCheckpointStreamCodec::ReadFromStream(huge_stream, &scratch_cp, tight_opts) ==
                  ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
              "forged oversized frame_limit rejected in header");
        Check(huge_buf.Consumed() <= worldloom::kernel::kWorldStreamHeaderBytes,
              "oversized header rejected before consuming body bytes");
    }

    // Atomic file save & restore + NUL path + empty path validation.
    {
        TempDirGuard tmp("stream_file");
        const std::string file_path = (tmp.Path() / "world.wls2").string();
        bool flushed = false;
        bool dir_synced = false;
        WorldStreamWriteStats file_stats;
        const CheckpointPersistReceipt saved = WorldCheckpointStreamCodec::SaveRuntimeToFile(
            source, file_path, opts, &file_stats,
            [&](std::string*) { flushed = true; return true; },
            [&](const std::string&, std::string*) { dir_synced = true; return true; });
        Check(saved.Succeeded() && saved.synced_file && saved.synced_dir && flushed && dir_synced,
              "SaveRuntimeToFile performs atomic replace with file flush and dir sync");
        Check(saved.bytes == stats.total_bytes && file_stats.chunks_written == stats.chunks_written,
              "SaveRuntimeToFile writes identical chunked stream bytes");
        Check(!std::filesystem::exists(file_path + ".tmp"), "atomic save cleans temporary file");

        WorldRuntime file_restored(address, 1, 10, 2, 3);
        BindScalarRules(file_restored);
        Require(WorldCheckpointStreamCodec::RestoreRuntimeFromFile(file_restored, file_path, opts) ==
                    ErrorCode::SUCCESS,
                "RestoreRuntimeFromFile restores 20k runtime cleanly");
        Check(file_restored.ExportCheckpoint() == expected, "RestoreRuntimeFromFile matches source checkpoint");

        const CheckpointPersistReceipt empty_path = WorldCheckpointStreamCodec::SaveRuntimeToFile(source, "");
        Check(empty_path.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && !empty_path.persisted,
              "SaveRuntimeToFile rejects empty path");
        std::string nul_path = file_path;
        nul_path.push_back('\0');
        nul_path += "tail";
        const CheckpointPersistReceipt nul_saved = WorldCheckpointStreamCodec::SaveRuntimeToFile(source, nul_path);
        Check(nul_saved.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && !nul_saved.persisted,
              "SaveRuntimeToFile rejects NUL-containing path");
        Check(WorldCheckpointStreamCodec::RestoreRuntimeFromFile(file_restored, nul_path) ==
                  ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
              "RestoreRuntimeFromFile rejects NUL-containing path");
    }

    // RELATIONS profile + BranchOrigin + PublicationOrigin streaming round-trip.
    {
        const WorldAddress root_addr{.world_id = 601, .branch_id = 1};
        WorldRuntime rel_root(root_addr, 2, 1, 1, 1, MakeRelationOptions());
        BindRelationRules(rel_root);
        Require(rel_root.CreateEntity({1}, {{kEnergyField, PropertyValue(i64{50})}}).Succeeded(),
                "create relation owner entity");
        Require(rel_root.CreateEntity({2}, {{kEnergyField, PropertyValue(i64{10})}}).Succeeded(),
                "create relation item entity");
        Require(rel_root.SubmitAction({root_addr, {1}, {2}, 31, 5001, 0, 1, "link", 0, ActionState::PROPOSED}).Succeeded(),
                "create relation fact 1");
        const ActionReceipt rel_long = rel_root.StartLongAction(
            {root_addr, {1}, {2}, 33, 5002, 0, 2, "hold", 0, ActionState::PREPARED});
        Require(rel_long.Succeeded(), "start relation long action");
        Require(rel_root.AdvanceLongAction(rel_long.action_id, ActionState::RUNNING, 2, 5003).Succeeded(),
                "advance relation long action");

        WorldForkSeed seed;
        Require(rel_root.CaptureForkSeed(&seed) == ErrorCode::SUCCESS, "capture relations fork seed");
        std::unique_ptr<WorldRuntime> branch;
        const WorldAddress child_addr{.world_id = 601, .branch_id = 2};
        Require(rel_root.CloneForBranch(child_addr, seed, &branch) == ErrorCode::SUCCESS,
                "clone branched RELATIONS runtime");
        Require(branch->SubmitAction({child_addr, {1}, {2}, 32, 5004, 0, 3, "unlink", 0, ActionState::PROPOSED}).Succeeded(),
                "close relation fact 1 on branched runtime");

        const WorldCheckpoint rel_cp = branch->ExportCheckpoint();
        Require(rel_cp.profile == WorldRuntimeProfile::RELATIONS &&
                    rel_cp.branch.IsPresent() && !rel_cp.branch.Get()->forks.empty() &&
                    rel_cp.relations.IsPresent() && rel_cp.relations.Get()->facts.at({1}).closed.has_value(),
                "branched RELATIONS checkpoint carries BranchOrigin, PublicationOrigin, and closed fact");

        std::ostringstream rel_out(std::ios::binary);
        Require(WorldCheckpointStreamCodec::WriteToStream(rel_cp, rel_out, opts) == ErrorCode::SUCCESS,
                "stream RELATIONS checkpoint to WLS2");
        const std::string rel_bytes = rel_out.str();
        NonSeekableInputStreambuf rel_buf(rel_bytes, 29);
        std::istream rel_in(&rel_buf);
        WorldCheckpoint rel_decoded;
        Require(WorldCheckpointStreamCodec::ReadFromStream(rel_in, &rel_decoded, opts) == ErrorCode::SUCCESS,
                "decode RELATIONS checkpoint from WLS2 stream");
        Check(rel_decoded == rel_cp,
              "WLS2 round-trip preserves RELATIONS PublicationOrigin and BranchOriginSection exactly");
    }
}

void TestSegmentedDeltaJournalAndRecovery() {
    TempDirGuard tmp("delta_journal");
    const std::string dir = tmp.Str();

    const WorldAddress address{.world_id = 701, .branch_id = 1};
    WorldRuntime runtime(address, 1, 0, 1, 1);
    RuleCounters counters;
    BindScalarRules(runtime, &counters);
    SeedPartitionedWorld(runtime, 5'000, 250);

    // Seed an active long action before incremental deltas.
    const ActionReceipt started = runtime.StartLongAction(
        {address, {1}, {2}, kLongRule, 7001, 0, 1, "reserve", 0, ActionState::PREPARED});
    Require(started.Succeeded(), "start long action for delta journal test");

    const WorldCheckpoint base_cp = runtime.ExportCheckpoint();
    const std::string base_path = (tmp.Path() / "base.wls2").string();
    WorldStreamWriteStats base_stats;
    Require(WorldCheckpointStreamCodec::SaveRuntimeToFile(runtime, base_path, {}, &base_stats).Succeeded(),
            "save base.wls2 checkpoint");

    std::vector<u8> base_frame;
    Require(WorldDeltaJournal::EncodeBaseFrame(base_cp, 1, &base_frame) == ErrorCode::SUCCESS,
            "encode WLD2 base frame");

    // Mutate single entity + submit incremental actions over 12 delta steps with rotation every 4 frames.
    const WorldDeltaJournalOptions opts{
        .max_segment_bytes = 256u * 1024u,
        .max_frames_per_segment = 4,
        .max_total_bytes = 64ull * 1024ull * 1024ull,
        .max_frames = 1024,
        .truncate_short_tail_on_recover = true,
        .truncate_torn_tail_on_recover = false
    };

    WorldCheckpoint prev_cp = base_cp;
    std::vector<u8> last_frame;
    u64 rotated_count = 0;
    for (u64 step = 1; step <= 12; ++step) {
        const ActionRequest step_req{
            address,
            {static_cast<u64>((step % 50) + 1)},
            {2},
            kInstantRule,
            7100 + step,
            0,
            static_cast<WorldTime>(step),
            "inc",
            0,
            ActionState::PROPOSED};
        Require(runtime.SubmitAction(step_req).Succeeded(), "apply incremental action");

        const WorldCheckpoint next_cp = runtime.ExportCheckpoint();
        WorldStateDelta delta;
        Require(WorldDeltaJournal::ComputeDelta(prev_cp, next_cp, &delta) == ErrorCode::SUCCESS,
                "compute delta over 5000-entity world");

        WorldCheckpoint applied(prev_cp);
        Require(WorldDeltaJournal::ApplyDelta(&applied, delta) == ErrorCode::SUCCESS,
                "apply computed delta in memory");
        Check(applied == next_cp, "ApplyDelta reproduces exact post-action checkpoint");

        std::vector<u8> delta_frame;
        Require(WorldDeltaJournal::EncodeDeltaFrame(delta, step, &delta_frame) == ErrorCode::SUCCESS,
                "encode incremental WLD2 delta frame");
        if (step == 1) {
            Check(delta_frame.size() * 20 < base_frame.size(),
                  "single-action delta frame is <5% of 5000-entity base frame size");
        }

        const WorldDeltaAppendReceipt appended = WorldDeltaJournal::AppendFrameToDirectory(dir, delta_frame, opts);
        Require(appended.Succeeded() && appended.appended && !appended.duplicate_ignored,
                "append incremental delta frame to journal directory");
        if (appended.rotated_segment) ++rotated_count;

        last_frame = std::move(delta_frame);
        prev_cp = next_cp;
    }

    const auto segments = WorldDeltaJournal::ListSegmentPaths(dir);
    Check(segments.size() == 3, "12 frames with max_frames_per_segment=4 rotate into 3 segments");
    Check(rotated_count == 2, "2 segment rotations recorded across frames 5 and 9");

    // Duplicate retry idempotency: re-appending the final frame must be a no-op.
    {
        const u64 tail_size_before = std::filesystem::file_size(segments.back());
        const WorldDeltaAppendReceipt dup = WorldDeltaJournal::AppendFrameToDirectory(dir, last_frame, opts);
        Check(dup.Succeeded() && dup.duplicate_ignored && !dup.appended,
              "duplicate frame retry succeeds with duplicate_ignored=true");
        Check(std::filesystem::file_size(segments.back()) == tail_size_before,
              "duplicate retry leaves segment bytes untouched");
    }

    const WorldCheckpoint expected_final = runtime.ExportCheckpoint();
    const u64 clean_tail_size = std::filesystem::file_size(segments.back());

    // Case A: 7-byte short-write tail on final segment -> truncated cleanly & full state + cache restored.
    {
        {
            std::ofstream tail_out(segments.back(), std::ios::binary | std::ios::app);
            const std::array<u8, 7> partial{0x57, 0x4C, 0x44, 0x32, 0x01, 0x02, 0x03};
            tail_out.write(reinterpret_cast<const char*>(partial.data()), partial.size());
        }
        WorldRuntime recovered(address, 1, 0, 1, 1);
        RuleCounters recovered_counters;
        BindScalarRules(recovered, &recovered_counters);
        WorldDeltaRecoveryReport report;
        Require(WorldDeltaJournal::RecoverAndRestore(dir, recovered, &report, opts) == ErrorCode::SUCCESS,
                "recover across 3 segments with 7-byte short-write tail");
        Check(report.used_base_checkpoint && report.base_checkpoint_revision == base_cp.revision,
              "recovery uses base.wls2 checkpoint");
        Check(report.frames_replayed == 12 && report.segments_scanned == 3,
              "recovery replays all 12 frames across 3 segments");
        Check(report.had_short_write_tail && report.truncated_bytes == 7,
              "recovery reports and truncates 7-byte short-write tail");
        Check(std::filesystem::file_size(segments.back()) == clean_tail_size,
              "short-write tail physically truncated back to last valid frame boundary");
        Check(recovered.ExportCheckpoint() == expected_final,
              "recovered checkpoint preserves full 5k entities, active long action, reservations, and receipts");

        // Cached request_id replay must return original receipt without re-running rules.
        const ActionRequest cached_req{
            address, {2}, {2}, kInstantRule, 7101, 0, 1, "inc", 0, ActionState::PROPOSED};
        const u64 calls_before = recovered_counters.instant_calls;
        const ActionReceipt replayed = recovered.SubmitAction(cached_req);
        Check(replayed == expected_final.receipts.at(7101).receipt,
              "recovered runtime returns exact cached receipt for request_id=7101");
        Check(recovered_counters.instant_calls == calls_before,
              "cached request_id replay does not re-execute rule");
        Check(recovered.ExportCheckpoint() == expected_final,
              "cached replay keeps recovered boundary immutable");
    }

    // Case B: valid header declaring payload_bytes=200 with only 30 payload bytes at tail.
    {
        std::vector<u8> short_payload_frame(64 + 30, 0);
        // Copy magic + schema + kind from valid header, mutate payload_bytes=200 & recompute header CRC.
        std::copy_n(last_frame.begin(), 64, short_payload_frame.begin());
        const u64 fake_payload_bytes = 200;
        for (unsigned b = 0; b < 8; ++b) {
            short_payload_frame[40 + b] = static_cast<u8>(fake_payload_bytes >> (b * 8));
        }
        // Recompute FNV-1a header CRC at [56..63] over [0..55].
        u64 hcrc = 14695981039346656037ull;
        for (std::size_t i = 0; i < 56; ++i) {
            hcrc ^= short_payload_frame[i];
            hcrc *= 1099511628211ull;
        }
        for (unsigned b = 0; b < 8; ++b) {
            short_payload_frame[56 + b] = static_cast<u8>(hcrc >> (b * 8));
        }
        {
            std::ofstream tail_out(segments.back(), std::ios::binary | std::ios::app);
            tail_out.write(reinterpret_cast<const char*>(short_payload_frame.data()),
                           static_cast<std::streamsize>(short_payload_frame.size()));
        }
        WorldRuntime recovered(address, 1, 0, 1, 1);
        BindScalarRules(recovered);
        WorldDeltaRecoveryReport report;
        Require(WorldDeltaJournal::RecoverAndRestore(dir, recovered, &report, opts) == ErrorCode::SUCCESS,
                "recover short-payload frame tail");
        Check(report.had_short_write_tail && report.truncated_bytes == 94 &&
                  report.frames_replayed == 12 && recovered.ExportCheckpoint() == expected_final,
              "header+short-payload tail truncated cleanly");
    }

    // Case C: torn final frame payload (checksum mismatch) -> rejected by default, truncated if opted in.
    {
        std::vector<u8> orig_seg3;
        {
            std::ifstream seg_in(segments.back(), std::ios::binary);
            orig_seg3.assign(std::istreambuf_iterator<char>(seg_in), std::istreambuf_iterator<char>());
        }
        std::vector<u8> torn_seg3 = orig_seg3;
        torn_seg3.back() ^= 0x55u;
        {
            std::ofstream seg_out(segments.back(), std::ios::binary | std::ios::trunc);
            seg_out.write(reinterpret_cast<const char*>(torn_seg3.data()), static_cast<std::streamsize>(torn_seg3.size()));
        }

        WorldRuntime strict_target(address, 1, 0, 1, 1);
        BindScalarRules(strict_target);
        Check(WorldDeltaJournal::RecoverAndRestore(dir, strict_target, nullptr, opts) ==
                  ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
              "torn final frame rejected when truncate_torn_tail_on_recover=false");

        WorldDeltaJournalOptions torn_opts = opts;
        torn_opts.truncate_torn_tail_on_recover = true;
        WorldRuntime lenient_target(address, 1, 0, 1, 1);
        BindScalarRules(lenient_target);
        WorldDeltaRecoveryReport torn_report;
        Require(WorldDeltaJournal::RecoverAndRestore(dir, lenient_target, &torn_report, torn_opts) ==
                    ErrorCode::SUCCESS,
                "torn final frame recovers to prior valid frame when truncate_torn_tail_on_recover=true");
        Check(torn_report.had_torn_tail && torn_report.frames_replayed == 11 &&
                  lenient_target.GetRevision() == expected_final.revision - 1,
              "torn-tail recovery stops strictly at frame 11");

        // Restore valid frame 12 onto segment 3 before Case D.
        const WorldDeltaAppendReceipt reappended = WorldDeltaJournal::AppendFrameToDirectory(dir, last_frame, opts);
        Require(reappended.Succeeded(), "restore frame 12 for mid-stream corruption test");
    }

    // Case D: mid-stream corruption in seg-00000001.wld2 must ALWAYS fail hard even with truncate flags true.
    {
        std::vector<u8> seg1;
        {
            std::ifstream seg_in(segments.front(), std::ios::binary);
            seg1.assign(std::istreambuf_iterator<char>(seg_in), std::istreambuf_iterator<char>());
        }
        Require(seg1.size() > 80, "segment 1 contains complete frames");
        seg1[70] ^= 0xFFu; // corrupt inside frame 1 payload of non-final segment
        {
            std::ofstream seg_out(segments.front(), std::ios::binary | std::ios::trunc);
            seg_out.write(reinterpret_cast<const char*>(seg1.data()), static_cast<std::streamsize>(seg1.size()));
        }

        WorldDeltaJournalOptions permissive = opts;
        permissive.truncate_short_tail_on_recover = true;
        permissive.truncate_torn_tail_on_recover = true;
        WorldRuntime corrupted_target(address, 1, 0, 1, 1);
        BindScalarRules(corrupted_target);
        Check(WorldDeltaJournal::RecoverAndRestore(dir, corrupted_target, nullptr, permissive) ==
                  ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
              "mid-stream corruption in non-final segment is strictly rejected even with truncate flags");
    }

    // RELATIONS profile delta round-trip preserving PublicationOrigin & BranchOriginState.
    {
        TempDirGuard rel_tmp("rel_delta");
        const WorldAddress root_addr{.world_id = 801, .branch_id = 1};
        WorldRuntime rel_root(root_addr, 2, 1, 1, 1, MakeRelationOptions());
        BindRelationRules(rel_root);
        Require(rel_root.CreateEntity({1}, {{kEnergyField, PropertyValue(i64{50})}}).Succeeded(), "rel delta entity 1");
        Require(rel_root.CreateEntity({2}, {{kEnergyField, PropertyValue(i64{10})}}).Succeeded(), "rel delta entity 2");
        Require(rel_root.SubmitAction({root_addr, {1}, {2}, 31, 8001, 0, 1, "link", 0, ActionState::PROPOSED}).Succeeded(),
                "rel delta create fact 1");

        WorldForkSeed seed;
        Require(rel_root.CaptureForkSeed(&seed) == ErrorCode::SUCCESS, "capture rel delta fork seed");
        std::unique_ptr<WorldRuntime> branch;
        const WorldAddress branch_addr{.world_id = 801, .branch_id = 2};
        Require(rel_root.CloneForBranch(branch_addr, seed, &branch) == ErrorCode::SUCCESS,
                "clone branch for rel delta");

        const WorldCheckpoint rel_before = branch->ExportCheckpoint();
        Require(WorldCheckpointStreamCodec::SaveRuntimeToFile(
                    *branch, (rel_tmp.Path() / "base.wls2").string()).Succeeded(),
                "save RELATIONS base.wls2");

        // Close fact 1 and start long action reserving energy, plus finish a second link in another step.
        Require(branch->SubmitAction({branch_addr, {1}, {2}, 32, 8002, 0, 2, "unlink", 0, ActionState::PROPOSED}).Succeeded(),
                "rel delta close fact 1");
        const ActionReceipt rel_long = branch->StartLongAction(
            {branch_addr, {1}, {2}, 33, 8003, 0, 2, "hold", 0, ActionState::PREPARED});
        Require(rel_long.Succeeded(), "rel delta start long action");
        const WorldCheckpoint rel_after = branch->ExportCheckpoint();

        WorldStateDelta rel_delta;
        Require(WorldDeltaJournal::ComputeDelta(rel_before, rel_after, &rel_delta) == ErrorCode::SUCCESS,
                "compute RELATIONS delta");
        std::vector<u8> rel_frame;
        Require(WorldDeltaJournal::EncodeDeltaFrame(rel_delta, 1, &rel_frame) == ErrorCode::SUCCESS,
                "encode RELATIONS delta frame");
        Require(WorldDeltaJournal::AppendFrameToDirectory(rel_tmp.Str(), rel_frame, opts).Succeeded(),
                "append RELATIONS delta frame");

        WorldRuntime rel_recovered(branch_addr, 2, 1, 1, 1, MakeRelationOptions());
        BindRelationRules(rel_recovered);
        WorldDeltaRecoveryReport rel_report;
        Require(WorldDeltaJournal::RecoverAndRestore(rel_tmp.Str(), rel_recovered, &rel_report, opts) ==
                    ErrorCode::SUCCESS,
                "recover RELATIONS runtime from base + WLD2 delta");
        Check(rel_report.frames_replayed == 1 && rel_recovered.ExportCheckpoint() == rel_after,
              "RELATIONS delta recovery preserves PublicationOrigin, closed fact, long reservation, and BranchOrigin");
        const auto rel_id = rel_recovered.ResolveRelationIdentity({1});
        Check(rel_id.has_value() &&
                  rel_recovered.GetRelation(*rel_id, 1).status == RelationQueryStatus::ACTIVE &&
                  rel_recovered.GetRelation(*rel_id, 2).status == RelationQueryStatus::INACTIVE,
              "recovered RELATIONS query reflects half-open closed interval");
    }
}

void TestPersistenceCoordinatorRecoveryAndFailureHandling() {
    TempDirGuard tmp("coordinator");
    const std::string dir = tmp.Str();

    const WorldAddress address{.world_id = 901, .branch_id = 1};
    WorldRuntime runtime(address, 1, 0, 1, 1);
    RuleCounters counters;
    BindScalarRules(runtime, &counters);
    Require(runtime.CreateEntity({7}, {{kEnergyField, PropertyValue(i64{20})}, {kCounterField, PropertyValue(i64{0})}})
                .Succeeded(),
            "create coordinator entity 7");
    Require(runtime.CreateEntity({8}, {{kEnergyField, PropertyValue(i64{5})}, {kCounterField, PropertyValue(i64{0})}})
                .Succeeded(),
            "create coordinator entity 8");

    WorldDeltaJournalOptions delta_opts;
    delta_opts.max_frames_per_segment = 2;
    WorldPersistenceCoordinator coordinator(dir, delta_opts);
    Require(coordinator.Initialize(runtime) == ErrorCode::SUCCESS, "initialize persistence coordinator");
    Check(coordinator.AdoptedRevision() == runtime.GetRevision() &&
              coordinator.DurableRevision() == runtime.GetRevision() &&
              !coordinator.HasUnpersistedChanges(),
          "initialized coordinator aligns adopted and durable revisions");

    const Revision initial_durable_rev = coordinator.DurableRevision();
    const WorldCheckpoint durable_before_actions = runtime.ExportCheckpoint();

    // Adopt in-memory long action reserving -3 energy on entity 7, then transition to RUNNING.
    const ActionRequest start_req{address, {7}, {8}, kLongRule, 9001, 0, 1, "reserve", 0, ActionState::PREPARED};
    const ActionReceipt started = runtime.StartLongAction(start_req);
    Require(started.Succeeded(), "start in-memory long action reserving -3");
    const ActionReceipt running = runtime.AdvanceLongAction(started.action_id, ActionState::RUNNING, 2, 9002);
    Require(running.Succeeded(), "advance in-memory long action to RUNNING");

    const WorldCheckpoint expected_adopted = runtime.ExportCheckpoint();
    Require(std::get<i64>(expected_adopted.entities.at({7}).fields.at(kEnergyField).StorageValue()) == 17,
            "in-memory reservation deducts 3 energy (20 -> 17)");

    // Inject frame write failure on post-adoption save.
    coordinator.SetFailureHooks([](std::span<const u8>) {
        return ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
    });
    Check(coordinator.SyncAdoptedState(runtime) == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
          "SyncAdoptedState reports injected write failure");
    Check(coordinator.HasUnpersistedChanges() &&
              coordinator.AdoptedRevision() == expected_adopted.revision &&
              coordinator.DurableRevision() == initial_durable_rev &&
              coordinator.PendingSaveFailures() == 1 &&
              coordinator.LastError() == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
          "post-adoption failure records unpersisted changes and keeps prior durable revision");
    Check(runtime.ExportCheckpoint() == expected_adopted,
          "save failure keeps in-memory adopted state, long action, and reservations intact");

    // Crash recovery BEFORE write hits disk should recover strictly the prior durable revision cleanly.
    {
        WorldRuntime pre_retry_recovered(address, 1, 0, 1, 1);
        BindScalarRules(pre_retry_recovered);
        WorldDeltaRecoveryReport report;
        Require(WorldDeltaJournal::RecoverAndRestore(dir, pre_retry_recovered, &report, delta_opts) ==
                    ErrorCode::SUCCESS,
                "recover prior durable state before RetryPendingSave");
        Check(pre_retry_recovered.GetRevision() == initial_durable_rev &&
                  pre_retry_recovered.ExportCheckpoint() == durable_before_actions,
              "pre-retry disk recovery exposes exact last durable revision");
    }

    // Inject flush sync failure (frame written un-synced -> sync failure retained).
    coordinator.SetFailureHooks({}, [](std::string*) { return false; });
    Check(coordinator.SyncAdoptedState(runtime) == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED,
          "SyncAdoptedState reports flush sync failure");
    Check(coordinator.PendingSaveFailures() == 2 &&
              coordinator.HasUnpersistedChanges() &&
              coordinator.DurableRevision() == initial_durable_rev,
          "second save failure increments pending failure count without advancing durable revision");

    // Recover failure hooks (track flush & dir sync) & retry pending save WITHOUT re-running rules or altering revision.
    bool retry_flushed = false;
    bool retry_dir_synced = false;
    coordinator.SetFailureHooks(
        {},
        [&](std::string*) { retry_flushed = true; return true; },
        [&](const std::string&, std::string*) { retry_dir_synced = true; return true; });
    const u64 instant_calls_before = counters.instant_calls;
    const u64 long_calls_before = counters.long_calls;
    Require(coordinator.RetryPendingSave(runtime) == ErrorCode::SUCCESS,
            "RetryPendingSave succeeds cleanly after I/O recovery");
    Check(retry_flushed && retry_dir_synced,
          "RetryPendingSave genuinely flushes and dir-syncs previously un-synced segment frame");
    coordinator.SetFailureHooks();
    Check(counters.instant_calls == instant_calls_before && counters.long_calls == long_calls_before,
          "RetryPendingSave does not re-execute any rule evaluators");
    Check(runtime.GetRevision() == expected_adopted.revision &&
              runtime.ExportCheckpoint() == expected_adopted,
          "RetryPendingSave keeps runtime revision and adopted state exact");
    Check(!coordinator.HasUnpersistedChanges() &&
              coordinator.DurableRevision() == expected_adopted.revision &&
              coordinator.AdoptedRevision() == expected_adopted.revision &&
              coordinator.LastError() == ErrorCode::SUCCESS,
          "RetryPendingSave closes durable gap");

    // Crash-recover into a brand-new runtime and continue from RUNNING -> COMPLETED & replay cached request_ids.
    WorldRuntime crashed_restored(address, 1, 0, 1, 1);
    RuleCounters restored_counters;
    BindScalarRules(crashed_restored, &restored_counters);
    WorldDeltaRecoveryReport recovery_report;
    Require(coordinator.RecoverAndRestore(crashed_restored, &recovery_report) == ErrorCode::SUCCESS,
            "coordinator RecoverAndRestore restores adopted long action and reservations");
    Check(crashed_restored.ExportCheckpoint() == expected_adopted,
          "crashed_restored checkpoint matches adopted state identically");

    const u64 restored_long_before = restored_counters.long_calls;
    Check(crashed_restored.StartLongAction(start_req) == started,
          "recovered cached start request_id=9001 returns identical receipt");
    Check(crashed_restored.AdvanceLongAction(started.action_id, ActionState::RUNNING, 2, 9002) == running,
          "recovered cached advance request_id=9002 returns identical receipt");
    Check(restored_counters.long_calls == restored_long_before,
          "replaying recovered cached request_ids does not re-invoke rule");

    const ActionReceipt completed = crashed_restored.AdvanceLongAction(started.action_id, ActionState::COMPLETED, 5, 9003);
    Require(completed.Succeeded() && completed.state == ActionState::COMPLETED,
            "recovered RUNNING long action advances to COMPLETED cleanly");
    const auto after_complete = crashed_restored.ExportCheckpoint();
    Check(after_complete.active_actions.empty() &&
              std::get<i64>(after_complete.entities.at({8}).fields.at(kCounterField).StorageValue()) == 5,
          "completed long action after recovery releases active slot and commits completion effects");

    // Verify SyncAdoptedState + CompactBaseCheckpoint + subsequent delta continuity.
    Require(coordinator.SyncAdoptedState(crashed_restored) == ErrorCode::SUCCESS,
            "sync completed action after recovery");
    Require(crashed_restored.SubmitAction({address, {7}, {8}, kInstantRule, 9004, 0, 6, "tick", 0, ActionState::PROPOSED}).Succeeded(),
            "submit post-recovery instant action");
    Require(coordinator.SyncAdoptedState(crashed_restored) == ErrorCode::SUCCESS,
            "sync post-recovery instant action across segment rotation");
    Require(!WorldDeltaJournal::ListSegmentPaths(dir).empty(),
            "segment files exist before compaction");

    Require(coordinator.CompactBaseCheckpoint(crashed_restored) == ErrorCode::SUCCESS,
            "compact segments into base.wls2");
    Check(WorldDeltaJournal::ListSegmentPaths(dir).empty(),
          "CompactBaseCheckpoint removes old segment files after atomic base replacement");

    // Append another mutation after compaction and recover end-to-end.
    Require(crashed_restored.SubmitAction({address, {7}, {8}, kInstantRule, 9005, 0, 7, "post-compact", 0, ActionState::PROPOSED}).Succeeded(),
            "submit action after compaction");
    Require(coordinator.SyncAdoptedState(crashed_restored) == ErrorCode::SUCCESS,
            "sync delta after compaction");

    WorldRuntime post_compact_recovered(address, 1, 0, 1, 1);
    BindScalarRules(post_compact_recovered);
    WorldDeltaRecoveryReport compact_report;
    Require(WorldDeltaJournal::RecoverAndRestore(dir, post_compact_recovered, &compact_report, delta_opts) ==
                ErrorCode::SUCCESS,
            "recover from compacted base.wls2 plus subsequent delta");
    Check(compact_report.frames_replayed == 1 &&
              post_compact_recovered.ExportCheckpoint() == crashed_restored.ExportCheckpoint(),
          "compaction preserves exact continuity across subsequent delta recovery");
}

} // namespace

int main() {
    try {
        TestStreamingChunkCodecAndBounds();
        TestSegmentedDeltaJournalAndRecovery();
        TestPersistenceCoordinatorRecoveryAndFailureHandling();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "UNHANDLED EXCEPTION: %s\n", ex.what());
        return 2;
    }
    std::printf("world_persistence_streaming_and_recovery checks=%u failures=%u status=%s\n",
                g_checks, g_failures, g_failures ? "failed" : "passed");
    return g_failures ? 1 : 0;
}
