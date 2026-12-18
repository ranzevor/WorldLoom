// 分叉拥有值与实际恢复入口：逐次分配失败保护来源、旧输出及重试。
#include <worldloom/kernel/world_runtime.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <string_view>
#include <type_traits>

namespace {
thread_local bool armed = false, injected = false;
thread_local std::size_t remaining = 0, calls = 0;
std::size_t checks = 0, offset = 0;
const char* stage = "initial";
void Disarm() noexcept { armed = false; }
void Arm(std::size_t point) noexcept { remaining = point; calls = 0; injected = false; armed = true; }
}
#if defined(_MSC_VER)
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) { armed = false; injected = true; throw std::bad_alloc(); }
        --remaining;
    }
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
#undef WORLDLOOM_TEST_ALLOCATOR_NOINLINE

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{762, 1};
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        Disarm();
        std::fprintf(stderr, "FAIL stage=%s offset=%zu injected=%d reason=%s\n", stage, offset, injected, reason);
        std::exit(1);
    }
}
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {std::string(240, 'c'), 1, 7621};
    RelationTypeDefinition type;
    type.key = {1, 1}; type.meaning = std::string(240, 'm');
    type.source = {std::string(240, 's'), 1, 7622};
    type.roles = {{1, std::string(240, 'a'), 1, 1, true}, {2, std::string(240, 'b'), 1, 1, false}};
    type.attributes = {{1, {1, PropertyValueKind::TEXT, true, std::string(240, 'd'), std::string(240, 'u')}}};
    options.types.emplace(type.key, type);
    return options;
}
RuleDefinition Rule(RuleId id) {
    RuleDefinition definition;
    definition.source = {std::string(240, static_cast<char>('r' + id)), 1, 7620 + id};
    definition.evaluator = [id](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.reason = std::string(240, 'v');
        if (id == 1) {
            value.state = ActionState::COMPLETED;
            RelationFactSpec spec;
            spec.type = {1, 1}; spec.begin = view.time;
            spec.endpoints = {{1, view.request.target}, {2, view.request.actor}};
            spec.attributes = {{1, PropertyValue(view.request.parameters)}};
            value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        } else {
            value.state = view.request.requested_state;
            if (value.state == ActionState::PREPARED)
                value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        }
        return value;
    };
    return definition;
}
std::unique_ptr<WorldRuntime> Base(WorldAddress address = kAddress) {
    auto world = std::make_unique<WorldRuntime>(address, 4, 0, 1, 1, Options());
    for (u64 id = 1; id <= 3; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(std::string(240, 'e'))}}).Succeeded(),
            "真实实体发布");
    for (RuleId id = 1; id <= 2; ++id)
        Require(world->RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "实际规则绑定");
    ActionRequest request;
    request.address = address; request.actor = {2}; request.target = {1}; request.rule_id = 1; request.request_id = 11;
    request.parameters = std::string(240, 'p');
    Require(world->SubmitAction(request).Succeeded(), "真实关系与请求回执发布");
    request.rule_id = 2; request.request_id = 12;
    Require(world->StartLongAction(request).Succeeded(), "真实活动预约发布");
    Require(WorldRuntime::CheckCheckpoint(world->ExportCheckpoint()) == ErrorCode::SUCCESS, "完整非空边界有效");
    return world;
}
WorldRuntimeInstallation Installation(const WorldCheckpoint& checkpoint) {
    WorldRuntimeInstallation installation;
    installation.address = checkpoint.address; installation.time_domain = checkpoint.time_domain;
    installation.definition_version = checkpoint.definition_version; installation.time_domain_version = checkpoint.time_domain_version;
    installation.profile = checkpoint.profile; installation.relations = checkpoint.relations.Get()->options;
    for (RuleId id = 1; id <= 2; ++id) installation.rules.emplace(id, Rule(id));
    return installation;
}
WorldForkSeed CopySeed(const WorldForkSeed& source) { WorldForkSeed copy(source); return copy; }
template<class Read> auto ReadAndReturn(const Read& read) { auto result = read(); return result; }

template<class Run> void Scan(const char* name, Run run) {
    stage = name; offset = kMeasure;
    const auto points = run(kMeasure);
    Require(points != 0, "成功路径实际产生分配");
    for (offset = 0; offset <= points; ++offset) run(offset);
    std::printf("allocation_group=%s points=%zu success_control=passed\n", name, points);
}

void SeedValues(const char* name) {
    auto world = Base(); auto old_world = Base({762, 99});
    WorldForkSeed source, old;
    Require(world->CaptureForkSeed(&source) == ErrorCode::SUCCESS &&
        old_world->CaptureForkSeed(&old) == ErrorCode::SUCCESS, "非空来源及旧seed");
    const auto before = *source.View(); const auto old_checkpoint = *old.View();
    Scan(name, [&](std::size_t point) {
        WorldForkSeed output(old); bool succeeded = false;
        Arm(point);
        try {
            if (std::string_view(name) == "seed_capture") succeeded = world->CaptureForkSeed(&output) == ErrorCode::SUCCESS;
            else if (std::string_view(name) == "seed_assign") { output = source; succeeded = true; }
            else { auto copied = CopySeed(source); output.Swap(copied); succeeded = true; }
        } catch (const std::bad_alloc&) {}
        Disarm(); const auto count = calls;
        Require(*source.View() == before && world->ExportCheckpoint() == before, "分配失败不消费seed或来源世界");
        Require(succeeded == !injected, "每个实际失败点拒绝，末尾哨兵成功");
        Require(output.IsPresent() && *output.View() == (succeeded ? before : old_checkpoint), "完整交付或保护非空旧seed");
        if (!succeeded) {
            if (std::string_view(name) == "seed_capture") Require(world->CaptureForkSeed(&output) == ErrorCode::SUCCESS, "同输出捕获重试");
            else output = source;
            Require(*output.View() == before, "同对象重试完整成功");
        }
        return count;
    });
    WorldForkSeed left(source), right(old);
    Arm(0); left.Swap(right); Disarm();
    Require(calls == 0 && !injected && *left.View() == old_checkpoint && *right.View() == before, "非空seed Swap无分配");
}

void BranchOutput(const char* name, bool maximum_chain) {
    stage = name; offset = kMeasure;
    auto world = Base();
    if (maximum_chain) {
        for (u64 id = 2; id <= kMaxBranchAncestorForks + 1; ++id) {
            std::unique_ptr<WorldRuntime> next;
            Require(world->CloneForBranch({762, id}, &next) == ErrorCode::SUCCESS, "真实最大祖先链构造");
            world.swap(next);
        }
    }
    WorldForkSeed seed;
    Require(world->CaptureForkSeed(&seed) == ErrorCode::SUCCESS, "封闭历史捕获");
    Require(world->AdvanceTime(7) == ErrorCode::SUCCESS, "父后续真实时间发布");
    const auto current = world->ExportCheckpoint(); const auto historical = *seed.View();
    const auto installation = Installation(historical);
    auto old_world = Base({762, 99}); const auto old_checkpoint = old_world->ExportCheckpoint();
    const bool clone = std::string_view(name).starts_with("clone");
    const bool factory = std::string_view(name).starts_with("factory");
    const bool past = std::string_view(name).ends_with("historical");
    const bool capacity_reject = maximum_chain && !factory;
    WorldCheckpoint expected;
    if (!capacity_reject) {
        if (factory) expected = historical;
        else Require((past ? world->ExportCheckpointForBranch({762, 90}, seed, &expected) :
            world->ExportCheckpointForBranch({762, 90}, &expected)) == ErrorCode::SUCCESS, "真实成功输出控制");
    }
    Scan(name, [&](std::size_t point) {
        WorldCheckpoint output(old_checkpoint);
        auto target = Base({762, 99}); auto* old_pointer = target.get();
        ErrorCode code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        Arm(point);
        try {
            if (factory) code = WorldRuntime::CreateFromCheckpoint(historical, installation, &target);
            else if (clone) code = past ? world->CloneForBranch({762, 90}, seed, &target) : world->CloneForBranch({762, 90}, &target);
            else code = past ? world->ExportCheckpointForBranch({762, 90}, seed, &output) : world->ExportCheckpointForBranch({762, 90}, &output);
        } catch (const std::bad_alloc&) {}
        Disarm(); const auto count = calls; const bool succeeded = code == ErrorCode::SUCCESS;
        Require(world->ExportCheckpoint() == current && *seed.View() == historical, "来源、封闭seed与父未来保持");
        Require(succeeded == (!injected && !capacity_reject), "实际分配失败或第65边拒绝");
        if (clone || factory) {
            Require(target->ExportCheckpoint() == (succeeded ? expected : old_checkpoint), "实例完整交付或旧输出保护");
            Require(succeeded || target.get() == old_pointer, "失败保持旧实例所有权");
        } else Require(output == (succeeded ? expected : old_checkpoint), "检查点完整交换或旧输出保护");
        if (!succeeded && !capacity_reject) {
            const auto retry = factory ? WorldRuntime::CreateFromCheckpoint(historical, installation, &target) :
                clone ? (past ? world->CloneForBranch({762, 90}, seed, &target) : world->CloneForBranch({762, 90}, &target)) :
                (past ? world->ExportCheckpointForBranch({762, 90}, seed, &output) : world->ExportCheckpointForBranch({762, 90}, &output));
            Require(retry == ErrorCode::SUCCESS, "相同来源与非空旧输出重试成功");
            Require((clone || factory ? target->ExportCheckpoint() : output) == expected, "重试结果完整相等");
        }
        return count;
    });
}

void RestoreOrCas(const char* name) {
    Scan(name, [&](std::size_t point) {
        auto world = Base(); const auto before = world->ExportCheckpoint();
        const auto boundary = world->CaptureAdoptionBoundary();
        std::unique_ptr<WorldRuntime> candidate;
        Require(world->CloneForCheckpoint(before, &candidate) == ErrorCode::SUCCESS &&
            candidate->AdvanceTime(9) == ErrorCode::SUCCESS, "真实较新同址候选");
        const auto expected = candidate->ExportCheckpoint();
        ErrorCode code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        Arm(point);
        try { code = std::string_view(name) == "restore" ? world->RestoreCheckpoint(expected) :
            world->CommitCandidateIfUnchanged(boundary, *candidate); }
        catch (const std::bad_alloc&) {}
        Disarm(); const auto count = calls; const bool succeeded = code == ErrorCode::SUCCESS;
        Require(succeeded == !injected, "逐点失败拒绝，成功哨兵实际采用");
        Require(world->ExportCheckpoint() == (succeeded ? expected : before), "世界与分支来源共同采用");
        Require(candidate->ExportCheckpoint() == expected, "完整候选不消费");
        if (!succeeded) {
            Require(world->MatchesAdoptionBoundary(boundary), "失败保留完整状态及绑定代数");
            Require((std::string_view(name) == "restore" ? world->RestoreCheckpoint(expected) :
                world->CommitCandidateIfUnchanged(boundary, *candidate)) == ErrorCode::SUCCESS &&
                world->ExportCheckpoint() == expected, "同一完整候选立即重试");
        }
        return count;
    });
}

template<class Read> void ReadOutput(const char* name, const Read& read, const WorldRuntime& world) {
    const auto before = world.ExportCheckpoint(); const auto expected = read();
    Scan(name, [&](std::size_t point) {
        bool succeeded = false;
        Arm(point);
        try {
            const auto output = ReadAndReturn(read);
            Disarm();
            Require(output == expected, "拥有型查询结果完整交付");
            succeeded = true;
        } catch (const std::bad_alloc&) {}
        Disarm(); const auto count = calls;
        Require(succeeded == !injected && world.ExportCheckpoint() == before, "查询失败不改权威状态");
        if (!succeeded) Require(ReadAndReturn(read) == expected, "同一完整发行键重试");
        return count;
    });
}
}

int main(int argc, char** argv) {
    static_assert(std::is_same_v<decltype(std::declval<const WorldForkSeed&>().View()), const WorldCheckpoint*>);
    const std::string_view selected = argc > 1 ? argv[1] : "all";
    for (const auto* name : {"seed_capture", "seed_assign", "seed_return"})
        if (selected == "all" || selected == name) SeedValues(name);
    for (const auto* name : {"export_current", "export_historical", "clone_current", "clone_historical", "factory"})
        if (selected == "all" || selected == name) BranchOutput(name, false);
    if (selected == "all" || selected == "factory_maximum") BranchOutput("factory_maximum", true);
    if (selected == "all" || selected == "export_maximum") BranchOutput("export_maximum", true);
    for (const auto* name : {"restore", "cas"}) if (selected == "all" || selected == name) RestoreOrCas(name);
    if (selected == "all" || selected == "read_entity" || selected == "read_action" || selected == "read_relation") {
        auto world = Base();
        if (selected == "all" || selected == "read_entity")
            ReadOutput("read_entity", [&] { return world->GetEntity(IssuedEntityIdentity{kAddress, 2}); }, *world);
        if (selected == "all" || selected == "read_action")
            ReadOutput("read_action", [&] { return world->GetAction(IssuedActionIdentity{kAddress, 2}); }, *world);
        if (selected == "all" || selected == "read_relation")
            ReadOutput("read_relation", [&] { return world->GetRelation(IssuedRelationIdentity{kAddress, 1}, 0); }, *world);
    }
    Require(checks != 0, "有效检查组");
    std::printf("world branch allocation checks=%zu status=passed\n", checks);
    return 0;
}
