#include <worldloom/kernel/world_migration_source.hpp>
#include "../support/independent_sha256.hpp"
#include "../support/checkpoint_schema2_compatibility.hpp"
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {
using namespace worldloom::kernel;
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}
bool Equal(std::span<const u8> left, std::span<const u8> right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end());
}
std::string Text(std::span<const u8> input) {
    if (input.empty()) return {};
    return {reinterpret_cast<const char*>(input.data()), input.size()};
}
unsigned Nibble(char value) {
    if (value >= '0' && value <= '9') return static_cast<unsigned>(value - '0');
    Require(value >= 'a' && value <= 'f', "独立十六进制样本字符有效");
    return static_cast<unsigned>(value - 'a' + 10);
}
std::vector<u8> Bytes(std::string_view input) {
    Require(input.size() % 2 == 0, "独立原字节样本宽度有效");
    std::vector<u8> result;
    result.reserve(input.size() / 2);
    for (std::size_t index = 0; index < input.size(); index += 2)
        result.push_back(static_cast<u8>((Nibble(input[index]) << 4) | Nibble(input[index + 1])));
    return result;
}
u64 Little(std::span<const u8> input, std::size_t offset, unsigned width) {
    Require(width <= 8 && offset <= input.size() && width <= input.size() - offset,
        "独立帧字段读取范围有效");
    u64 result = 0;
    for (unsigned index = 0; index != width; ++index)
        result |= static_cast<u64>(input[offset + index]) << (8 * index);
    return result;
}
void Put(std::vector<u8>& output, u64 value, unsigned width) {
    for (unsigned index = 0; index != width; ++index)
        output.push_back(static_cast<u8>(value >> (8 * index)));
}
void Set(std::vector<u8>& output, std::size_t offset, u64 value, unsigned width) {
    Require(offset <= output.size() && width <= output.size() - offset, "独立错误样本写入范围有效");
    for (unsigned index = 0; index != width; ++index)
        output[offset + index] = static_cast<u8>(value >> (8 * index));
}
u64 Checksum(std::span<const u8> input) {
    u64 result = 14695981039346656037ull;
    for (auto byte : input) { result ^= byte; result *= 1099511628211ull; }
    return result;
}
// 外帧独立按WLJ1布局构造，拒绝控制不经过受测追加器。
std::vector<u8> Frame(std::span<const u8> checkpoint) {
    const auto schema = Little(checkpoint, 4, 4);
    Require(schema == 2 || schema == 3, "独立完整原帧构造仅接受实际已知WLC1布局");
    // schema3载荷先保存1B profile，再保存schema2共有的世界语境。
    const std::size_t revision_offset = schema == 3 ? 61 : 60;
    std::vector<u8> result;
    Put(result, 0x314A4C57, 4); Put(result, schema, 4);
    Put(result, Little(checkpoint, revision_offset, 8), 8); Put(result, checkpoint.size(), 8);
    Put(result, Checksum(checkpoint), 8);
    result.insert(result.end(), checkpoint.begin(), checkpoint.end());
    return result;
}
std::vector<u8> Joined(std::span<const u8> first, std::span<const u8> last) {
    std::vector<u8> result(first.begin(), first.end());
    result.insert(result.end(), last.begin(), last.end());
    return result;
}
WorldCheckpoint Decode(std::span<const u8> input) {
    WorldCheckpoint point;
    Require(WorldCheckpointCodec::Decode(input, &point) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS, "独立来源具有完整合法检查点");
    return WorldCheckpoint(point);
}
std::vector<u8> Encode(const WorldCheckpoint& point) {
    Require(WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS, "正式来源边界完整有效");
    std::vector<u8> result;
    Require(WorldCheckpointCodec::Encode(point, &result) == ErrorCode::SUCCESS, "正式来源编码成功");
    return result;
}
void Metadata(const WorldMigrationSource& source, const WorldCheckpoint& expected,
    std::span<const u8> original, WorldMigrationSourceKind kind) {
    Require(source.HasValue() && source.Describe() != nullptr && source.Checkpoint() != nullptr,
        "成功来源交付拥有型完整值");
    const auto& description = *source.Describe();
    Check(description.kind == kind && description.schema_version == expected.schema_version &&
        description.profile == expected.profile && description.address == expected.address &&
        description.time_domain == expected.time_domain && description.definition_version == expected.definition_version &&
        description.time_domain_version == expected.time_domain_version && description.revision == expected.revision &&
        description.time == expected.time, "来源元数据逐字段对应实际所选边界");
    Check(*source.Checkpoint() == expected && Equal(source.CheckpointBytes(), original) &&
        description.checkpoint_bytes == original.size(), "来源保留完整检查点值和所选原WLC1字节");
}
void Document(const WorldMigrationSource& source, const WorldCheckpoint& expected,
    std::span<const u8> original) {
    Metadata(source, expected, original, WorldMigrationSourceKind::WLC1_DOCUMENT);
    const auto& description = *source.Describe();
    const auto digest = worldloom::tests::IndependentSHA256(original);
    Check(!description.journal && !source.FirstFrame() && !source.LastFrame() &&
        description.checkpoint_bytes == description.complete_prefix_bytes &&
        description.checkpoint_bytes == description.actual_bytes && description.checkpoint_sha256 == digest &&
        description.complete_prefix_sha256 == digest && description.actual_sha256 == digest,
        "WLC1三项长度与独立摘要相等且没有日志统计或视图");
}
void Boundary(const WorldCapturedJournalFrameBoundary& boundary, u64 begin, u64 end,
    const WorldCheckpoint& point) {
    Check(boundary.begin == begin && boundary.end == end && boundary.schema_version == point.schema_version &&
        boundary.revision == point.revision, "日志段边界使用原输入偏移和实际帧头字段");
}
void View(const WorldCapturedJournalFrameView& view, u64 begin, u64 end,
    const WorldCheckpoint& point, std::span<const u8> original) {
    Check(view.begin == begin && view.end == end && view.schema_version == point.schema_version &&
        view.revision == point.revision && Equal(view.bytes, original) &&
        Equal(view.checkpoint_bytes, original.subspan(32)) &&
        view.checkpoint_bytes.data() == view.bytes.data() + 32,
        "只读帧视图保留完整原帧及其中的原WLC1字节");
}
void Journal(const WorldMigrationSource& source, const WorldCheckpoint& first, const WorldCheckpoint& last,
    std::span<const u8> first_frame, std::span<const u8> last_frame, u64 last_begin, u64 complete_bytes,
    u64 actual_bytes, u64 count, u64 attempts, bool tail, std::span<const u8> actual_input) {
    Metadata(source, last, last_frame.subspan(32), WorldMigrationSourceKind::WLJ1_SEGMENT);
    const auto& description = *source.Describe();
    Require(description.journal && source.FirstFrame() && source.LastFrame(), "WLJ1交付首末帧和段统计");
    const auto& segment = *description.journal;
    Boundary(segment.first, 0, first_frame.size(), first);
    Boundary(segment.last, last_begin, complete_bytes, last);
    View(*source.FirstFrame(), 0, first_frame.size(), first, first_frame);
    View(*source.LastFrame(), last_begin, complete_bytes, last, last_frame);
    Check(segment.complete_frames == count && segment.frame_attempts == attempts && segment.truncated_tail == tail &&
        description.complete_prefix_bytes == complete_bytes && description.actual_bytes == actual_bytes &&
        actual_input.size() == actual_bytes && complete_bytes <= actual_input.size() &&
        description.checkpoint_sha256 == worldloom::tests::IndependentSHA256(last_frame.subspan(32)) &&
        description.complete_prefix_sha256 == worldloom::tests::IndependentSHA256(actual_input.first(complete_bytes)) &&
        description.actual_sha256 == worldloom::tests::IndependentSHA256(actual_input),
        "日志完整前缀、实际尾输入和末WLC1分别绑定独立长度与SHA");
    if (count == 1) Check(source.FirstFrame()->bytes.data() == source.LastFrame()->bytes.data() &&
        source.FirstFrame()->checkpoint_bytes.data() == source.LastFrame()->checkpoint_bytes.data(),
        "单帧首末视图共享同一份拥有字节");
}
void EmptyAndSHA() {
    static_assert(!std::is_copy_constructible_v<WorldMigrationSource>);
    static_assert(!std::is_copy_assignable_v<WorldMigrationSource>);
    static_assert(!std::is_constructible_v<WorldMigrationSource, WorldMigrationSourceDescriptor>);
    static_assert(noexcept(std::declval<WorldMigrationSource&>().Swap(std::declval<WorldMigrationSource&>())));
    static_assert(SHA256::kDigestSize == 32);
    WorldMigrationSource source, other;
    Check(!source.HasValue() && !source.Describe() && !source.Checkpoint() && source.CheckpointBytes().empty() &&
        !source.FirstFrame() && !source.LastFrame(), "默认来源为空并且所有只读视图一致");
    source.Swap(other); source.Swap(source);
    Check(!source.HasValue() && !other.HasValue(), "空来源交换和自身交换保持有效空状态");
    Check(kWorldMigrationSourceMaxBytes == std::numeric_limits<u64>::max() / 8,
        "公开SHA最大字节配置不允许位长度环绕");
    Check(SHA256::Hash(std::string_view{}) == worldloom::tests::IndependentSHA256(std::string_view{}) &&
        SHA256::Hash(std::string_view{"abc"}) == worldloom::tests::IndependentSHA256(std::string_view{"abc"}),
        "SHA空串和abc使用独立标准向量");
    constexpr std::string_view multiple = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    SHA256 blocks;
    for (const auto byte : multiple) blocks.Update(std::string_view(&byte, 1));
    Check(blocks.Finalize() == worldloom::tests::IndependentSHA256(multiple),
        "SHA逐字节更新跨填充块符合标准向量");
    const std::string a64(64, 'a'), thousand(1000, 'a'); SHA256 million;
    Check(SHA256::Hash(std::string_view(a64)) == worldloom::tests::IndependentSHA256(std::string_view(a64)),
        "SHA恰好64字节的数据块与独立向量相同");
    for (unsigned index = 0; index != 1000; ++index) million.Update(std::string_view(thousand));
    Check(million.Finalize() == worldloom::tests::IndependentSHA256(std::string(1000000, 'a')),
        "SHA百万a向量覆盖多块增量更新");
    SHA256 actual; actual.Update(std::string_view("abc")); SHA256 prefix(actual);
    Check(prefix.Finalize() == worldloom::tests::IndependentSHA256(std::string_view{"abc"}),
        "完整前缀SHA可在上下文副本上完成");
    actual.Update(multiple.substr(3));
    Check(actual.Finalize() == worldloom::tests::IndependentSHA256(multiple),
        "完成前缀副本不破坏后续实际输入上下文");
}
void LegacySources() {
    const auto& samples = worldloom::tests::checkpoint_schema2_compatibility::samples;
    for (std::size_t index = 0; index != samples.size(); ++index) {
        const auto input = samples[index].bytes; const auto expected = Decode(input); const auto frame = Frame(input);
        for (unsigned mode = 0; mode != 4; ++mode) {
            WorldMigrationSource source; std::string diagnostic;
            std::istringstream stream(Text(mode < 2 ? input : std::span<const u8>(frame)), std::ios::binary);
            const auto code = mode == 0 ? WorldMigrationSourceCapture::CaptureCheckpoint(input, &source, &diagnostic)
                : mode == 1 ? WorldMigrationSourceCapture::CaptureCheckpointFromStream(stream, &source, &diagnostic)
                : mode == 2 ? WorldMigrationSourceCapture::CaptureJournal(frame, &source, &diagnostic)
                : WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source, &diagnostic);
            Require(code == ErrorCode::SUCCESS, "四份原schema2字面数组经四入口捕获");
            if (mode < 2) Document(source, expected, input);
            else Journal(source, expected, expected, frame, frame, 0, frame.size(), frame.size(), 1, 1, false,
                frame);
            WorldRuntime restored(expected.address, expected.time_domain, expected.time,
                expected.definition_version, expected.time_domain_version);
            Require(restored.RestoreCheckpoint(*source.Checkpoint()) == ErrorCode::SUCCESS &&
                restored.ExportCheckpoint() == expected, "所选旧边界经正式恢复形成完整世界");
            for (const auto& [key, receipt] : expected.receipts) {
                const auto before = restored.ExportCheckpoint();
                const auto repeated = receipt.kind == RequestKind::SUBMIT_ACTION ? restored.SubmitAction(receipt.request)
                    : receipt.kind == RequestKind::START_LONG_ACTION ? restored.StartLongAction(receipt.request)
                    : restored.AdvanceLongAction(receipt.request.action_id, receipt.request.requested_state,
                        receipt.request.at_time.value_or(expected.time), key);
                Check(repeated == receipt.receipt && restored.ExportCheckpoint() == before,
                    "来源恢复后原请求只复用原回执，不重放效果");
            }
        }
    }
}
void LegacySegmentsAndTails() {
    const auto& samples = worldloom::tests::checkpoint_schema2_compatibility::samples;
    for (unsigned scene = 0; scene != 2; ++scene) {
        const auto first = Decode(samples[scene * 2].bytes), last = Decode(samples[scene * 2 + 1].bytes);
        const auto first_frame = Frame(samples[scene * 2].bytes), last_frame = Frame(samples[scene * 2 + 1].bytes);
        for (bool repeat : {false, true}) {
            const auto input = Joined(repeat ? last_frame : first_frame, last_frame);
            for (bool from_stream : {false, true}) {
                WorldMigrationSource source; std::istringstream stream(Text(input), std::ios::binary);
                Require((from_stream ? WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)
                    : WorldMigrationSourceCapture::CaptureJournal(input, &source)) == ErrorCode::SUCCESS,
                    "两个参考世界完整两帧与重复原帧捕获成功");
                Journal(source, repeat ? last : first, last, repeat ? last_frame : first_frame, last_frame,
                    repeat ? last_frame.size() : first_frame.size(), input.size(), input.size(), 2, 2, false,
                    input);
            }
        }
    }
    const auto first = Decode(samples[0].bytes), last = Decode(samples[1].bytes);
    const auto first_frame = Frame(samples[0].bytes), last_frame = Frame(samples[1].bytes);
    const auto complete = Joined(first_frame, last_frame);
    struct Tail { std::size_t bytes; };
    constexpr std::array<Tail, 6> tails{{{1}, {31}, {32}, {43}, {56}, {111}}};
    for (const auto& tail : tails) {
        for (bool from_stream : {false, true}) {
            const auto input = Joined(complete, std::span<const u8>(last_frame).first(tail.bytes));
            WorldMigrationSource source; std::istringstream stream(Text(input), std::ios::binary);
            Require((from_stream ? WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)
                : WorldMigrationSourceCapture::CaptureJournal(input, &source)) == ErrorCode::SUCCESS,
                "完整前缀后不同头载荷截断位置均保留真实来源");
            Journal(source, first, last, first_frame, last_frame, first_frame.size(), complete.size(), input.size(),
                2, 3, true, input);
        }
    }
    auto different = Joined(complete, std::span<const u8>(last_frame).first(111)); different.back() ^= 1;
    WorldMigrationSource changed;
    Require(WorldMigrationSourceCapture::CaptureJournal(different, &changed) == ErrorCode::SUCCESS,
        "实际未完成尾的不同内容仍可捕获同一完整边界");
    Journal(changed, first, last, first_frame, last_frame, first_frame.size(), complete.size(), different.size(), 2, 3,
        true, different);
}
struct SavedSource {
    WorldMigrationSourceDescriptor description;
    WorldCheckpoint point;
    std::vector<u8> checkpoint, first, last;
    const WorldMigrationSourceDescriptor* description_address;
    const WorldCheckpoint* point_address;
    const u8* checkpoint_address;
    explicit SavedSource(const WorldMigrationSource& source)
        : description(*source.Describe()), point(*source.Checkpoint()),
          checkpoint(source.CheckpointBytes().begin(), source.CheckpointBytes().end()),
          description_address(source.Describe()), point_address(source.Checkpoint()),
          checkpoint_address(source.CheckpointBytes().data()) {
        if (source.FirstFrame()) first.assign(source.FirstFrame()->bytes.begin(), source.FirstFrame()->bytes.end());
        if (source.LastFrame()) last.assign(source.LastFrame()->bytes.begin(), source.LastFrame()->bytes.end());
    }
};
void Unchanged(const WorldMigrationSource& source, const SavedSource& old) {
    Metadata(source, old.point, old.checkpoint, old.description.kind);
    const auto& description = *source.Describe();
    Check(source.Describe() == old.description_address && source.Checkpoint() == old.point_address &&
        source.CheckpointBytes().data() == old.checkpoint_address &&
        description == old.description &&
        description.checkpoint_sha256 == old.description.checkpoint_sha256 &&
        description.complete_prefix_bytes == old.description.complete_prefix_bytes &&
        description.complete_prefix_sha256 == old.description.complete_prefix_sha256 &&
        description.actual_bytes == old.description.actual_bytes && description.actual_sha256 == old.description.actual_sha256 &&
        description.journal.has_value() == old.description.journal.has_value(),
        "拒绝保护旧来源所有权、原字节、完整边界和摘要");
    if (old.description.journal) {
        Require(source.FirstFrame() && source.LastFrame() && description.journal, "拒绝后旧日志视图仍有效");
        Check(Equal(source.FirstFrame()->bytes, old.first) && Equal(source.LastFrame()->bytes, old.last) &&
            description.journal->complete_frames == old.description.journal->complete_frames &&
            description.journal->frame_attempts == old.description.journal->frame_attempts &&
            description.journal->truncated_tail == old.description.journal->truncated_tail,
            "拒绝保留旧来源完整首末帧及段统计");
    }
}
void RejectJournal(std::span<const u8> input, ErrorCode expected = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
    const WorldMigrationSourceReadOptions& options = {}) {
    const auto old_frame = Frame(worldloom::tests::checkpoint_schema2_compatibility::valley_pending);
    const std::vector<u8> original(input.begin(), input.end());
    for (bool from_stream : {false, true}) {
        WorldMigrationSource source;
        Require(WorldMigrationSourceCapture::CaptureJournal(old_frame, &source) == ErrorCode::SUCCESS,
            "拒绝控制先持有非空旧日志来源");
        const SavedSource old(source); std::string diagnostic;
        std::istringstream stream(Text(input), std::ios::binary);
        const auto code = from_stream ? WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source, &diagnostic, options)
            : WorldMigrationSourceCapture::CaptureJournal(input, &source, &diagnostic, options);
        Check(code == expected, "坏全段不得交付较早完整来源");
        Unchanged(source, old);
        Check(Equal(input, original), "拒绝不改变借用原日志字节");
        Check(WorldMigrationSourceCapture::CaptureJournal(old_frame, &source) == ErrorCode::SUCCESS,
            "来源拒绝后合法原输入可立即重试");
    }
}
void ThreeCompleteFrames() {
    namespace legacy = worldloom::tests::checkpoint_schema2_compatibility;
    const auto first = Decode(legacy::station_pending), last = Decode(legacy::station_completed);
    const auto first_frame = Frame(legacy::station_pending), last_frame = Frame(legacy::station_completed);
    const auto doubled = Joined(first_frame, first_frame), input = Joined(doubled, last_frame);
    Require(input.size() == 5301 && doubled.size() == 3466, "独立三帧布局保留两个首帧和一个末帧的实际长度");
    for (bool from_stream : {false, true}) {
        WorldMigrationSource source;
        Require(WorldMigrationSourceCapture::CaptureCheckpoint(legacy::valley_pending, &source) == ErrorCode::SUCCESS,
            "三帧控制具有另一个非空旧来源");
        std::istringstream stream(Text(input), std::ios::binary);
        Require((from_stream ? WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)
            : WorldMigrationSourceCapture::CaptureJournal(input, &source)) == ErrorCode::SUCCESS,
            "原pending、重复pending和completed三个完整帧全部验收成功");
        Journal(source, first, last, first_frame, last_frame, 2 * first_frame.size(), input.size(), input.size(), 3, 3,
            false, input);
        Check(source.FirstFrame()->bytes.data() != source.LastFrame()->bytes.data() &&
            source.FirstFrame()->revision == first.revision && source.LastFrame()->revision == last.revision &&
            !Equal(source.FirstFrame()->checkpoint_bytes, source.LastFrame()->checkpoint_bytes),
            "第三次接受仍保留首原帧，并将末原帧从重复pending替换为completed");
    }
    auto wrong_checksum = first_frame; wrong_checksum[24] ^= 1;
    Require(Decode(std::span<const u8>(wrong_checksum).subspan(32)) == first &&
        Little(wrong_checksum, 24, 8) != Checksum(std::span<const u8>(wrong_checksum).subspan(32)),
        "中间校验错误控制仍持有合法完整WLC1，仅外帧校验值错误");
    RejectJournal(Joined(Joined(first_frame, wrong_checksum), last_frame));
    std::vector<u8> invalid_checkpoint(legacy::station_pending.begin(), legacy::station_pending.end());
    Set(invalid_checkpoint, 76, 0, 8);
    Set(invalid_checkpoint, 16, Checksum(std::span<const u8>(invalid_checkpoint).subspan(24)), 8);
    WorldCheckpoint invalid;
    Require(WorldCheckpointCodec::Decode(invalid_checkpoint, &invalid) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(invalid) != ErrorCode::SUCCESS,
        "中间语义错误控制结构可解码且内校验正确，下一个持久身份为零");
    const auto wrong_semantic = Frame(invalid_checkpoint);
    Require(Little(wrong_semantic, 24, 8) == Checksum(std::span<const u8>(wrong_semantic).subspan(32)),
        "中间语义错误控制具有正确外帧校验，不能由checksum失败替代语义检查");
    RejectJournal(Joined(Joined(first_frame, wrong_semantic), last_frame));
}
void IndependentRawOrder() {
    // 固定schema2原文档由独立布局构造；不使用被测codec形成期望。
    const auto canonical = Bytes(
        "574c433102000000e300000000000000c90b970144d70fc9b6030000000000000100000000000000070000000200000000000000"
        "03000000000000000100000000000000000000000000000002000000000000000100000000000000020000000000000001000000"
        "00000000010000000000000002000000000000001f000000020b0000000000000043000000021300000000000000000000000000"
        "0000000000000000000000000000000000000100000000000000010000000000000001b6030000000000000100000000000000"
        "0100000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
    const auto reordered = Bytes(
        "574c433102000000e30000000000000079fba885f8d876c3b6030000000000000100000000000000070000000200000000000000"
        "03000000000000000100000000000000000000000000000002000000000000000100000000000000020000000000000001000000"
        "0000000001000000000000000200000000000000430000000213000000000000001f000000020b00000000000000000000000000"
        "0000000000000000000000000000000000000100000000000000010000000000000001b6030000000000000100000000000000"
        "0100000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
    Require(canonical.size() == 251 && reordered.size() == 251 && canonical != reordered,
        "两份独立251字节原文档字段次序不同");
    WorldRuntime world({950, 1}, 7, 0, 2, 3);
    Require(world.CreateEntity({1}, {{31, PropertyValue(i64{11})}, {67, PropertyValue(i64{19})}}).Succeeded(),
        "正式生成独立原文档所描述的双字段实体");
    const auto expected = world.ExportCheckpoint();
    Require(Decode(canonical) == expected && Decode(reordered) == expected && Encode(expected) == canonical,
        "两份独立原文档解码为同一真实状态，规范编码不等于乱序原字节");
    for (unsigned order = 0; order != 2; ++order) {
        const auto& input = order == 0 ? canonical : reordered; const auto frame = Frame(input);
        for (unsigned mode = 0; mode != 4; ++mode) {
            WorldMigrationSource source; std::istringstream stream(Text(mode < 2 ? input : frame), std::ios::binary);
            Require((mode == 0 ? WorldMigrationSourceCapture::CaptureCheckpoint(input, &source)
                : mode == 1 ? WorldMigrationSourceCapture::CaptureCheckpointFromStream(stream, &source)
                : mode == 2 ? WorldMigrationSourceCapture::CaptureJournal(frame, &source)
                : WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)) == ErrorCode::SUCCESS,
                "规范和乱序原字节分别通过四入口");
            if (mode < 2) Document(source, expected, input);
            else Journal(source, expected, expected, frame, frame, 0, frame.size(), frame.size(), 1, 1, false,
                frame);
        }
    }
    const auto first = Frame(canonical), last = Frame(reordered);
    RejectJournal(Joined(first, last));
    RejectJournal(Joined(last, first));
    WorldMigrationSource repeat; const auto doubled = Joined(last, last);
    Require(WorldMigrationSourceCapture::CaptureJournal(doubled, &repeat) == ErrorCode::SUCCESS,
        "乱序原帧的确切重复仍被接受");
    Journal(repeat, expected, expected, last, last, last.size(), doubled.size(), doubled.size(), 2, 2, false,
        doubled);
    auto invalid = canonical; Set(invalid, 76, 0, 8); Set(invalid, 16, Checksum(std::span<const u8>(invalid).subspan(24)), 8);
    WorldCheckpoint malformed;
    Require(WorldCheckpointCodec::Decode(invalid, &malformed) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(malformed) != ErrorCode::SUCCESS,
        "结构可解码但下一个持久身份为零的独立源区分完整语义校验");
    WorldMigrationSource source;
    Require(WorldMigrationSourceCapture::CaptureCheckpoint(reordered, &source) == ErrorCode::SUCCESS,
        "语义拒绝控制持有非空旧来源");
    const SavedSource old(source);
    Check(WorldMigrationSourceCapture::CaptureCheckpoint(invalid, &source) != ErrorCode::SUCCESS,
        "单WLC1捕获不能只执行结构解码");
    Unchanged(source, old); RejectJournal(Frame(invalid));
}
void InvalidJournalSuffixes() {
    const auto& samples = worldloom::tests::checkpoint_schema2_compatibility::samples;
    const auto first = Frame(samples[0].bytes), last = Frame(samples[1].bytes);
    RejectJournal(std::span<const u8>{}, ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED);
    RejectJournal(std::span<const u8>(first).first(31), ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED);
    RejectJournal(std::span<const u8>(first).first(111), ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED);
    RejectJournal(Joined(last, first));
    auto early = first; early.back() ^= 1; RejectJournal(Joined(early, last));
    auto bad_last = last; bad_last.back() ^= 1; RejectJournal(Joined(first, bad_last));
    for (unsigned failure = 0; failure != 7; ++failure) {
        std::vector<u8> header(last.begin(), last.begin() + 32);
        if (failure == 0) header[0] ^= 1;
        if (failure == 1) Set(header, 4, 99, 4);
        if (failure == 2) Set(header, 16, 0, 8);
        if (failure == 3) Set(header, 16, kWorldCheckpointJournalMaxDocumentBytes + 1, 8);
        if (failure == 4) Set(header, 16, std::numeric_limits<u64>::max(), 8);
        if (failure == 5) { header = last; Set(header, 8, Little(last, 8, 8) + 1, 8); }
        if (failure == 6) { header = last; Set(header, 4, 3, 4); }
        RejectJournal(Joined(first, header));
    }
    const auto complete = Joined(first, last);
    RejectJournal(complete, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, {.max_total_bytes = complete.size() - 1});
    RejectJournal(complete, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, {.max_frames = 1});
    RejectJournal(Joined(complete, std::array<u8, 1>{0x47}), ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, {.max_frames = 2});
    for (const auto options : {WorldMigrationSourceReadOptions{0, 1}, WorldMigrationSourceReadOptions{10000, 0},
        WorldMigrationSourceReadOptions{kWorldMigrationSourceMaxBytes + 1, 4096}})
        RejectJournal(complete, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, options);
    WorldMigrationSource source;
    Require(WorldMigrationSourceCapture::CaptureJournal(complete, &source, nullptr,
        {.max_total_bytes = complete.size(), .max_frames = 2}) == ErrorCode::SUCCESS,
        "精确总字节和尝试额度可以采用全部完整输入");
    Require(WorldMigrationSourceCapture::CaptureJournal(complete, &source, nullptr,
        {.max_total_bytes = kWorldMigrationSourceMaxBytes, .max_frames = 2}) == ErrorCode::SUCCESS,
        "SHA最大合法配置只使用真实有限输入");
}
void BorrowingAndLifetime() {
    const auto& samples = worldloom::tests::checkpoint_schema2_compatibility::samples;
    const auto expected = Decode(samples[0].bytes); const auto frame = Frame(samples[0].bytes);
    WorldMigrationSource source;
    Require(WorldMigrationSourceCapture::CaptureJournal(frame, &source) == ErrorCode::SUCCESS,
        "借用控制先拥有单帧来源");
    const SavedSource old(source); const auto borrowed = source.CheckpointBytes();
    Check(WorldMigrationSourceCapture::CaptureCheckpoint(borrowed, &source, nullptr,
        {.max_total_bytes = borrowed.size() - 1}) != ErrorCode::SUCCESS,
        "借用旧输出作为输入的额度失败保持完整来源");
    Unchanged(source, old);
    Require(WorldMigrationSourceCapture::CaptureCheckpoint(borrowed, &source) == ErrorCode::SUCCESS,
        "借用旧来源内部WLC1准备结束后才替换同一输出");
    Document(source, expected, samples[0].bytes);
    Require(WorldMigrationSourceCapture::CaptureJournal(frame, &source) == ErrorCode::SUCCESS,
        "借用原帧控制重新捕获完整日志");
    const SavedSource old_frame(source); const auto borrowed_frame = source.FirstFrame()->bytes;
    Check(WorldMigrationSourceCapture::CaptureJournal(borrowed_frame, &source, nullptr,
        {.max_total_bytes = borrowed_frame.size() - 1}) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
        "借用旧输出原帧失败仍保持原帧和Checkpoint");
    Unchanged(source, old_frame);
    Require(WorldMigrationSourceCapture::CaptureJournal(borrowed_frame, &source) == ErrorCode::SUCCESS,
        "借用同一旧输出原帧可以成功替换输出");
    Journal(source, expected, expected, frame, frame, 0, frame.size(), frame.size(), 1, 1, false,
        frame);
    const auto previous_view = *source.FirstFrame(); const auto* previous_description = source.Describe();
    WorldMigrationSource destination;
    Require(WorldMigrationSourceCapture::CaptureCheckpoint(samples[1].bytes, &destination) == ErrorCode::SUCCESS,
        "交换目标持有另一个非空来源");
    source.Swap(destination);
    Check(destination.Describe() == previous_description && destination.FirstFrame()->bytes.data() == previous_view.bytes.data() &&
        Equal(previous_view.bytes, frame) && Equal(destination.CheckpointBytes(), samples[0].bytes),
        "交换转移完整拥有关系，旧帧视图由新拥有者保持");
    Document(source, Decode(samples[1].bytes), samples[1].bytes);
    WorldCheckpoint copied; std::vector<u8> copied_frame; WorldMigrationSourceDescriptor copied_description;
    {
        std::vector<u8> temporary(frame); WorldMigrationSource owner;
        Require(WorldMigrationSourceCapture::CaptureJournal(temporary, &owner) == ErrorCode::SUCCESS,
            "临时输入捕获为独立拥有型来源");
        temporary.assign(temporary.size(), 0);
        Journal(owner, expected, expected, frame, frame, 0, frame.size(), frame.size(), 1, 1, false,
            frame);
        copied = *owner.Checkpoint(); copied_frame.assign(owner.FirstFrame()->bytes.begin(), owner.FirstFrame()->bytes.end());
        copied_description = *owner.Describe();
    }
    Check(copied == expected && Equal(copied_frame, frame) && copied_description.checkpoint_sha256 == worldloom::tests::IndependentSHA256(samples[0].bytes),
        "显式复制的值和原字节在来源拥有者销毁后仍独立有效");
}
RelationOptions Options() {
    RelationOptions result; result.limits.source = {"capture-limits", 1, 9811};
    RelationTypeDefinition type; type.key = {100, 1}; type.meaning = "保管";
    type.source = {"capture-custody", 1, 9812};
    type.roles = {{1, "物件", 1, 1, true}, {2, "保管人", 1, 1, false}};
    result.types.emplace(type.key, type); return result;
}
RuleDefinition Rule(RuleId id) {
    RuleDefinition result; result.source = {"capture-rule", id, 9900 + id};
    result.evaluator = [id](const ActionSnapshot& view) {
        ActionEvaluation evaluation;
        if (!view.HasEntity({1}) || !view.HasEntity({2}) || !view.HasEntity({4})) {
            evaluation.state = ActionState::REJECTED; evaluation.reason = "保管参与者不存在"; return evaluation;
        }
        evaluation.state = id == 21 ? ActionState::COMPLETED : view.request.requested_state;
        if (id == 21 || view.request.action_id == 0) {
            RelationFactSpec fact; fact.type = {100, 1};
            fact.endpoints = {{1, {id == 21 ? 1ull : 4ull}}, {2, {2}}};
            fact.begin = id == 21 ? view.time : 10;
            if (id == 31) {
                fact.planned_end = 30;
                evaluation.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
            }
            evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, fact}};
        }
        if (id == 31 && view.request.action_id != 0 && view.request.requested_state == ActionState::CANCELLED)
            evaluation.relation_effects = {{RelationEffectKind::CLOSE, {2}, {}}};
        return evaluation;
    };
    return result;
}
void Bind(WorldRuntime& world) {
    for (auto id : {21ull, 31ull})
        Require(world.RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "安装真实来源保管和预约规则");
}
ActionRequest Request(const WorldRuntime& world, RuleId id, u64 key) {
    return {.address = world.GetAddress(), .actor = {2}, .target = {1}, .rule_id = id, .request_id = key,
        .expected_revision = world.GetRevision(), .at_time = world.GetWorldTime()};
}
void CaptureRelation(const WorldCheckpoint& point) {
    const auto input = Encode(point); const auto frame = Frame(input);
    for (unsigned mode = 0; mode != 4; ++mode) {
        WorldMigrationSource source; std::istringstream stream(Text(mode < 2 ? input : frame), std::ios::binary);
        Require((mode == 0 ? WorldMigrationSourceCapture::CaptureCheckpoint(input, &source)
            : mode == 1 ? WorldMigrationSourceCapture::CaptureCheckpointFromStream(stream, &source)
            : mode == 2 ? WorldMigrationSourceCapture::CaptureJournal(frame, &source)
            : WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)) == ErrorCode::SUCCESS,
            "非空关系来源经四入口捕获");
        Metadata(source, point, input, mode < 2 ? WorldMigrationSourceKind::WLC1_DOCUMENT : WorldMigrationSourceKind::WLJ1_SEGMENT);
        if (mode >= 2) {
            Require(source.FirstFrame() && source.LastFrame(), "关系单帧来源具有原帧视图");
            View(*source.FirstFrame(), 0, frame.size(), point, frame);
            Check(source.FirstFrame()->bytes.data() == source.LastFrame()->bytes.data(), "关系单帧首末共有原帧");
        }
        WorldRuntimeInstallation installation;
        installation.address = point.address; installation.time_domain = point.time_domain;
        installation.definition_version = point.definition_version; installation.time_domain_version = point.time_domain_version;
        installation.profile = WorldRuntimeProfile::RELATIONS; installation.relations = Options();
        for (auto id : {21ull, 31ull}) installation.rules.emplace(id, Rule(id));
        std::unique_ptr<WorldRuntime> restored;
        Require(WorldRuntime::CreateFromCheckpoint(*source.Checkpoint(), installation, &restored) == ErrorCode::SUCCESS &&
            restored && restored->ExportCheckpoint() == point, "捕获关系边界经实际规则安装新实例恢复");
        for (const auto& [key, receipt] : point.receipts) {
            const auto before = restored->ExportCheckpoint();
            const auto repeated = receipt.kind == RequestKind::SUBMIT_ACTION ? restored->SubmitAction(receipt.request)
                : receipt.kind == RequestKind::START_LONG_ACTION ? restored->StartLongAction(receipt.request)
                : restored->AdvanceLongAction(receipt.request.action_id, receipt.request.requested_state,
                    receipt.request.at_time.value_or(point.time), key);
            Check(repeated == receipt.receipt && restored->ExportCheckpoint() == before,
                "关系源恢复后即时、启动和阶段请求均复用原回执");
        }
        Require(restored->CreateEntity({}, {{1, PropertyValue(i64{5})}}).Succeeded() &&
            restored->GetRevision() == point.revision + 1, "关系源恢复后发行游标可继续正式创建");
    }
}
void RelationsAndHistory() {
    WorldRuntime world({981, 1}, 4, 0, 2, 3, Options());
    for (u64 id = 1; id <= 4; ++id)
        Require(world.CreateEntity({id}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(std::string(73, 'e'))}}).Succeeded(),
            "正式创建来源保管实体");
    Bind(world);
    Require(world.SubmitAction(Request(world, 21, 121)).Succeeded(), "正式建立来源非空关系");
    const auto first = world.ExportCheckpoint();
    const auto started = world.StartLongAction(Request(world, 31, 131));
    Require(started.Succeeded(), "正式建立长行动预约和未来关系");
    const auto active = world.ExportCheckpoint(); CaptureRelation(first); CaptureRelation(active);
    Require(active.active_actions.size() == 1 && !active.active_actions.at(started.action_id).reservations.empty(),
        "来源实际含非空活动行动与预约");
    std::unique_ptr<WorldRuntime> child, grand;
    Require(world.CloneForBranch({981, 2}, &child) == ErrorCode::SUCCESS &&
        child->AdvanceLongAction(started.action_id, ActionState::RUNNING, 6, 132).Succeeded(),
        "实际子分支推进祖先长行动");
    CaptureRelation(child->ExportCheckpoint());
    Require(child->CloneForBranch({981, 3}, &grand) == ErrorCode::SUCCESS, "实际子来源形成孙分支");
    const auto grand_active = grand->ExportCheckpoint(); CaptureRelation(grand_active);
    Require(grand_active.branch.Get()->forks.size() == 2, "孙来源含完整两层祖先边界");
    Require(grand->AdvanceLongAction(started.action_id, ActionState::CANCELLED, 7, 133).Succeeded(),
        "孙分支正式取消长行动并释放预约");
    const auto terminal = grand->ExportCheckpoint(); CaptureRelation(terminal);
    Check(terminal.active_actions.empty() && terminal.relations.Get()->facts.at({2}).closed.has_value() &&
        terminal.entities.at({2}).fields.at(1) == PropertyValue(i64{10}), "取消来源保留终态、关系关闭和实际退款");
    const auto first_frame = Frame(Encode(grand_active)), last_frame = Frame(Encode(terminal));
    const auto segment = Joined(first_frame, last_frame); WorldMigrationSource source;
    Require(WorldMigrationSourceCapture::CaptureJournal(segment, &source) == ErrorCode::SUCCESS,
        "同孙分支完整长行动历史捕获成功");
    Metadata(source, terminal, std::span<const u8>(last_frame).subspan(32),
        WorldMigrationSourceKind::WLJ1_SEGMENT);
    View(*source.FirstFrame(), 0, first_frame.size(), grand_active, first_frame);
    View(*source.LastFrame(), first_frame.size(), segment.size(), terminal, last_frame);
    Check(source.Describe()->journal->complete_frames == 2 && source.Describe()->journal->frame_attempts == 2 &&
        !source.Describe()->journal->truncated_tail && source.Describe()->complete_prefix_bytes == segment.size() &&
        source.Describe()->actual_bytes == segment.size() &&
        source.Describe()->complete_prefix_sha256 == source.Describe()->actual_sha256,
        "关系多帧保留首末边界、统计和完整输入摘要关系");
    RejectJournal(Joined(Frame(Encode(active)), last_frame));
    auto upgraded = terminal; ++upgraded.definition_version;
    Require(WorldRuntime::CheckCheckpointHistory(grand_active, upgraded) == ErrorCode::SUCCESS,
        "完整纯历史允许保留过去的版本提升控制");
    RejectJournal(Joined(first_frame, Frame(Encode(upgraded))));
    upgraded = terminal; ++upgraded.time_domain_version;
    Require(WorldRuntime::CheckCheckpointHistory(grand_active, upgraded) == ErrorCode::SUCCESS,
        "完整纯历史允许保留过去的时间版本提升控制");
    RejectJournal(Joined(first_frame, Frame(Encode(upgraded))));
    auto configured = terminal; ++configured.relations.Get()->options.limits.source.content_fingerprint;
    RejectJournal(Joined(first_frame, Frame(Encode(configured))));
    WorldRuntime alternative({981, 3}, 4, 0, 2, 3, Options());
    for (WorldTime time = 20; alternative.GetRevision() <= grand_active.revision; ++time)
        Require(alternative.AdvanceTime(time) == ErrorCode::SUCCESS, "独立完整关系来源只含真实时间发布");
    Require(alternative.GetRevision() > grand_active.revision &&
        WorldRuntime::CheckCheckpointHistory(grand_active, alternative.ExportCheckpoint()) != ErrorCode::SUCCESS,
        "修订递增但删除旧实体、关系和祖先历史的完整源不能通过历史校验");
    RejectJournal(Joined(first_frame, Frame(Encode(alternative.ExportCheckpoint()))));
}
void IndependentRelationGolden() {
    namespace golden = worldloom::tests::relations_checkpoint_schema3_golden;
    const auto expected = golden::ExpectedCheckpoint(); const auto frame = Frame(golden::ownership_created);
    const auto rebuilt = golden::RebuildRuntime();
    Require(rebuilt->ExportCheckpoint() == expected && Decode(golden::ownership_created) == expected,
        "独立2700字节关系样本与公开正式规则重建的完整值相同");
    for (unsigned mode = 0; mode != 4; ++mode) {
        WorldMigrationSource source;
        const auto input = mode < 2 ? std::span<const u8>(golden::ownership_created) : std::span<const u8>(frame);
        std::istringstream stream(Text(input), std::ios::binary);
        Require((mode == 0 ? WorldMigrationSourceCapture::CaptureCheckpoint(input, &source)
            : mode == 1 ? WorldMigrationSourceCapture::CaptureCheckpointFromStream(stream, &source)
            : mode == 2 ? WorldMigrationSourceCapture::CaptureJournal(input, &source)
            : WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)) == ErrorCode::SUCCESS,
            "独立非空关系原样本经四入口捕获");
        if (mode < 2) Document(source, expected, golden::ownership_created);
        else Journal(source, expected, expected, frame, frame, 0, frame.size(), frame.size(), 1, 1, false,
            frame);
    }
}
void ScalarContextAndVersions() {
    for (unsigned mode = 0; mode != 3; ++mode) {
        const DefinitionVersion before_version = mode == 1 ? 4 : 2, after_version = mode == 1 ? 2 : 4;
        WorldRuntime first({983, 1}, 7, mode == 2 ? 20 : 0, before_version, before_version);
        WorldRuntime last({983, 1}, 7, 0, after_version, after_version);
        Require(first.CreateEntity({1}, {{1, PropertyValue(i64{5})}}).Succeeded() &&
            last.CreateEntity({1}, {{1, PropertyValue(i64{5})}}).Succeeded() &&
            last.CreateEntity({2}, {{1, PropertyValue(i64{6})}}).Succeeded(), "正式形成各自版本有效的标量前后边界");
        const auto before = first.ExportCheckpoint(), after = last.ExportCheckpoint();
        Require(WorldRuntime::CheckCheckpointHistory(before, after) == ErrorCode::SUCCESS,
            "标量版本升降和时间回退遵循既有逐帧政策");
        const auto first_frame = Frame(Encode(before)), last_frame = Frame(Encode(after));
        const auto segment = Joined(first_frame, last_frame);
        for (bool from_stream : {false, true}) {
            WorldMigrationSource source; std::istringstream stream(Text(segment), std::ios::binary);
            Require((from_stream ? WorldMigrationSourceCapture::CaptureJournalFromStream(stream, &source)
                : WorldMigrationSourceCapture::CaptureJournal(segment, &source)) == ErrorCode::SUCCESS,
                "标量合法版本变化和时间回退捕获末完整边界");
            Metadata(source, after, std::span<const u8>(last_frame).subspan(32), WorldMigrationSourceKind::WLJ1_SEGMENT);
            View(*source.FirstFrame(), 0, first_frame.size(), before, first_frame);
            View(*source.LastFrame(), first_frame.size(), segment.size(), after, last_frame);
        }
        for (unsigned context = 0; context != 3; ++context) {
            auto changed = after;
            if (context == 0) ++changed.address.world_id;
            if (context == 1) ++changed.address.branch_id;
            if (context == 2) ++changed.time_domain;
            for (auto& event : changed.events) event.address = changed.address;
            RejectJournal(Joined(first_frame, Frame(Encode(changed))));
        }
    }
    WorldRuntime negative({984, 1}, 7, 0, 2, 3), positive({984, 1}, 7, 0, 2, 3);
    Require(negative.CreateEntity({1}, {{1, PropertyValue(-0.0)}}).Succeeded() &&
        positive.CreateEntity({1}, {{1, PropertyValue(0.0)}}).Succeeded(), "实际生成正负零原字节控制");
    const auto left = negative.ExportCheckpoint(), right = positive.ExportCheckpoint();
    Require(left != right && left.revision == right.revision && Encode(left) != Encode(right),
        "相同数值正负零仍有不同属性位模式与原字节");
    RejectJournal(Joined(Frame(Encode(left)), Frame(Encode(right))));
    const auto& relation = worldloom::tests::relations_checkpoint_schema3_golden::ownership_created;
    RejectJournal(Joined(Frame(Encode(left)), Frame(relation)));
}
}
int main(int argc, char**) {
    if (argc != 1) return 2;
    EmptyAndSHA(); LegacySources(); LegacySegmentsAndTails(); ThreeCompleteFrames(); IndependentRawOrder(); InvalidJournalSuffixes();
    BorrowingAndLifetime(); IndependentRelationGolden(); RelationsAndHistory(); ScalarContextAndVersions();
    std::printf("world migration source checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
