#include <worldloom/kernel/wal_persistence.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <exception>
#include <span>
#include <string>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace worldloom::kernel;
int checks = 0;
int failures = 0;

void Check(bool condition, const char* name) {
    ++checks;
    if (!condition) { ++failures; std::fprintf(stderr, "WAL consumer failed: %s\n", name); }
}

bool SamePatch(const AtomicComponentPatch& left, const AtomicComponentPatch& right) {
    return left.target_entity_idx == right.target_entity_idx && left.target_entity_gen == right.target_entity_gen &&
        left.component_type_id == right.component_type_id && left.field_offset == right.field_offset &&
        left.op_code == right.op_code && left.data_type == right.data_type && left.reserved_flags == right.reserved_flags &&
        std::memcmp(&left.payload_value, &right.payload_value, sizeof(left.payload_value)) == 0;
}

bool SamePatches(std::span<const AtomicComponentPatch> left, std::span<const AtomicComponentPatch> right) {
    if (left.size() != right.size()) return false;
    for (size_t index = 0; index < left.size(); ++index) if (!SamePatch(left[index], right[index])) return false;
    return true;
}

bool SameReceipt(const WalFinalizationReceipt& left, const WalFinalizationReceipt& right) {
    return left.last_error == right.last_error && left.confirmed_offset == right.confirmed_offset &&
        left.unconfirmed_bytes == right.unconfirmed_bytes && left.closed == right.closed &&
        left.discarded_unconfirmed == right.discarded_unconfirmed;
}

struct TemporaryDirectory {
    std::filesystem::path path;
    TemporaryDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto parent = std::filesystem::temp_directory_path();
        for (unsigned int attempt = 0; attempt < 64; ++attempt) {
            auto candidate = parent / ("worldloom-wal-kernel-consumer-" + std::to_string(stamp) + "-" + std::to_string(attempt));
            std::error_code error;
            if (std::filesystem::create_directory(candidate, error)) { path = std::move(candidate); return; }
            if (error) throw std::filesystem::filesystem_error("create consumer directory", candidate, error);
        }
        throw std::runtime_error("consumer directory collision limit");
    }
    ~TemporaryDirectory() {
        if (!path.empty()) { std::error_code error; std::filesystem::remove_all(path, error); }
    }
};

void CheckRecord(const ParsedWalRecord& record, u64 id, u64 revision, u64 timestamp,
                 std::span<const AtomicComponentPatch> expected) {
    const auto& header = record.header;
    Check(record.is_valid, "record valid");
    Check(header.magic == kWalMagicNumber && header.record_type == WalRecordType::WAL_REC_TX_COMMIT &&
          header.record_flags == 0 && header.transaction_id == id && header.world_revision == revision &&
          header.timestamp_utc_ns == timestamp && header.payload_bytes_len == expected.size_bytes() &&
          header.aligned_block_len == 4096 && header.reserved_padding == 0, "complete record header");
    Check(header.checksum_crc32 == ComputeWalRecordCRC32(header, record.payload), "record checksum field");
    Check(record.payload.size() == expected.size_bytes(), "record payload size");
    if (record.payload.size() == expected.size_bytes()) {
        for (size_t index = 0; index < expected.size(); ++index) {
            AtomicComponentPatch actual{};
            std::memcpy(&actual, record.payload.data() + index * sizeof(actual), sizeof(actual));
            Check(SamePatch(actual, expected[index]), "complete patch fields");
        }
    }
}

void Run() {
    TemporaryDirectory temporary;
    const auto filepath = (temporary.path / "state.wal").string();
    AtomicComponentPatch first{};
    first.target_entity_idx = 4; first.target_entity_gen = 9; first.component_type_id = 12; first.field_offset = 8;
    first.op_code = PatchOpCode::PATCH_OP_SET_RAW; first.data_type = PatchDataType::TYPE_U32; first.payload_value.val_u32 = 96;
    AtomicComponentPatch second{};
    second.target_entity_idx = 5; second.target_entity_gen = 10; second.component_type_id = 13; second.field_offset = 16;
    second.op_code = PatchOpCode::PATCH_OP_ADD_SCALAR; second.data_type = PatchDataType::TYPE_U64; second.payload_value.val_u64 = 200;
    AtomicComponentPatch third = first; third.target_entity_gen = 11; third.field_offset = 24; third.payload_value.val_u32 = 144;
    const std::array<AtomicComponentPatch, 2> first_tx{first, second};
    const std::array<AtomicComponentPatch, 1> second_tx{third};
    const std::array<AtomicComponentPatch, 3> all_patches{first, second, third};

    WalFinalizationReceipt finalized{};
    {
        WalWriter writer(&finalized);
        Check(writer.Open(filepath.c_str(), true) == ErrorCode::SUCCESS && writer.IsOpen(), "writer open");
        Check(writer.GetFileOffset() == 0 && writer.GetConfirmedOffset() == 0, "new file offsets");
        Check(writer.WriteTransaction(11, 41, first_tx, 424242) == ErrorCode::SUCCESS, "first nonempty transaction");
        Check(writer.GetFileOffset() == 4096 && writer.GetConfirmedOffset() == 0, "accepted transaction remains unconfirmed");
        Check(writer.WriteTransaction(12, 42, second_tx, 555888) == ErrorCode::SUCCESS, "second nonempty transaction");
        Check(writer.Flush() == ErrorCode::SUCCESS, "writer flush");
        Check(writer.GetFileOffset() == 8192 && writer.GetConfirmedOffset() == 8192, "sync confirmation offsets");
        Check(finalized.last_error == ErrorCode::SUCCESS && finalized.confirmed_offset == 8192 &&
              finalized.unconfirmed_bytes == 0 && !finalized.closed && !finalized.discarded_unconfirmed, "flush receipt fields");
        Check(std::filesystem::file_size(filepath) == 8192, "real file bytes");
        Check(writer.Finish() == ErrorCode::SUCCESS && !writer.IsOpen(), "writer finish");
        Check(writer.GetFileOffset() == 0 && writer.GetConfirmedOffset() == 8192, "finish keeps confirmation");
        Check(finalized.last_error == ErrorCode::SUCCESS && finalized.confirmed_offset == 8192 &&
              finalized.unconfirmed_bytes == 0 && finalized.closed && !finalized.discarded_unconfirmed, "finish receipt fields");
        const auto before_close = finalized;
        Check(writer.Close() == ErrorCode::SUCCESS && SameReceipt(finalized, before_close), "repeat close preserves receipt");
    }
    Check(finalized.confirmed_offset == 8192 && finalized.closed && finalized.unconfirmed_bytes == 0, "receipt survives writer");

    WalReader reader;
    Check(reader.Open(filepath.c_str()) == ErrorCode::SUCCESS && reader.GetFileSize() == 8192, "reader real file");
    ParsedWalRecord record;
    Check(reader.ReadNextRecord(record) == WalReadStatus::RECORD_OK && reader.GetReadCursor() == 4096, "reader first transaction");
    CheckRecord(record, 11, 41, 424242, first_tx);
    Check(reader.ReadNextRecord(record) == WalReadStatus::RECORD_OK && reader.GetReadCursor() == 8192, "reader second transaction");
    CheckRecord(record, 12, 42, 555888, second_tx);
    const auto saved_header = record.header;
    const auto saved_payload = record.payload;
    const auto* saved_address = record.payload.data();
    Check(reader.ReadNextRecord(record) == WalReadStatus::END_OF_FILE && reader.GetReadCursor() == 8192 &&
          record.is_valid && record.payload.data() == saved_address && record.payload == saved_payload &&
          std::memcmp(&record.header, &saved_header, sizeof(saved_header)) == 0, "EOF protects complete record");
    reader.Close();
    Check(reader.ReadNextRecord(record) == WalReadStatus::CLOSED && record.is_valid && record.payload.data() == saved_address &&
          record.payload == saved_payload && std::memcmp(&record.header, &saved_header, sizeof(saved_header)) == 0,
          "closed reader protects complete record");

    WalRecoveryOptions options;
    options.base_revision = 40; options.max_file_bytes = 8192; options.max_records = 2; options.max_patches = 3;
    std::vector<AtomicComponentPatch> replayed{second};
    auto recovered = WalRecoveryEngine::RecoverAndReplay(filepath.c_str(), replayed, options);
    Check(recovered.error_code == ErrorCode::SUCCESS && recovered.output_published && recovered.starting_revision == 40 &&
          recovered.recovered_revision == 42 && recovered.total_transactions_replayed == 2 && recovered.valid_bytes_processed == 8192 &&
          recovered.transactions_skipped == 0 && recovered.duplicates_skipped == 0 && SamePatches(replayed, all_patches),
          "recovery result and complete patches");
    options.base_revision = 41; options.checkpoint_byte_lsn = 4096;
    recovered = WalRecoveryEngine::RecoverAndReplay(filepath.c_str(), replayed, options);
    Check(recovered.error_code == ErrorCode::SUCCESS && recovered.output_published && recovered.starting_revision == 41 &&
          recovered.recovered_revision == 42 && recovered.total_transactions_replayed == 1 && recovered.valid_bytes_processed == 8192 &&
          recovered.transactions_skipped == 1 && recovered.duplicates_skipped == 0 && SamePatches(replayed, second_tx),
          "checkpoint byte LSN filters prefix");
    const auto saved_replayed = replayed;
    const auto* replayed_address = replayed.data();
    options.base_revision = 40; options.checkpoint_byte_lsn = 0; options.max_records = 1;
    recovered = WalRecoveryEngine::RecoverAndReplay(filepath.c_str(), replayed, options);
    Check(recovered.error_code == ErrorCode::ERR_WAL_CAPACITY_EXCEEDED && !recovered.output_published &&
          recovered.recovered_revision == 41 && recovered.total_transactions_replayed == 1 && recovered.valid_bytes_processed == 4096 &&
          replayed.data() == replayed_address && SamePatches(replayed, saved_replayed), "capacity failure protects old recovery output");
    options.max_records = 2; options.checkpoint_byte_lsn = 2048;
    recovered = WalRecoveryEngine::RecoverAndReplay(filepath.c_str(), replayed, options);
    Check(recovered.error_code == ErrorCode::ERR_WAL_SEQUENCE_INVALID && !recovered.output_published &&
          recovered.valid_bytes_processed == 0 && replayed.data() == replayed_address && SamePatches(replayed, saved_replayed),
          "nonrecord LSN rejected without publication");
    {
        WalWriter append;
        Check(append.Open(filepath.c_str()) == ErrorCode::SUCCESS && append.GetFileOffset() == 8192 &&
              append.GetConfirmedOffset() == 0, "existing file is append baseline");
        Check(append.Finish() == ErrorCode::SUCCESS && append.GetConfirmedOffset() == 0 &&
              std::filesystem::file_size(filepath) == 8192, "empty append does not invent current sync");
    }

    const auto protected_path = (temporary.path / "protected.bin").string();
    const std::array<char, 4> marker{'K', 'E', 'E', 'P'};
    { std::ofstream stream(protected_path, std::ios::binary); stream.write(marker.data(), marker.size()); }
    WalFinalizationReceipt failed{};
    {
        WalWriter writer(&failed);
#if defined(_WIN32)
        const char* failing_device = "NUL";
#else
        const char* failing_device = "/dev/full";
#endif
        Check(writer.Open(failing_device) == ErrorCode::SUCCESS, "real write failure device");
        Check(writer.WriteTransaction(11, 41, first_tx, 424242) == ErrorCode::SUCCESS, "failure device accepts pending bytes");
        Check(writer.Close() == ErrorCode::ERR_WAL_WRITE_FAILED && writer.IsOpen() && writer.GetFileOffset() == 4096 &&
              writer.GetConfirmedOffset() == 0, "failed close preserves pending owner");
        Check(failed.last_error == ErrorCode::ERR_WAL_WRITE_FAILED && failed.confirmed_offset == 0 &&
              failed.unconfirmed_bytes == 4096 && !failed.closed && !failed.discarded_unconfirmed, "failed close receipt fields");
        const auto before_retry = failed;
        Check(writer.Close() == ErrorCode::ERR_WAL_WRITE_FAILED && SameReceipt(failed, before_retry), "repeat failed close protects pending");
        Check(writer.Open(protected_path.c_str(), true) == ErrorCode::ERR_WAL_WRITE_FAILED, "failed old close rejects new truncate");
        std::array<char, 4> actual{};
        { std::ifstream stream(protected_path, std::ios::binary); stream.read(actual.data(), actual.size()); }
        Check(std::filesystem::file_size(protected_path) == marker.size() && actual == marker, "rejected open protects real marker");
        const auto discarded = writer.Abandon();
        Check(discarded.last_error == ErrorCode::ERR_WAL_WRITE_FAILED && discarded.confirmed_offset == 0 &&
              discarded.unconfirmed_bytes == 4096 && discarded.closed && discarded.discarded_unconfirmed &&
              !writer.IsOpen() && writer.GetFileOffset() == 0 && SameReceipt(failed, discarded), "abandon preserves failure evidence");
    }
    Check(failed.last_error == ErrorCode::ERR_WAL_WRITE_FAILED && failed.unconfirmed_bytes == 4096 &&
          failed.closed && failed.discarded_unconfirmed, "failure receipt survives writer");
}
} // namespace

int main() {
    try { Run(); }
    catch (const std::exception& error) { std::fprintf(stderr, "WAL consumer exception: %s\n", error.what()); return 2; }
    std::printf("WAL kernel consumer checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
