#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/core/sha256.hpp>
#include <condition_variable>
#include <fstream>
#include <thread>

namespace worldloom::kernel {

WalReader::WalReader(WalReader&& other) noexcept: fd_(other.fd_), file_size_(other.file_size_), read_cursor_(other.read_cursor_) {
    other.fd_ = -1;
    other.file_size_ = other.read_cursor_ = 0;
}

ErrorCode WalReader::Open(const char* filepath) noexcept {
    if (!filepath || !*filepath) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
#if defined(_WIN32)
    const int candidate_fd = ::_open(filepath, _O_RDONLY | _O_BINARY);
#else
    const int candidate_fd = ::open(filepath, O_RDONLY);
#endif
    if (candidate_fd < 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    u64 candidate_size = 0;
    if (!wal_detail::GetFileSize(candidate_fd, candidate_size)) {
        wal_detail::CloseFile(candidate_fd);
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    Close();
    fd_ = candidate_fd;
    file_size_ = candidate_size;
    read_cursor_ = 0;
    return ErrorCode::SUCCESS;
}

void WalReader::Close() noexcept {
    if (fd_ >= 0) wal_detail::CloseFile(fd_);
    fd_ = -1;
    file_size_ = read_cursor_ = 0;
}

WalReadStatus WalReader::ReadNextRecord(ParsedWalRecord& out_record) noexcept {
    if (fd_ < 0) return WalReadStatus::CLOSED;
    if (read_cursor_ == file_size_) return WalReadStatus::END_OF_FILE;
    if (read_cursor_ > file_size_ || sizeof(WalLogRecordHeader) > file_size_ - read_cursor_)
        return WalReadStatus::CORRUPTED_HEADER;
    WalLogRecordHeader header{};
    if (!wal_detail::ReadAt(fd_, &header, sizeof(header), read_cursor_)) return WalReadStatus::IO_ERROR;
    const bool transaction = header.record_type == WalRecordType::WAL_REC_TX_COMMIT;
    const bool checkpoint = header.record_type == WalRecordType::WAL_REC_CHECKPOINT_START ||
        header.record_type == WalRecordType::WAL_REC_CHECKPOINT_END;
    const bool world_delta = header.record_type == WalRecordType::WAL_REC_WORLD_DELTA ||
        header.record_type == WalRecordType::WAL_REC_WORLD_BOUNDARY ||
        header.record_type == WalRecordType::WAL_REC_WORLD_STATE_DELTA;
    const u64 canonical = (sizeof(header) + static_cast<u64>(header.payload_bytes_len) +
        kWalSectorSize - 1) / kWalSectorSize * kWalSectorSize;
    if (header.magic != kWalMagicNumber || (!transaction && !checkpoint && !world_delta) ||
        header.record_flags != 0 || header.reserved_padding != 0 ||
        header.aligned_block_len != canonical ||
        header.aligned_block_len > file_size_ - read_cursor_ ||
        (transaction && (header.transaction_id == 0 || header.world_revision == 0 ||
            header.payload_bytes_len % sizeof(AtomicComponentPatch) != 0)) ||
        (world_delta && (header.transaction_id == 0 || header.world_revision == 0)) ||
        (checkpoint && header.transaction_id != 0)) return WalReadStatus::CORRUPTED_HEADER;
    if (canonical > kWalMaxRecordBytes) return WalReadStatus::CAPACITY_EXCEEDED;
    try {
        ParsedWalRecord candidate;
        candidate.header = header;
        candidate.payload.resize(header.payload_bytes_len);
        if (!wal_detail::ReadAt(fd_, candidate.payload.data(), candidate.payload.size(),
            read_cursor_ + sizeof(header))) return WalReadStatus::IO_ERROR;
        if (!VerifyWalRecordCRC32(header, candidate.payload)) return WalReadStatus::CORRUPTED_CRC;
        if (transaction) {
            for (size_t offset = 0; offset < candidate.payload.size(); offset += sizeof(AtomicComponentPatch)) {
                AtomicComponentPatch patch{};
                std::memcpy(&patch, candidate.payload.data() + offset, sizeof(patch));
                if (patch.reserved_flags != 0 || worldloom::core::ValidateScalarPatch(patch) != ErrorCode::SUCCESS)
                    return WalReadStatus::CORRUPTED_HEADER;
            }
        }
        candidate.is_valid = true;
        out_record.payload.swap(candidate.payload);
        out_record.header = candidate.header;
        out_record.is_valid = true;
        read_cursor_ += header.aligned_block_len;
        return WalReadStatus::RECORD_OK;
    } catch (const std::bad_alloc&) {
        return WalReadStatus::ALLOCATION_FAILED;
    } catch (const std::length_error&) {
        return WalReadStatus::CAPACITY_EXCEEDED;
    }
}

WalWriter::~WalWriter() {
    const auto error = Finish();
    if (error != ErrorCode::SUCCESS) {
        const auto discarded = Abandon();
        if (!receipt_) std::fprintf(stderr, "WorldLoom WAL finalize code=%u confirmed=%llu unconfirmed=%llu\n",
            static_cast<unsigned int>(discarded.last_error),
            static_cast<unsigned long long>(discarded.confirmed_offset),
            static_cast<unsigned long long>(discarded.unconfirmed_bytes));
    }
}

WalWriter::WalWriter(WalWriter&& other) noexcept: fd_(other.fd_), file_offset_(other.file_offset_), confirmed_offset_(other.confirmed_offset_),
          is_direct_io_(other.is_direct_io_),
          buffer_(std::move(other.buffer_)), pending_flush_(other.pending_flush_),
          receipt_(other.receipt_), last_error_(other.last_error_), finish_error_(other.finish_error_), sequence_(std::move(other.sequence_)) {
    other.sequence_ = {};
    other.fd_ = -1;
    other.file_offset_ = 0;
    other.is_direct_io_ = false;
    other.pending_flush_ = {};
    other.confirmed_offset_ = 0;
    other.receipt_ = nullptr;
    other.last_error_ = other.finish_error_ = ErrorCode::SUCCESS;
}

ErrorCode WalWriter::Open(const char* filepath, bool force_truncate) noexcept {
    if (!filepath || !*filepath) return ErrorCode::ERR_WAL_WRITE_FAILED;
    if (!buffer_.IsAllocated()) return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    const auto finished = Finish();
    if (finished != ErrorCode::SUCCESS) return finished;
    int candidate_fd = -1;
    bool direct = false;
#if defined(_WIN32)
    const int flags = _O_CREAT | _O_RDWR | _O_BINARY | (force_truncate ? _O_TRUNC : 0);
    candidate_fd = ::_open(filepath, flags, _S_IREAD | _S_IWRITE);
#else
    const int flags = O_CREAT | O_RDWR | (force_truncate ? O_TRUNC : 0);
    int direct_flags = flags;
#if defined(O_DSYNC)
    direct_flags |= O_DSYNC;
#endif
#if defined(O_DIRECT)
    candidate_fd = ::open(filepath, direct_flags | O_DIRECT, 0644);
    direct = candidate_fd >= 0;
#endif
    if (candidate_fd < 0) candidate_fd = ::open(filepath, direct_flags, 0644);
#endif
    if (candidate_fd < 0) return ErrorCode::ERR_WAL_WRITE_FAILED;
    u64 size = 0;
    ErrorCode error = ErrorCode::SUCCESS;
    wal_detail::SequenceState candidate_sequence;
    if (!wal_detail::GetFileSize(candidate_fd, size)) error = ErrorCode::ERR_WAL_WRITE_FAILED;
    else if (size > WalRecoveryOptions{}.max_file_bytes || size > static_cast<u64>((std::numeric_limits<i64>::max)()))
        error = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    else if (size != 0) {
        try {
            WalReader reader;
            error = reader.Open(filepath);
            if (error == ErrorCode::SUCCESS) {
                ParsedWalRecord record;
                auto& sequence = candidate_sequence;
                u64 count = 0;
                WalReadStatus status = WalReadStatus::END_OF_FILE;
                while ((status = reader.ReadNextRecord(record)) == WalReadStatus::RECORD_OK) {
                    if (++count > WalRecoveryOptions{}.max_records) {
                        error = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
                        break;
                    }
                    bool duplicate = false;
                    error = sequence.Check(record, duplicate);
                    if (error != ErrorCode::SUCCESS) break;
                    sequence.Accept(record, duplicate);
                }
                if (error == ErrorCode::SUCCESS && status != WalReadStatus::END_OF_FILE)
                    error = wal_detail::ReadError(status);
                if (error == ErrorCode::SUCCESS && reader.GetReadCursor() != size)
                    error = ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
        } catch (const std::bad_alloc&) {
            error = ErrorCode::ERR_WAL_ALLOCATION_FAILED;
        } catch (const std::length_error&) {
            error = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        }
    }
    if (error != ErrorCode::SUCCESS) {
        wal_detail::CloseFile(candidate_fd);
        return error;
    }
    sequence_ = std::move(candidate_sequence);
    fd_ = candidate_fd;
    file_offset_ = size;
    confirmed_offset_ = 0;
    is_direct_io_ = direct;
    last_error_ = finish_error_ = ErrorCode::SUCCESS;
    UpdateReceipt(false);
    return ErrorCode::SUCCESS;
}

ErrorCode WalWriter::Finish() noexcept {
    if (fd_ < 0) return finish_error_;
    const auto error = Flush();
    if (error != ErrorCode::SUCCESS) return error;
    const int closing_fd = fd_;
    fd_ = -1;
    is_direct_io_ = false;
    if (!wal_detail::CloseFile(closing_fd)) {
        last_error_ = finish_error_ = ErrorCode::ERR_WAL_CLOSE_FAILED;
        UpdateReceipt(false);
        return finish_error_;
    }
    UpdateReceipt(false);
    file_offset_ = 0;
    return ErrorCode::SUCCESS;
}

WalFinalizationReceipt WalWriter::Abandon() noexcept {
    WalFinalizationReceipt result{last_error_, confirmed_offset_,
        static_cast<u64>(pending_flush_.size() + buffer_.GetActiveBytes()), true,
        !pending_flush_.empty() || buffer_.GetActiveBytes() != 0};
    if (fd_ >= 0 && !wal_detail::CloseFile(fd_) && result.last_error == ErrorCode::SUCCESS)
        result.last_error = ErrorCode::ERR_WAL_CLOSE_FAILED;
    fd_ = -1;
    is_direct_io_ = false;
    file_offset_ = 0;
    pending_flush_ = {};
    buffer_.Clear();
    sequence_ = {};
    if (receipt_) *receipt_ = result;
    last_error_ = finish_error_ = ErrorCode::SUCCESS;
    return result;
}

ErrorCode WalWriter::WriteTransaction(
        u64 tx_id,
        u64 world_revision,
        std::span<const AtomicComponentPatch> patches,
        u64 timestamp_ns) noexcept {
    if (fd_ < 0) return ErrorCode::ERR_WAL_WRITE_FAILED;
    if (tx_id == 0 || world_revision == 0) return ErrorCode::ERR_WAL_SEQUENCE_INVALID;
    for (const auto& patch : patches) {
        const auto error = worldloom::core::ValidateScalarPatch(patch);
        if (error != ErrorCode::SUCCESS) return error;
        if (patch.reserved_flags != 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    if (patches.size() > (kBufferSize - sizeof(WalLogRecordHeader)) / sizeof(AtomicComponentPatch)) {
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }

    if (timestamp_ns == 0) timestamp_ns = sequence_.RetryTimestamp(tx_id);
    if (timestamp_ns == 0) {
        timestamp_ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    }

    u32 payload_len = static_cast<u32>(patches.size() * sizeof(AtomicComponentPatch));
    u32 required_bytes = sizeof(WalLogRecordHeader) + payload_len;
    u32 aligned_bytes = (required_bytes + (kWalSectorSize - 1)) & ~(kWalSectorSize - 1);

    if (GetFileOffset() > static_cast<u64>((std::numeric_limits<i64>::max)()) - aligned_bytes)
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;

    WalLogRecordHeader header{};
    header.magic = kWalMagicNumber;
    header.record_type = WalRecordType::WAL_REC_TX_COMMIT;
    header.record_flags = 0;
    header.transaction_id = tx_id;
    header.world_revision = world_revision;
    header.timestamp_utc_ns = timestamp_ns;
    header.payload_bytes_len = payload_len;
    header.aligned_block_len = aligned_bytes;
    header.reserved_padding = 0;

    const auto* payload_ptr = reinterpret_cast<const u8*>(patches.data());
    std::span<const u8> payload_span(payload_ptr, payload_len);
    header.checksum_crc32 = ComputeWalRecordCRC32(header, payload_span);

    try {
        ParsedWalRecord candidate;
        candidate.header = header;
        if (!payload_span.empty()) candidate.payload.assign(payload_span.begin(), payload_span.end());
        bool duplicate = false;
        const auto sequence_error = sequence_.Check(candidate, duplicate);
        if (sequence_error != ErrorCode::SUCCESS) return sequence_error;
        // Retained pre-checkpoint records may have revision gaps. Replay validates
        // consecutive new revisions relative to the caller's selected snapshot.
    if (!buffer_.AppendRecord(header, payload_span)) {
        ErrorCode err = Flush();
        if (err != ErrorCode::SUCCESS) return err;

        if (!buffer_.AppendRecord(header, payload_span)) {
            return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        }
    }

        // AppendRecord has accepted a complete frame; advancing metadata cannot allocate.
        sequence_.Accept(candidate, duplicate);
    } catch (const std::bad_alloc&) { return ErrorCode::ERR_WAL_ALLOCATION_FAILED; }
      catch (const std::length_error&) { return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED; }

    return ErrorCode::SUCCESS;
}

ErrorCode WalWriter::WriteRawRecord(
        WalRecordType record_type,
        u64 tx_id,
        u64 world_revision,
        std::span<const u8> payload,
        u64 timestamp_ns) noexcept {
    if (fd_ < 0) return ErrorCode::ERR_WAL_WRITE_FAILED;
    if (tx_id == 0 || world_revision == 0) return ErrorCode::ERR_WAL_SEQUENCE_INVALID;
    if (payload.size() > kBufferSize - sizeof(WalLogRecordHeader)) {
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }
    if (timestamp_ns == 0) timestamp_ns = sequence_.RetryTimestamp(tx_id);
    if (timestamp_ns == 0) {
        timestamp_ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    }
    const u32 payload_len = static_cast<u32>(payload.size());
    const u32 required_bytes = sizeof(WalLogRecordHeader) + payload_len;
    const u32 aligned_bytes = (required_bytes + (kWalSectorSize - 1)) & ~(kWalSectorSize - 1);
    if (GetFileOffset() > static_cast<u64>((std::numeric_limits<i64>::max)()) - aligned_bytes) {
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }
    WalLogRecordHeader header{};
    header.magic = kWalMagicNumber;
    header.record_type = record_type;
    header.transaction_id = tx_id;
    header.world_revision = world_revision;
    header.timestamp_utc_ns = timestamp_ns;
    header.payload_bytes_len = payload_len;
    header.aligned_block_len = aligned_bytes;
    header.checksum_crc32 = ComputeWalRecordCRC32(header, payload);
    try {
        ParsedWalRecord candidate;
        candidate.header = header;
        if (!payload.empty()) candidate.payload.assign(payload.begin(), payload.end());
        bool duplicate = false;
        const auto sequence_error = sequence_.Check(candidate, duplicate);
        if (sequence_error != ErrorCode::SUCCESS) return sequence_error;
        if (!buffer_.AppendRecord(header, payload)) {
            const ErrorCode err = Flush();
            if (err != ErrorCode::SUCCESS) return err;
            if (!buffer_.AppendRecord(header, payload)) {
                return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
            }
        }
        sequence_.Accept(candidate, duplicate);
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    } catch (const std::length_error&) {
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WalWriter::WriteCheckpoint(
        u64 checkpoint_revision,
        std::span<const u8> checkpoint_metadata,
        bool is_start
    ) noexcept {
    if (fd_ < 0) return ErrorCode::ERR_WAL_WRITE_FAILED;
    if (checkpoint_metadata.size() > kBufferSize - sizeof(WalLogRecordHeader)) {
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }

    u64 timestamp_ns = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());

    u32 payload_len = static_cast<u32>(checkpoint_metadata.size());
    u32 required_bytes = sizeof(WalLogRecordHeader) + payload_len;
    u32 aligned_bytes = (required_bytes + (kWalSectorSize - 1)) & ~(kWalSectorSize - 1);

    if (GetFileOffset() > static_cast<u64>((std::numeric_limits<i64>::max)()) - aligned_bytes)
        return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;

    WalLogRecordHeader header{};
    header.magic = kWalMagicNumber;
    header.record_type = is_start ? WalRecordType::WAL_REC_CHECKPOINT_START 
                                  : WalRecordType::WAL_REC_CHECKPOINT_END;
    header.record_flags = 0;
    header.transaction_id = 0;
    header.world_revision = checkpoint_revision;
    header.timestamp_utc_ns = timestamp_ns;
    header.payload_bytes_len = payload_len;
    header.aligned_block_len = aligned_bytes;
    header.reserved_padding = 0;

    header.checksum_crc32 = ComputeWalRecordCRC32(header, checkpoint_metadata);

    if (!buffer_.AppendRecord(header, checkpoint_metadata)) {
        ErrorCode err = Flush();
        if (err != ErrorCode::SUCCESS) return err;

        if (!buffer_.AppendRecord(header, checkpoint_metadata)) {
            return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        }
    }

    ParsedWalRecord checkpoint;
    checkpoint.header = header;
    sequence_.Accept(checkpoint, false);
    return Flush();
}

ErrorCode WalWriter::Flush() noexcept {
    if (fd_ < 0) return ErrorCode::ERR_WAL_WRITE_FAILED;
    for (;;) {
        if (pending_flush_.empty()) pending_flush_ = buffer_.SwapAndGetFlushSpan();
        if (pending_flush_.empty()) {
            last_error_ = ErrorCode::SUCCESS;
            UpdateReceipt(false);
            return ErrorCode::SUCCESS;
        }
        if (file_offset_ > static_cast<u64>((std::numeric_limits<i64>::max)()) - pending_flush_.size()) {
            last_error_ = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
            UpdateReceipt(false);
            return last_error_;
        }
        size_t bytes_written = 0;
        while (bytes_written < pending_flush_.size()) {
            const auto count = wal_detail::WriteAt(fd_, pending_flush_.data() + bytes_written,
                pending_flush_.size() - bytes_written, file_offset_ + bytes_written);
            if (count <= 0 || static_cast<u64>(count) > pending_flush_.size() - bytes_written) {
                last_error_ = ErrorCode::ERR_WAL_WRITE_FAILED;
                UpdateReceipt(false);
                return last_error_;
            }
            bytes_written += static_cast<size_t>(count);
        }
        if (!wal_detail::SyncFile(fd_)) {
            last_error_ = ErrorCode::ERR_WAL_WRITE_FAILED;
            UpdateReceipt(false);
            return last_error_;
        }
        file_offset_ += pending_flush_.size();
        confirmed_offset_ = file_offset_;
        pending_flush_ = {};
    }
}

void WalWriter::UpdateReceipt(bool discarded) noexcept {
    if (receipt_) *receipt_ = {last_error_, confirmed_offset_,
        static_cast<u64>(pending_flush_.size() + buffer_.GetActiveBytes()), fd_ < 0, discarded};
}

WalRecoveryEngine::RecoveryResult WalRecoveryEngine::RecoverAndReplay(
        const char* wal_filepath, std::vector<AtomicComponentPatch>& out_replayed_patches,
        const WalRecoveryOptions& options
    ) noexcept {
    RecoveryResult result{};
    result.starting_revision = result.recovered_revision = options.base_revision;
    WalReader reader;
    result.error_code = reader.Open(wal_filepath);
    if (result.error_code != ErrorCode::SUCCESS) return result;
    if (reader.GetFileSize() > options.max_file_bytes) {
        result.error_code = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        return result;
    }
    if (options.checkpoint_byte_lsn > reader.GetFileSize()) {
        result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
        return result;
    }
    if (reader.GetFileSize() != 0 && options.max_records == 0) {
        result.error_code = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        return result;
    }
    try {
        std::vector<AtomicComponentPatch> candidate(0);
        ParsedWalRecord record;
        wal_detail::SequenceState sequence;
        u64 record_count = 0;
        bool lsn_seen = options.checkpoint_byte_lsn == 0;
        for (;;) {
            if (reader.GetReadCursor() != reader.GetFileSize() && record_count >= options.max_records) {
                result.error_code = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
                return result;
            }
            const auto status = reader.ReadNextRecord(record);
            if (status == WalReadStatus::END_OF_FILE) {
                if (!lsn_seen) {
                    result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
                    return result;
                }
                out_replayed_patches.swap(candidate);
                result.output_published = true;
                return result;
            }
            if (status != WalReadStatus::RECORD_OK) {
                result.error_code = wal_detail::ReadError(status);
                return result;
            }
            ++record_count;
            if (!lsn_seen && reader.GetReadCursor() > options.checkpoint_byte_lsn) {
                result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
                return result;
            }
            bool duplicate = false;
            result.error_code = sequence.Check(record, duplicate);
            if (result.error_code != ErrorCode::SUCCESS) return result;
            if (record.header.record_type == WalRecordType::WAL_REC_TX_COMMIT) {
                if (duplicate) ++result.duplicates_skipped;
                else if (record.header.world_revision <= options.base_revision) {
                    if (options.checkpoint_byte_lsn != 0 && lsn_seen) {
                        result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
                        return result;
                    }
                    ++result.transactions_skipped;
                } else {
                    if (!lsn_seen || result.recovered_revision == (std::numeric_limits<u64>::max)() ||
                        record.header.world_revision != result.recovered_revision + 1) {
                        result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
                        return result;
                    }
                    const size_t patches = record.payload.size() / sizeof(AtomicComponentPatch);
                    if (candidate.size() > options.max_patches || patches > options.max_patches - candidate.size() ||
                        patches > candidate.max_size() - candidate.size()) {
                        result.error_code = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
                        return result;
                    }
                    const size_t required = candidate.size() + patches;
                    if (required > candidate.capacity()) {
                        const u64 ceiling = (std::min)(options.max_patches, static_cast<u64>(candidate.max_size()));
                        const u64 grown = candidate.capacity() > ceiling / 2 ? ceiling : candidate.capacity() * 2;
                        candidate.reserve(static_cast<size_t>((std::max)(static_cast<u64>(required), grown)));
                    }
                    for (size_t offset = 0; offset < record.payload.size(); offset += sizeof(AtomicComponentPatch)) {
                        AtomicComponentPatch patch{};
                        std::memcpy(&patch, record.payload.data() + offset, sizeof(patch));
                        candidate.push_back(patch);
                    }
                    result.recovered_revision = record.header.world_revision;
                    ++result.total_transactions_replayed;
                }
            }
            sequence.Accept(record, duplicate);
            if (!lsn_seen && reader.GetReadCursor() == options.checkpoint_byte_lsn) {
                if (sequence.LastRevision() != 0 && sequence.LastRevision() != options.base_revision) {
                    result.error_code = ErrorCode::ERR_WAL_SEQUENCE_INVALID;
                    return result;
                }
                lsn_seen = true;
            }
            result.valid_bytes_processed = reader.GetReadCursor();
        }
    } catch (const std::bad_alloc&) {
        result.error_code = ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    } catch (const std::length_error&) {
        result.error_code = ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    }
    return result;
}

WalRecoveryEngine::RecoveryResult WalRecoveryEngine::RecoverAndReplay(
        const char* wal_filepath, std::vector<AtomicComponentPatch>& out_replayed_patches,
        u64 base_revision) noexcept {
    WalRecoveryOptions options;
    options.base_revision = base_revision;
    return RecoverAndReplay(wal_filepath, out_replayed_patches, options);
}

ErrorCode ThreeWayMergeEngine::CheckDisjointInputs(
        std::span<const AtomicComponentPatch> trunk,
        std::span<const AtomicComponentPatch> fork
    ) noexcept {
    for (const auto input : {trunk, fork}) {
        for (const auto& patch : input) {
            const auto error = worldloom::core::ValidateScalarPatch(patch);
            if (error != ErrorCode::SUCCESS) return error;
        }
    }
    if (trunk.empty() || fork.empty()) return ErrorCode::SUCCESS;
    try {
        // MSVC Debug 的默认构造在 noexcept 内分配迭代器代理。
        // 显式大小构造允许该分配失败传播到本入口的 catch。
        std::vector<TaggedScope> scopes(0);
        if (trunk.size() > scopes.max_size() || fork.size() > scopes.max_size() - trunk.size()) {
            return ErrorCode::ERR_MERGE_CAPACITY_EXCEEDED;
        }
        scopes.reserve(trunk.size() + fork.size());
        u8 side = 0;
        for (const auto input : {trunk, fork}) {
            for (const auto& patch : input) {
                scopes.push_back({worldloom::core::GetPatchFieldIdentity(patch),
                    static_cast<u32>(patch.field_offset + worldloom::core::ScalarPatchWidth(
                        static_cast<worldloom::core::ScalarPatchType>(patch.data_type))), side});
            }
            ++side;
        }
        std::sort(scopes.begin(), scopes.end(), [](const auto& a, const auto& b) {
            return a.identity < b.identity;
        });
        worldloom::core::PatchFieldIdentity component{};
        std::array<u32, 2> max_end{};
        bool first = true;
        for (const auto& scope : scopes) {
            auto current_component = scope.identity;
            current_component.offset = 0;
            if (first || component != current_component) {
                first = false;
                component = current_component;
                max_end = {};
            }
            if (max_end[1 - scope.side] > scope.identity.offset) {
                return ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT;
            }
            max_end[scope.side] = std::max(max_end[scope.side], scope.end);
        }
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_MERGE_ALLOCATION_FAILED;
    } catch (const std::length_error&) {
        return ErrorCode::ERR_MERGE_CAPACITY_EXCEEDED;
    }
}

bool ThreeWayMergeEngine::DetectMergeConflict(
        std::span<const AtomicComponentPatch> trunk_patches,
        std::span<const AtomicComponentPatch> fork_patches
    ) noexcept {
    // 布尔兼容入口失败关闭；需要原因时使用返回错误码的合并入口。
    return CheckDisjointInputs(trunk_patches, fork_patches) != ErrorCode::SUCCESS;
}

ErrorCode ThreeWayMergeEngine::MergeForkIntoTrunk(
        std::span<const AtomicComponentPatch> trunk_patches,
        std::span<const AtomicComponentPatch> fork_patches,
        std::vector<AtomicComponentPatch>& out_merged_patches
    ) noexcept {
    const auto error = CheckDisjointInputs(trunk_patches, fork_patches);
    if (error != ErrorCode::SUCCESS) return error;
    try {
        // 来源可引用旧输出。全部复制完成后交换，异常和拒绝都保护旧输出。
        std::vector<AtomicComponentPatch> candidate(0);
        if (trunk_patches.size() > candidate.max_size() ||
            fork_patches.size() > candidate.max_size() - trunk_patches.size()) {
            return ErrorCode::ERR_MERGE_CAPACITY_EXCEEDED;
        }
        candidate.reserve(trunk_patches.size() + fork_patches.size());
        candidate.insert(candidate.end(), trunk_patches.begin(), trunk_patches.end());
        candidate.insert(candidate.end(), fork_patches.begin(), fork_patches.end());
        out_merged_patches.swap(candidate);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_MERGE_ALLOCATION_FAILED;
    } catch (const std::length_error&) {
        return ErrorCode::ERR_MERGE_CAPACITY_EXCEEDED;
    }
}

ErrorCode WorldDeltaWalBridge::EncodeMutations(
        std::span<const StateMutation> mutations,
        std::vector<u8>& out_bytes
    ) {
    try {
        std::vector<u8> buf;
        PutU32(buf, kWorldDeltaPayloadMagic);
        PutU32(buf, static_cast<u32>(mutations.size()));
        for (const auto& m : mutations) {
            PutU64(buf, m.entity.value);
            PutU32(buf, m.field_id);
            buf.push_back(static_cast<u8>(m.operation));
            buf.push_back(static_cast<u8>(m.value.Kind()));
            switch (m.value.Kind()) {
                case PropertyValueKind::NONE: break;
                case PropertyValueKind::BOOLEAN:
                    buf.push_back(std::get<bool>(m.value.StorageValue()) ? 1 : 0);
                    break;
                case PropertyValueKind::SIGNED_INTEGER:
                    PutU64(buf, static_cast<u64>(std::get<i64>(m.value.StorageValue())));
                    break;
                case PropertyValueKind::UNSIGNED_INTEGER:
                    PutU64(buf, std::get<u64>(m.value.StorageValue()));
                    break;
                case PropertyValueKind::REAL: {
                    const f64 d = std::get<f64>(m.value.StorageValue());
                    u64 bits = 0;
                    std::memcpy(&bits, &d, sizeof(bits));
                    PutU64(buf, bits);
                    break;
                }
                case PropertyValueKind::TEXT: {
                    const auto& s = std::get<std::string>(m.value.StorageValue());
                    if (s.size() > kRelationMaxTextBytes) return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
                    PutU32(buf, static_cast<u32>(s.size()));
                    buf.insert(buf.end(), s.begin(), s.end());
                    break;
                }
            }
        }
        if (buf.size() > kWalMaxRecordBytes) return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
        out_bytes.swap(buf);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    }
}

ErrorCode WorldDeltaWalBridge::DecodeMutations(
        std::span<const u8> bytes,
        std::vector<StateMutation>& out_mutations
    ) {
    size_t pos = 0;
    u32 magic = 0, count = 0;
    if (!ReadU32(bytes, pos, magic) || magic != kWorldDeltaPayloadMagic || !ReadU32(bytes, pos, count)) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    try {
        std::vector<StateMutation> out;
        out.reserve(count);
        for (u32 i = 0; i < count; ++i) {
            u64 ent_id = 0;
            u32 field_id = 0;
            u8 op = 0, kind = 0;
            if (!ReadU64(bytes, pos, ent_id) || !ReadU32(bytes, pos, field_id) ||
                !ReadU8(bytes, pos, op) || !ReadU8(bytes, pos, kind)) {
                return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            StateMutation m{};
            m.entity = PersistentIdentity{ent_id};
            m.field_id = field_id;
            if (op!=static_cast<u8>(MutationOp::SET) && op!=static_cast<u8>(MutationOp::ADD) &&
                op!=static_cast<u8>(MutationOp::REMOVE)) {
                return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            m.operation = static_cast<MutationOp>(op);
            switch (static_cast<PropertyValueKind>(kind)) {
                case PropertyValueKind::NONE:
                    m.value = PropertyValue{};
                    break;
                case PropertyValueKind::BOOLEAN: {
                    u8 b = 0;
                    if (!ReadU8(bytes, pos, b) || b > 1) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    m.value = PropertyValue(b != 0);
                    break;
                }
                case PropertyValueKind::SIGNED_INTEGER: {
                    u64 raw = 0;
                    if (!ReadU64(bytes, pos, raw)) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    m.value = PropertyValue(static_cast<i64>(raw));
                    break;
                }
                case PropertyValueKind::UNSIGNED_INTEGER: {
                    u64 raw = 0;
                    if (!ReadU64(bytes, pos, raw)) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    m.value = PropertyValue(raw);
                    break;
                }
                case PropertyValueKind::REAL: {
                    u64 raw = 0;
                    if (!ReadU64(bytes, pos, raw)) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    f64 d = 0.0;
                    std::memcpy(&d, &raw, sizeof(d));
                    m.value = PropertyValue(d);
                    break;
                }
                case PropertyValueKind::TEXT: {
                    u32 len = 0;
                    if (!ReadU32(bytes, pos, len) || pos + len > bytes.size()) {
                        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    }
                    std::string s(reinterpret_cast<const char*>(bytes.data() + pos), len);
                    pos += len;
                    m.value = PropertyValue(s);
                    break;
                }
                default:
                    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            out.push_back(std::move(m));
        }
        if (pos != bytes.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        out_mutations.swap(out);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    }
}

ErrorCode WorldDeltaWalBridge::AppendWorldMutations(
        WalWriter& writer,
        Revision world_revision,
        u64 tx_id,
        std::span<const StateMutation> mutations,
        u64 timestamp_ns) {
    std::vector<u8> payload;
    const auto enc = EncodeMutations(mutations, payload);
    if (enc != ErrorCode::SUCCESS) return enc;
    return writer.WriteRawRecord(WalRecordType::WAL_REC_WORLD_DELTA, tx_id, world_revision, payload, timestamp_ns);
}

ErrorCode WorldDeltaWalBridge::ReadWorldMutations(
        const char* wal_filepath,
        Revision base_revision,
        std::vector<WorldWalDeltaRecord>& out_records
    ) {
    WalReader reader;
    const auto open_err = reader.Open(wal_filepath);
    if (open_err != ErrorCode::SUCCESS) return open_err;
    try {
        std::vector<WorldWalDeltaRecord> candidate;
        ParsedWalRecord rec;
        for (;;) {
            const auto status = reader.ReadNextRecord(rec);
            if (status == WalReadStatus::END_OF_FILE) {
                out_records.swap(candidate);
                return ErrorCode::SUCCESS;
            }
            if (status != WalReadStatus::RECORD_OK) return wal_detail::ReadError(status);
            if (rec.header.record_type != WalRecordType::WAL_REC_WORLD_DELTA) continue;
            if (rec.header.world_revision <= base_revision) continue;
            std::vector<StateMutation> muts;
            const auto dec = DecodeMutations(rec.payload, muts);
            if (dec != ErrorCode::SUCCESS) return dec;
            candidate.push_back(WorldWalDeltaRecord{
                rec.header.world_revision,
                rec.header.transaction_id,
                std::move(muts)
            });
        }
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    }
}

void WorldDeltaWalBridge::PutU32(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
}

bool WorldDeltaWalBridge::ReadU8(std::span<const u8> in, size_t& pos, u8& out) noexcept {
    if (pos >= in.size()) return false;
    out = in[pos++];
    return true;
}

bool WorldDeltaWalBridge::ReadU32(std::span<const u8> in, size_t& pos, u32& out) noexcept {
    if (pos + 4 > in.size()) return false;
    u32 v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<u32>(in[pos + i]) << (i * 8);
    pos += 4;
    out = v;
    return true;
}

bool WorldDeltaWalBridge::ReadU64(std::span<const u8> in, size_t& pos, u64& out) noexcept {
    if (pos + 8 > in.size()) return false;
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<u64>(in[pos + i]) << (i * 8);
    pos += 8;
    out = v;
    return true;
}

namespace {
bool IsIncompleteRecord(const std::filesystem::path& path, u64 start, u64 size) {
    if (size <= start) return false;
    const auto remaining = size - start;
    if (remaining < sizeof(WalLogRecordHeader)) return true;
    std::ifstream input(path, std::ios::binary);
    input.seekg(static_cast<std::streamoff>(start));
    WalLogRecordHeader header{};
    if (!input.read(reinterpret_cast<char*>(&header), sizeof(header))) return false;
    const u64 aligned = (sizeof(header) + static_cast<u64>(header.payload_bytes_len) + kWalSectorSize - 1) /
                        kWalSectorSize * kWalSectorSize;
    return header.magic == kWalMagicNumber && header.aligned_block_len == aligned &&
           aligned <= kWalMaxRecordBytes && remaining < aligned;
}
}

struct WorldDurableStore::BoundaryRecord {
    WalRecordType kind{WalRecordType::WAL_REC_WORLD_BOUNDARY};
    Revision revision{};
    u64 tx_id{};
    bool rotate{};
    std::vector<u8> bytes;

    [[nodiscard]] std::size_t AlignedSize() const noexcept {
        const auto size = bytes.size() + sizeof(WalLogRecordHeader);
        return (size + kWalSectorSize - 1) & ~std::size_t{kWalSectorSize - 1};
    }
};

class WorldDurableStore::BoundaryWriter {
public:
    explicit BoundaryWriter(WorldDurableStore& store) : store_(store), worker_([this] { Run(); }) {}

    ~BoundaryWriter() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_all();
        worker_.join();
    }

    ErrorCode Submit(BoundaryRecord record, bool wait, std::string* error) {
        std::unique_lock lock(mutex_);
        const auto size = record.bytes.size();
        ready_.wait(lock, [&] {
            // A large checkpoint can occupy the queue alone.
            return failure_ != ErrorCode::SUCCESS || accepted_ == confirmed_ ||
                (accepted_ - confirmed_ < 64 && pending_bytes_ <= kByteBudget && size <= kByteBudget - pending_bytes_);
        });
        if (failure_ != ErrorCode::SUCCESS) return Failure(error);
        queue_.push_back(std::move(record));
        pending_bytes_ += size;
        const auto ticket = ++accepted_;
        ready_.notify_all();
        return wait ? WaitLocked(lock, ticket, error) : ErrorCode::SUCCESS;
    }

    ErrorCode Wait(std::string* error) {
        std::unique_lock lock(mutex_);
        return WaitLocked(lock, accepted_, error);
    }

    void ReadProgress(WorldWalBoundaryMetrics& metrics) {
        std::lock_guard lock(mutex_);
        metrics.pending_boundaries = accepted_ - confirmed_;
        metrics.failed_writers = failure_ == ErrorCode::SUCCESS ? 0 : 1;
    }

private:
    static constexpr std::size_t kByteBudget = 8u * kWalMaxRecordBytes;
    ErrorCode Failure(std::string* error) const {
        if (error) *error = message_.empty() ? "Failed to persist queued world boundary" : message_;
        return failure_;
    }

    ErrorCode WaitLocked(std::unique_lock<std::mutex>& lock, u64 ticket, std::string* error) {
        ready_.wait(lock, [&] { return confirmed_ >= ticket || failure_ != ErrorCode::SUCCESS; });
        return confirmed_ >= ticket ? ErrorCode::SUCCESS : Failure(error);
    }

    void Run() {
        std::vector<BoundaryRecord> batch;
        std::unique_lock lock(mutex_);
        for (;;) {
            ready_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) return;
            batch.swap(queue_);
            lock.unlock();
            std::size_t confirmed = 0, bytes = 0;
            for (const auto& record : batch) bytes += record.bytes.size();
            std::string error;
            ErrorCode result;
            try {
                result = store_.WriteBoundaryBatch(batch, confirmed, &error);
            } catch (const std::bad_alloc&) {
                result = ErrorCode::ERR_WAL_ALLOCATION_FAILED;
            } catch (const std::exception& ex) {
                result = ErrorCode::ERR_WAL_WRITE_FAILED;
                error = ex.what();
            }
            batch.clear();
            lock.lock();
            confirmed_ += confirmed;
            pending_bytes_ -= bytes;
            if (result != ErrorCode::SUCCESS) {
                failure_ = result;
                message_ = std::move(error);
                queue_.clear();
            }
            ready_.notify_all();
            if (result != ErrorCode::SUCCESS) return;
        }
    }

    WorldDurableStore& store_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<BoundaryRecord> queue_;
    u64 accepted_{}, confirmed_{};
    std::size_t pending_bytes_{};
    bool stopping_{};
    ErrorCode failure_{ErrorCode::SUCCESS};
    std::string message_;
    std::thread worker_;
};

WorldDurableStore::WorldDurableStore() = default;
WorldDurableStore::~WorldDurableStore() { Close(); }

WorldWalBoundaryMetrics WorldDurableStore::BoundaryMetrics() const noexcept {
    WorldWalBoundaryMetrics result;
    {
        std::lock_guard lock(metrics_mutex_);
        result = boundary_metrics_;
    }
    if (boundary_writer_) boundary_writer_->ReadProgress(result);
    return result;
}

ErrorCode WorldDurableStore::WaitForBoundaries(std::string* error_message) {
    return boundary_writer_ ? boundary_writer_->Wait(error_message) : ErrorCode::SUCCESS;
}

ErrorCode WorldDurableStore::Open(
        const std::filesystem::path& world_dir,
        std::string* error_message) {
    Close();
    if (world_dir.empty()) {
        if (error_message) *error_message = "WorldDurableStore directory cannot be empty";
        return ErrorCode::ERR_WAL_WRITE_FAILED;
    }
    std::error_code ec;
    std::filesystem::create_directories(world_dir, ec);
    if (ec) {
        if (error_message) *error_message = "Failed to create world directory: " + ec.message();
        return ErrorCode::ERR_WAL_WRITE_FAILED;
    }
    world_dir_ = world_dir;
    const std::string wal_str = WalPath().string();
    // If an existing journal has a torn tail, Recover() truncates it; otherwise open directly.
    if (std::filesystem::is_regular_file(WalPath(), ec)) {
        WalReader scan;
        if (scan.Open(wal_str.c_str()) == ErrorCode::SUCCESS) {
            ParsedWalRecord rec;
            WalReadStatus st = WalReadStatus::END_OF_FILE;
            while ((st = scan.ReadNextRecord(rec)) == WalReadStatus::RECORD_OK) {
                if (rec.header.transaction_id >= next_tx_id_) {
                    next_tx_id_ = rec.header.transaction_id + 1;
                }
            }
            const u64 valid_end = scan.GetReadCursor();
            const u64 total_size = scan.GetFileSize();
            scan.Close();
            if (st != WalReadStatus::END_OF_FILE) {
                if (st != WalReadStatus::CORRUPTED_HEADER || !IsIncompleteRecord(WalPath(), valid_end, total_size)) {
                    if (error_message) *error_message = "Invalid complete WAL record at byte " + std::to_string(valid_end);
                    return wal_detail::ReadError(st);
                }
                std::filesystem::resize_file(WalPath(), valid_end, ec);
                if (ec) return ErrorCode::ERR_WAL_WRITE_FAILED;
            }
        } else {
            if (error_message) *error_message = "Cannot inspect existing WAL";
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    const ErrorCode rc = writer_.Open(wal_str.c_str(), false);
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to open WAL1 journal";
        return rc;
    }
    open_ = true;
    queued_file_offset_ = writer_.GetFileOffset();
    return ErrorCode::SUCCESS;
}

void WorldDurableStore::Close() noexcept {
    boundary_writer_.reset();
    last_authority_.reset();
    last_boundary_.reset();
    last_partitions_.clear();
    {
        std::lock_guard lock(metrics_mutex_);
        boundary_metrics_ = {};
    }
    queued_file_offset_ = 0;
    next_tx_id_ = 1;
    if (open_) {
        static_cast<void>(writer_.Finish());
        open_ = false;
    }
}

ErrorCode WorldDurableStore::AppendDelta(
        Revision world_revision,
        std::span<const StateMutation> mutations,
        u64 timestamp_ns,
        std::string* error_message) {
    if (!open_) {
        if (error_message) *error_message = "WorldDurableStore is not open";
        return ErrorCode::ERR_WAL_WRITE_FAILED;
    }
    const auto pending = WaitForBoundaries(error_message);
    if (pending != ErrorCode::SUCCESS) return pending;
    if (world_revision == 0) world_revision = 1;
    last_boundary_.reset();
    last_partitions_.clear();
    const u64 tx_id = next_tx_id_++;
    ErrorCode rc = WorldDeltaWalBridge::AppendWorldMutations(
        writer_, world_revision, tx_id, mutations, timestamp_ns);
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to append WAL_REC_WORLD_DELTA";
        return rc;
    }
    rc = writer_.Flush();
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to sync WAL1 journal";
        return rc;
    }
    queued_file_offset_ = writer_.GetFileOffset();
    return ErrorCode::SUCCESS;
}

namespace {
// A published partition page is immutable. Identity ordering is also preserved when
// an entity changes partition between two captures.
void CollectChangedPageEntities(const std::map<PartitionId, WorldPartitionChunk>& current,
                                const std::map<PartitionId, WorldPartitionChunk>& other,
                                std::map<PersistentIdentity, const EntityState*>& rows) {
    for (const auto& [pid, bucket] : current) {
        const auto old = other.find(pid);
        const auto* other_bucket = old == other.end() ? nullptr : old->second.get();
        if (bucket.get() == other_bucket) continue;
        for (const auto& [gid, group] : bucket->groups) {
            const WorldPartitionPageGroup* other_group = nullptr;
            if (other_bucket) {
                const auto found = other_bucket->groups.find(gid);
                if (found != other_bucket->groups.end()) other_group = found->second.get();
            }
            if (group.get() == other_group) continue;
            for (const auto& [page_id, page] : group->pages) {
                if (other_group) {
                    const auto found = other_group->pages.find(page_id);
                    if (found != other_group->pages.end() && found->second == page) continue;
                }
                for (const auto& [id, entity] : page->entities) rows.emplace(id, &entity);
            }
        }
    }
}
}

ErrorCode WorldDurableStore::AppendBoundary(const WorldRuntime& runtime, std::string* error_message) {
    return SubmitBoundary(runtime, true, error_message);
}

ErrorCode WorldDurableStore::QueueBoundary(const WorldRuntime& runtime, std::string* error_message) {
    return SubmitBoundary(runtime, false, error_message);
}

ErrorCode WorldDurableStore::SubmitBoundary(const WorldRuntime& runtime, bool wait, std::string* error_message) {
    if (!open_) return ErrorCode::ERR_WAL_WRITE_FAILED;
    if (!wait && !boundary_writer_) {
        try {
            boundary_writer_ = std::make_unique<BoundaryWriter>(*this);
        } catch (const std::system_error& ex) {
            if (error_message) *error_message = ex.what();
            return ErrorCode::ERR_WAL_WRITE_FAILED;
        }
    }
    BoundaryRecord record;
    record.rotate = queued_file_offset_ >= 8 * kWalMaxRecordBytes;
    WorldCheckpoint boundary;
    std::map<PartitionId, WorldPartitionChunk> partitions;
    bool incremental = false;
    std::shared_ptr<const detail::WorldRuntimeAuthorityTag> authority;
    u64 generation{};
    const auto capture = [&](bool allow_delta) {
        std::lock_guard lock(runtime.mutex_);
        authority = runtime.authority_;
        generation = runtime.binding_generation_;
        incremental = allow_delta && last_boundary_ && authority == last_authority_ && generation == last_generation_ &&
            last_boundary_->revision < runtime.current_revision_ && last_boundary_->next_action_id && last_boundary_->next_event_id &&
            last_boundary_->history_floor_revision == runtime.history_floor_revision_ &&
            last_boundary_->history_floor_action_id == runtime.history_floor_action_id_;
        runtime.EnsurePartitionIndexSyncedLocked();
        partitions = runtime.partitions_;
        auto image = runtime.ExportCheckpointLocked(incremental ? &*last_boundary_ : nullptr);
        boundary.Swap(image);
    };
    capture(!record.rotate);
    if (incremental) {
        WorldStateDelta delta;
        auto code = WorldDeltaJournal::ComputeDelta(*last_boundary_, boundary, &delta, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        std::map<PersistentIdentity, const EntityState*> before, after;
        CollectChangedPageEntities(last_partitions_, partitions, before);
        CollectChangedPageEntities(partitions, last_partitions_, after);
        for (const auto& [id, entity] : before) {
            (void)entity;
            if (!after.contains(id)) delta.erased_entities.push_back(id);
        }
        for (const auto& [id, entity] : after) {
            const auto old = before.find(id);
            if (old == before.end() || *old->second != *entity) delta.upserted_entities.push_back(*entity);
        }
        code = WorldDeltaJournal::EncodeDeltaFrame(delta, next_tx_id_, &record.bytes, error_message);
        record.kind = WalRecordType::WAL_REC_WORLD_STATE_DELTA;
        if (code != ErrorCode::SUCCESS) return code;
        if (record.bytes.size() > kWalMaxRecordBytes - sizeof(WalLogRecordHeader)) {
            capture(false);
            record.rotate = true;
        }
    }
    if (!incremental) {
        const auto code = WorldCheckpointCodec::Encode(boundary, &record.bytes, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        if (record.bytes.size() > kWalMaxRecordBytes - sizeof(WalLogRecordHeader)) record.rotate = true;
    }
    record.revision = boundary.revision;
    record.tx_id = next_tx_id_;
    const bool rotate = record.rotate;
    const auto aligned_size = record.AlignedSize();
    std::size_t confirmed = 0;
    const auto result = boundary_writer_ ? boundary_writer_->Submit(std::move(record), wait, error_message) :
        WriteBoundaryBatch(std::span(&record, 1), confirmed, error_message);
    if (result != ErrorCode::SUCCESS) return result;
    if (!rotate) ++next_tx_id_;
    queued_file_offset_ = rotate ? 0 : queued_file_offset_ + aligned_size;
    // Only active actions can acquire another phase. Events and request receipts need no copy in the writer cursor.
    boundary.entities.clear();
    std::erase_if(boundary.actions, [&](const auto& entry) { return !boundary.active_actions.contains(entry.first); });
    boundary.receipts.clear();
    std::vector<WorldEvent>().swap(boundary.events);
    if (!last_boundary_) last_boundary_.emplace();
    last_boundary_->Swap(boundary);
    last_partitions_.swap(partitions);
    last_authority_ = std::move(authority);
    last_generation_ = generation;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldDurableStore::WriteBoundaryBatch(std::span<const BoundaryRecord> records,
        std::size_t& confirmed, std::string* error_message) {
    while (confirmed < records.size()) {
        const auto& first = records[confirmed];
        if (first.rotate) {
            const auto code = WriteRotatedCheckpoint(first.revision, first.bytes, error_message);
            if (code != ErrorCode::SUCCESS) return code;
            ++confirmed;
            std::lock_guard lock(metrics_mutex_);
            ++boundary_metrics_.boundaries;
            continue;
        }
        const auto start = std::chrono::steady_clock::now();
        auto next = confirmed;
        std::size_t bytes = 0, aligned_bytes = 0;
        auto code = ErrorCode::SUCCESS;
        while (next < records.size() && !records[next].rotate) {
            const auto& record = records[next];
            if (record.AlignedSize() > kWalMaxRecordBytes - aligned_bytes) break;
            code = writer_.WriteRawRecord(record.kind, record.tx_id, record.revision, record.bytes);
            if (code != ErrorCode::SUCCESS) break;
            bytes += record.bytes.size();
            aligned_bytes += record.AlignedSize();
            ++next;
        }
        if (code == ErrorCode::SUCCESS) code = writer_.Flush();
        std::lock_guard lock(metrics_mutex_);
        boundary_metrics_.write_and_sync_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (code != ErrorCode::SUCCESS) {
            if (error_message) *error_message = "Failed to commit world boundary";
            return code;
        }
        boundary_metrics_.record_bytes += bytes;
        boundary_metrics_.boundaries += next - confirmed;
        confirmed = next;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldDurableStore::RotateCheckpoint(
        const WorldCheckpoint& checkpoint,
        std::string* error_message) {
    std::vector<u8> document;
    return RotateCheckpointAndExport(checkpoint, document, error_message);
}

ErrorCode WorldDurableStore::RotateCheckpointAndExport(
        const WorldCheckpoint& checkpoint,
        std::vector<u8>& committed_document,
        std::string* error_message) {
    if (!open_) {
        if (error_message) *error_message = "WorldDurableStore is not open";
        return ErrorCode::ERR_WAL_WRITE_FAILED;
    }
    const auto pending = WaitForBoundaries(error_message);
    if (pending != ErrorCode::SUCCESS) return pending;
    std::vector<u8> encoded;
    const ErrorCode enc_rc = WorldCheckpointCodec::Encode(checkpoint, &encoded, error_message);
    if (enc_rc != ErrorCode::SUCCESS) return enc_rc;

    const auto result = WriteRotatedCheckpoint(checkpoint.revision, encoded, error_message);
    if (result == ErrorCode::SUCCESS) {
        last_boundary_.reset();
        last_partitions_.clear();
        queued_file_offset_ = 0;
        committed_document.swap(encoded);
    }
    return result;
}

ErrorCode WorldDurableStore::WriteRotatedCheckpoint(Revision revision, std::span<const u8> encoded,
        std::string* error_message) {
    const auto start = std::chrono::steady_clock::now();
    const std::string meta_tag = core::Sha256::HashPrefixedHex(encoded);
    const std::span<const u8> meta_bytes(
        reinterpret_cast<const u8*>(meta_tag.data()), meta_tag.size());

    ErrorCode rc = writer_.WriteCheckpoint(revision, meta_bytes, true);
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to write WAL_REC_CHECKPOINT_START";
        return rc;
    }
    rc = writer_.Flush();
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to flush WAL_REC_CHECKPOINT_START";
        return rc;
    }

    const auto write_res = core::WriteFileAtomically(
        CheckpointPath().string(),
        [&encoded](std::ostream& out) {
            if (!encoded.empty()) {
                out.write(reinterpret_cast<const char*>(encoded.data()),
                          static_cast<std::streamsize>(encoded.size()));
            }
            return out.good();
        },
        ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    if (write_res.error_code != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to atomically write checkpoint.wlc1";
        return write_res.error_code;
    }

    rc = writer_.WriteCheckpoint(revision, meta_bytes, false);
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to write WAL_REC_CHECKPOINT_END";
        return rc;
    }
    rc = writer_.Finish();
    if (rc != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to finish WAL before rotation";
        return rc;
    }
    // Truncate rotated WAL so subsequent commits start clean after the atomic checkpoint.
    rc = writer_.Open(WalPath().string().c_str(), true);
    if (rc != ErrorCode::SUCCESS) {
        open_ = false;
        if (error_message) *error_message = "Failed to reopen rotated WAL1 journal";
        return rc;
    }
    std::lock_guard lock(metrics_mutex_);
    ++boundary_metrics_.rotations;
    boundary_metrics_.rotation_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldDurableStore::Recover(
        WorldCheckpoint& out_base_checkpoint,
        std::vector<WorldWalDeltaRecord>& out_tail_deltas,
        WorldDurableRecoveryReport* out_report,
        std::string* error_message) {
    const auto pending = WaitForBoundaries(error_message);
    if (pending != ErrorCode::SUCCESS) return pending;
    WorldDurableRecoveryReport report{};
    out_tail_deltas.clear();

    std::error_code ec;
    const auto ckpt_path = CheckpointPath();
    std::string base_hash;
    if (std::filesystem::is_regular_file(ckpt_path, ec)) {
        std::ifstream in(ckpt_path, std::ios::binary);
        if (!in.is_open()) {
            if (error_message) *error_message = "Failed to open checkpoint.wlc1";
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        std::vector<u8> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        WorldCheckpoint decoded;
        const ErrorCode dec_rc = WorldCheckpointCodec::Decode(bytes, &decoded, error_message);
        if (dec_rc != ErrorCode::SUCCESS) return dec_rc;
        out_base_checkpoint.Swap(decoded);
        base_hash = core::Sha256::HashPrefixedHex(bytes);
        report.has_checkpoint = true;
        report.checkpoint_revision = out_base_checkpoint.revision;
        report.recovered_revision = out_base_checkpoint.revision;
    }

    const auto wal_path = WalPath();
    if (std::filesystem::is_regular_file(wal_path, ec)) {
        const bool was_open = open_;
        if (was_open) Close();

        WalReader reader;
        const ErrorCode open_rc = reader.Open(wal_path.string().c_str());
        if (open_rc != ErrorCode::SUCCESS) {
            if (error_message) *error_message = "Failed to open journal.wal1 for recovery";
            return open_rc;
        }
        ParsedWalRecord rec;
        WalReadStatus st = WalReadStatus::END_OF_FILE;
        u64 published_at = 0;
        if (!base_hash.empty()) {
            while (reader.ReadNextRecord(rec) == WalReadStatus::RECORD_OK) {
                if (rec.header.record_type == WalRecordType::WAL_REC_CHECKPOINT_START && rec.payload.size() == base_hash.size() &&
                    std::equal(base_hash.begin(), base_hash.end(), rec.payload.begin()))
                    published_at = reader.GetReadCursor();
            }
            reader.SeekToStart();
        }
        while ((st = reader.ReadNextRecord(rec)) == WalReadStatus::RECORD_OK) {
            if (reader.GetReadCursor() <= published_at) continue;
            if (rec.header.transaction_id >= next_tx_id_) {
                next_tx_id_ = rec.header.transaction_id + 1;
            }
            if (rec.header.record_type == WalRecordType::WAL_REC_WORLD_STATE_DELTA) {
                if (report.has_checkpoint && rec.header.world_revision <= report.checkpoint_revision) continue;
                WorldStateDelta delta;
                const auto drc = WorldDeltaJournal::DecodeDeltaFrame(rec.payload, rec.header.transaction_id, &delta);
                if (!report.has_checkpoint || !out_tail_deltas.empty() || drc != ErrorCode::SUCCESS ||
                    delta.target_revision != rec.header.world_revision ||
                    WorldDeltaJournal::ApplyDelta(&out_base_checkpoint, delta, error_message) != ErrorCode::SUCCESS) {
                    if (error_message && error_message->empty()) *error_message = "Invalid incremental world boundary";
                    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                }
                report.recovered_revision = report.checkpoint_revision = out_base_checkpoint.revision;
                ++report.replayed_delta_records;
                continue;
            }
            if (rec.header.record_type == WalRecordType::WAL_REC_WORLD_BOUNDARY) {
                if (report.has_checkpoint && rec.header.world_revision < report.checkpoint_revision) continue;
                WorldCheckpoint boundary;
                const auto rc = WorldCheckpointCodec::Decode(rec.payload, &boundary, error_message);
                if (rc != ErrorCode::SUCCESS || boundary.revision != rec.header.world_revision ||
                    (report.has_checkpoint && boundary.address != out_base_checkpoint.address)) {
                    if (error_message) *error_message = "Invalid adopted boundary in world journal";
                    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                }
                out_base_checkpoint.Swap(boundary);
                out_tail_deltas.clear();
                report.has_checkpoint = true;
                report.checkpoint_revision = report.recovered_revision = rec.header.world_revision;
                ++report.replayed_delta_records;
                continue;
            }
            if (rec.header.record_type != WalRecordType::WAL_REC_WORLD_DELTA) continue;
            if (report.has_checkpoint && rec.header.world_revision <= report.checkpoint_revision) continue;
            std::vector<StateMutation> muts;
            const ErrorCode mrc = WorldDeltaWalBridge::DecodeMutations(rec.payload, muts);
            if (mrc != ErrorCode::SUCCESS) {
                if (error_message) *error_message = "Corrupted WMD1 payload inside verified WAL1 frame";
                reader.Close();
                return mrc;
            }
            if (rec.header.world_revision > report.recovered_revision) {
                report.recovered_revision = rec.header.world_revision;
            }
            out_tail_deltas.push_back(WorldWalDeltaRecord{
                rec.header.world_revision,
                rec.header.transaction_id,
                std::move(muts)});
            ++report.replayed_delta_records;
        }
        const u64 valid_end = reader.GetReadCursor();
        const u64 file_sz = reader.GetFileSize();
        reader.Close();

        if (st != WalReadStatus::END_OF_FILE) {
            if (st == WalReadStatus::CORRUPTED_HEADER && IsIncompleteRecord(wal_path, valid_end, file_sz)) {
                // LLD-K08 torn-tail truncation to last valid 4KiB sector boundary.
                if (valid_end < file_sz) {
                    report.truncated_tail_bytes = static_cast<std::size_t>(file_sz - valid_end);
                    std::filesystem::resize_file(wal_path, valid_end, ec);
                    if (ec) {
                        if (error_message) *error_message = "Failed to truncate torn WAL tail: " + ec.message();
                        return ErrorCode::ERR_WAL_WRITE_FAILED;
                    }
                }
            } else {
                if (error_message) *error_message = "Unrecoverable WAL read error during crash recovery";
                return wal_detail::ReadError(st);
            }
        }

        if (was_open) {
            const ErrorCode reopen_rc = writer_.Open(wal_path.string().c_str(), false);
            if (reopen_rc != ErrorCode::SUCCESS) {
                if (error_message) *error_message = "Failed to reopen journal.wal1 after recovery";
                return reopen_rc;
            }
            open_ = true;
        }
    }

    if (out_report) *out_report = report;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldDurableStore::ReplayDeltasOntoRuntime(
        WorldRuntime& runtime,
        const std::vector<WorldWalDeltaRecord>& deltas,
        std::string* error_message) {
    for (const auto& delta : deltas) {
        if (delta.mutations.empty()) continue;
        WorldTransaction tx = runtime.BeginTransaction();
        std::set<PersistentIdentity> staged_created;
        for (const auto& mut : delta.mutations) {
            if (!runtime.HasEntityInTx(tx, mut.entity) && !staged_created.contains(mut.entity)) {
                const ErrorCode crc = runtime.CreateEntityInTx(
                    tx, WorldRuntime::DefaultPartitionFor(mut.entity), mut.entity, {});
                if (crc != ErrorCode::SUCCESS) {
                    if (error_message) *error_message = "Failed to stage missing entity during WAL replay";
                    return crc;
                }
                staged_created.insert(mut.entity);
            }
            const ErrorCode mrc = runtime.MutateInTx(tx, mut);
            if (mrc != ErrorCode::SUCCESS) {
                if (error_message) *error_message = "Failed to stage mutation during WAL replay";
                return mrc;
            }
        }
        const ErrorCode commit_rc = runtime.CommitTransaction(tx, error_message);
        if (commit_rc != ErrorCode::SUCCESS) return commit_rc;
    }
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::kernel
