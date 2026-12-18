// 对非空完整历史逐个注入真实分配失败；读取、追加、保存和拥有型交付都不能终止。
#include <worldloom/kernel/world_persistence.hpp>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <sstream>
#include <string_view>
#if defined(_WIN32)
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {
thread_local bool armed = false;
thread_local std::size_t remaining = 0, calls = 0;
std::size_t offset = 0;
const char* stage = "read";
bool trace = false;
void Trace() noexcept {
#if defined(_WIN32)
    if (!trace) return;
    static const bool ready = ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE) != FALSE;
    if (!ready) return;
    void* frames[32]; const auto count = ::CaptureStackBackTrace(0, 32, frames, nullptr);
    alignas(SYMBOL_INFO) char bytes[sizeof(SYMBOL_INFO) + 512]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(bytes);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = 511;
    std::fprintf(stderr, "injection stage=%s offset=%zu\n", stage, offset);
    for (USHORT i = 0; i < count; ++i) {
        DWORD64 delta = 0;
        if (::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[i]), &delta, symbol))
            std::fprintf(stderr, "  %s\n", symbol->Name);
    }
#endif
}
}
void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) { armed = false; Trace(); throw std::bad_alloc(); }
        --remaining;
    }
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

namespace {
using namespace worldloom::kernel;
using worldloom::core::ErrorCode;
void Require(bool value) { if (!value) std::exit(2); }
void CheckPropertyTransfers() {
    // 短文本可能没有堆分配；长文本确保直接复制及模拟移动都经过真实失败点。
    const PropertyValue values[] = {PropertyValue(), PropertyValue(true), PropertyValue(i64{-7}),
        PropertyValue(u64{9}), PropertyValue(-0.0), PropertyValue("short"), PropertyValue(std::string(160, 'v'))};
    for (const auto& value : values) {
        for (const bool moving : {false, true}) {
            stage = moving ? "property_move" : "property_copy";
            auto source = value;
            armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
            {
                const auto delivered = moving ? PropertyValue(std::move(source)) : PropertyValue(source);
                armed = false;
                Require(delivered == value && source == value);
            }
            const auto total = calls;
            if (value.Kind() == PropertyValueKind::TEXT && std::get<std::string>(value.StorageValue()).size() == 160)
                Require(total > 0);
            for (offset = 0; offset < total; ++offset) {
                bool rejected = false;
                armed = true; remaining = offset;
                try {
                    const auto delivered = moving ? PropertyValue(std::move(source)) : PropertyValue(source);
                    armed = false;
                    Require(delivered == value);
                } catch (const std::bad_alloc&) { armed = false; rejected = true; }
                Require(rejected && source == value);
                const auto retry = moving ? PropertyValue(std::move(source)) : PropertyValue(source);
                Require(retry == value && source == value);
            }
            std::printf("PASS property_transfer=%s kind=%u offsets=%zu source_retained=1\n",
                moving ? "move" : "copy", static_cast<unsigned>(value.Kind()), total);
        }
    }
}
struct Input {
    WorldCheckpoint final;
    std::vector<u8> first = std::vector<u8>(0), journal = std::vector<u8>(0), payload = std::vector<u8>(0);
};
Input MakeInput() {
    WorldRuntime source({61, 12}, 3, 0, 17, 23);
    Require(source.CreateEntity({7}, {{91, PropertyValue(i64{10})}, {92, PropertyValue("old text")}}).Succeeded());
    Input value;
    Require(WorldEventJournal::Save(source, &value.first).Succeeded());
    Require(source.RegisterRule(903, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        if (!snapshot.HasEntity(snapshot.request.actor)) { result.state = ActionState::REJECTED; return result; }
        result.state = ActionState::COMPLETED;
        result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(i64{1})});
        result.mutations.push_back({snapshot.request.actor, 92, MutationOp::SET, PropertyValue(snapshot.request.parameters)});
        result.reason = "实际整数和文本修改";
        return result;
    }) == ErrorCode::SUCCESS);
    const ActionRequest request{source.GetAddress(), {7}, {7}, 903, 1, 0, WorldTime{0},
                                std::string(160, 'p'), 0, ActionState::PROPOSED};
    Require(source.SubmitAction(request).Succeeded());
    Require(source.RegisterRule(904, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::RUNNING;
        result.reservation_mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(i64{-2})});
        result.reason = "真实待办预约";
        return result;
    }) == ErrorCode::SUCCESS);
    const ActionRequest pending{source.GetAddress(), {7}, {7}, 904, 2, 0, WorldTime{0},
                                std::string(120, 'q'), 0, ActionState::PREPARED};
    Require(source.StartLongAction(pending).Succeeded());
    value.final = source.ExportCheckpoint();
    value.journal = value.first;
    Require(WorldEventJournal::Save(source, &value.journal).Succeeded());
    Require(WorldCheckpointCodec::Encode(value.final, &value.payload) == ErrorCode::SUCCESS);
    return value;
}
// 普通宿主包装也是合法的拥有型交付；默认关闭 NRVO，不能隐藏隐式移动分配。
WorldJournalReadResult ForwardRead(const Input& input) {
    auto result = WorldEventJournal::ReadLatest(input.journal);
    return result;
}
ErrorCode InspectRead(const Input& input, const WorldJournalReadResult& result) {
    if (result.error_code == ErrorCode::SUCCESS) {
        Require(result.payload == input.payload && result.revision == input.final.revision && !result.truncated_tail);
    } else Require(result.payload.empty());
    return result.error_code;
}
ErrorCode Operate(const Input& input, std::vector<u8>& bytes, WorldRuntime& receiver,
                     const WorldRuntime& source, std::ostringstream& stream) {
    if (std::string_view(stage) == "append") return WorldEventJournal::Append(input.final.revision, input.payload, &bytes);
    if (std::string_view(stage) == "replay") return WorldEventJournal::ReplayLatest(receiver, input.journal);
    if (std::string_view(stage) == "save" || std::string_view(stage) == "stream") {
        const auto receipt = std::string_view(stage) == "save"
            ? WorldEventJournal::Save(source, &bytes) : WorldEventJournal::SaveToStream(source, stream);
        if (receipt.error_code == ErrorCode::SUCCESS)
            Require(receipt.Succeeded() && receipt.revision == input.final.revision && receipt.bytes == input.payload.size());
        else Require(!receipt.Succeeded());
        return receipt.error_code;
    }
    if (std::string_view(stage) == "forward") return InspectRead(input, ForwardRead(input));
    return InspectRead(input, WorldEventJournal::ReadLatest(input.journal));
}
void Seed(WorldRuntime& receiver) {
    Require(receiver.CreateEntity({99}, {{71, PropertyValue(i64{17})}, {72, PropertyValue("old receiver")}}).Succeeded());
}
void SeedStream(std::ostringstream& stream, const Input& input) {
    stream.write(reinterpret_cast<const char*>(input.first.data()), static_cast<std::streamsize>(input.first.size()));
    Require(stream.good());
}
}
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string_view selected = argc > 1 ? argv[1] : "all";
    if (selected != "all" && selected != "read" && selected != "forward" && selected != "append" &&
        selected != "replay" && selected != "save" && selected != "stream") return 2;
    trace = argc > 2;
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s offset=%zu\n", stage, offset);
        std::_Exit(86);
    });
    CheckPropertyTransfers();
    const auto input = MakeInput();
    WorldRuntime source({61, 12}, 3, 0, 17, 23);
    Require(source.RestoreCheckpoint(input.final) == ErrorCode::SUCCESS);
    const auto source_before = source.ExportCheckpoint();
    const std::string stream_prefix(reinterpret_cast<const char*>(input.first.data()), input.first.size());
    const std::string complete_stream(reinterpret_cast<const char*>(input.journal.data()), input.journal.size());
    for (const char* name : {"read", "forward", "append", "replay", "save", "stream"}) {
        if (selected != "all" && selected != name) continue;
        stage = name;
        auto measured = input.first;
        WorldRuntime expected({61, 12}, 3, 0, 17, 23); Seed(expected);
        std::ostringstream measured_stream(std::ios::binary); SeedStream(measured_stream, input);
        armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
        const auto measured_code = Operate(input, measured, expected, source, measured_stream); armed = false;
        Require(measured_code == ErrorCode::SUCCESS);
        const auto total = calls;
        const auto expected_state = expected.ExportCheckpoint();
        const auto expected_stream = measured_stream.str();
        Require(source.ExportCheckpoint() == source_before);
        if (std::string_view(stage) == "append" || std::string_view(stage) == "save")
            Require(measured == input.journal);
        if (std::string_view(stage) == "stream") Require(expected_stream == complete_stream);
        std::printf("measured stage=%s allocations=%zu\n", stage, total);
        for (offset = 0; offset < total; ++offset) {
            auto bytes = input.first; const auto before_bytes = bytes;
            WorldRuntime receiver({61, 12}, 3, 0, 17, 23); Seed(receiver);
            const auto before = receiver.ExportCheckpoint();
            std::ostringstream stream(std::ios::binary); SeedStream(stream, input);
            bool success = false;
            armed = true; remaining = offset;
            try { success = Operate(input, bytes, receiver, source, stream) == ErrorCode::SUCCESS; } catch (const std::exception&) {}
            armed = false;
            const auto visible_stream = stream.str();
            // 外部流不是原子追加；失败允许本次帧前缀可见，不能改写既有记录或伪造完整确认。
            const bool valid_stream_prefix = visible_stream.size() >= stream_prefix.size() &&
                visible_stream.size() <= complete_stream.size() &&
                complete_stream.compare(0, visible_stream.size(), visible_stream) == 0;
            if (success || bytes != before_bytes || receiver.ExportCheckpoint() != before ||
                source.ExportCheckpoint() != source_before || !valid_stream_prefix ||
                (std::string_view(stage) != "stream" && visible_stream != stream_prefix)) {
                std::fprintf(stderr, "FAIL stage=%s offset=%zu complete_old_state_and_bytes_retained=%d\n", stage, offset,
                             bytes == before_bytes && receiver.ExportCheckpoint() == before);
                return 1;
            }
            // 部分写入后不向坏流盲目追加；新流重试必须交付同一完整帧。
            std::ostringstream retry_stream(std::ios::binary); SeedStream(retry_stream, input);
            Require(Operate(input, bytes, receiver, source, retry_stream) == ErrorCode::SUCCESS);
            Require(bytes == measured && receiver.ExportCheckpoint() == expected_state &&
                    source.ExportCheckpoint() == source_before && retry_stream.str() == expected_stream);
        }
        std::printf("PASS stage=%s offsets=%zu complete_runtime_and_memory_bytes_retained=1 stream_prefix_verified=1\n", stage, total);
    }
    return 0;
}
