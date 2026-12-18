// 分支来源纯模型：明确的历史分区、版本边界与拥有型交付回归。
#include <worldloom/kernel/world_branch_origins.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
thread_local bool armed = false;
thread_local bool injected = false;
thread_local std::size_t remaining = 0;
thread_local std::size_t allocation_calls = 0;
const char* stage = "initial";
std::size_t checks = 0;
}

#if defined(_MSC_VER)
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __attribute__((noinline))
#endif

WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size) {
    if (armed) {
        ++allocation_calls;
        if (remaining == 0) {
            armed = false;
            injected = true;
            throw std::bad_alloc();
        }
        --remaining;
    }
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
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
constexpr WorldAddress kA{758, 1}, kB{758, 2}, kC{758, 3}, kSibling{758, 4};
constexpr TimeDomainId kDomain = 7;

void Require(bool condition, const char* reason) {
    ++checks;
    if (!condition) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, reason);
        std::exit(1);
    }
}
void Arm(std::size_t offset) noexcept {
    remaining = offset;
    allocation_calls = 0;
    injected = false;
    armed = true;
}
void Disarm() noexcept { armed = false; }

PublicationOrigin Origin(WorldAddress address, EventId event, Revision revision, WorldTime time,
    DefinitionVersion definition = 1, TimeDomainVersion time_version = 1,
    WorldEventKind kind = WorldEventKind::TIME_ADVANCED) {
    PublicationOrigin value;
    value.address = address;
    value.event_id = event;
    value.revision = revision;
    value.time = time;
    value.kind = kind;
    value.time_domain = kDomain;
    value.definition_version = definition;
    value.time_domain_version = time_version;
    if (kind == WorldEventKind::ENTITY_CREATED) value.entity = {100 + event};
    if (kind == WorldEventKind::ACTION_COMMITTED) {
        value.action_id = 200 + event;
        value.rule_id = 301;
    }
    return value;
}

struct Fixture {
    BranchOriginState state;
    WorldAddress address = kC;
    TimeDomainId domain = kDomain;
    DefinitionVersion definition = 1;
    TimeDomainVersion time_version = 1;
    Revision revision = 14;
    WorldTime time = 8;
    std::vector<PublicationOrigin> events = std::vector<PublicationOrigin>(0);
};
bool Same(const Fixture& left, const Fixture& right) {
    return left.state == right.state && left.address == right.address && left.domain == right.domain &&
        left.definition == right.definition && left.time_version == right.time_version &&
        left.revision == right.revision && left.time == right.time && left.events == right.events;
}
ErrorCode Validate(const Fixture& input, std::string* error = nullptr) {
    const auto origin_at = [&input](std::size_t index) -> const PublicationOrigin& {
        return input.events.at(index);
    };
    return BranchOriginModel::Validate(input.state, input.address, input.domain,
        input.definition, input.time_version, input.revision, input.time,
        input.events.size(), origin_at, error);
}
Fixture ThreeBranches() {
    Fixture value;
    value.state.root_address = kA;
    for (Revision revision = 1; revision <= 10; ++revision) {
        value.events.push_back(Origin(kA, revision, revision, static_cast<WorldTime>((revision + 1) / 2),
            1, 1, revision == 1 ? WorldEventKind::ENTITY_CREATED :
                (revision == 4 ? WorldEventKind::ACTION_COMMITTED : WorldEventKind::TIME_ADVANCED)));
    }
    value.events.push_back(Origin(kB, 11, 11, 6, 1, 1, WorldEventKind::ACTION_COMMITTED));
    value.events.push_back(Origin(kB, 12, 12, 7));
    value.events.push_back(Origin(kC, 13, 13, 7, 1, 1, WorldEventKind::ENTITY_CREATED));
    value.events.push_back(Origin(kC, 14, 14, 8));
    value.state.forks.push_back({kA, kB, 10, 5, kDomain, 1, 1, 10, value.events.at(9)});
    value.state.forks.push_back({kB, kC, 12, 7, kDomain, 1, 1, 12, value.events.at(11)});
    return value;
}
void ExpectInvalid(const Fixture& input, const char* reason) {
    const auto original = input;
    std::string error;
    Require(Validate(input, &error) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, reason);
    Require(Same(input, original), "拒绝保留完整来源、事件和声明边界");
    Require(!error.empty(), "结构拒绝给出具体诊断");
}

void TestOriginValues() {
    stage = "origin-values";
    static_assert(std::is_trivially_copyable_v<PublicationOrigin>);
    static_assert(!std::is_same_v<IssuedEntityIdentity, IssuedRelationIdentity>);
    static_assert(!std::is_same_v<IssuedActionIdentity, IssuedEventIdentity>);
    const PublicationOrigin absent;
    Require(absent.IsAbsent() && !absent.IsValid(), "全零来源只有规范absence含义");
    for (unsigned field = 0; field != 12; ++field) {
        auto partial = absent;
        switch (field) {
            case 0: partial.address.world_id = 758; break;
            case 1: partial.address.branch_id = 1; break;
            case 2: partial.event_id = 1; break;
            case 3: partial.revision = 1; break;
            case 4: partial.time = 17; break;
            case 5: partial.kind = WorldEventKind::TIME_ADVANCED; break;
            case 6: partial.entity = {1}; break;
            case 7: partial.action_id = 1; break;
            case 8: partial.rule_id = 1; break;
            case 9: partial.time_domain = 7; break;
            case 10: partial.definition_version = 1; break;
            default: partial.time_domain_version = 1; break;
        }
        Require(!partial.IsAbsent() && !partial.IsValid(), "半份字段不能冒充absence或有效来源");
    }
    for (const auto kind : {WorldEventKind::ENTITY_CREATED, WorldEventKind::ACTION_COMMITTED,
        WorldEventKind::TIME_ADVANCED}) {
        auto valid = Origin(kA, 1, 1, -17, 1, 1, kind);
        Require(valid.IsValid() && !valid.IsAbsent(), "三种真实来源种类允许明确负初始时刻");
        auto wrong = valid;
        wrong.kind = static_cast<WorldEventKind>(4);
        Require(!wrong.IsValid(), "未知发布来源种类拒绝");
        wrong = valid;
        if (kind == WorldEventKind::ACTION_COMMITTED) wrong.entity = {1};
        else wrong.action_id = 1;
        Require(!wrong.IsValid(), "来源实体与行动字段按实际事件种类区分");
    }
    Require(!IssuedRelationIdentity{kA, 0}.IsValid() && !IssuedEntityIdentity{{758, 0}, 1}.IsValid(),
        "发行键必须同时有完整地址和非零数值");
    Require(IssuedRelationIdentity{kB, 2}.IsValid() && IssuedRelationIdentity{kB, 2} != IssuedRelationIdentity{kSibling, 2},
        "不同新枝的同号完整发行键不同");
}

void TestPartitions() {
    stage = "three-branch-partitions";
    const auto valid = ThreeBranches();
    const auto original = valid;
    Require(Validate(valid) == ErrorCode::SUCCESS && Same(valid, original), "A到B到C完整分区接受且不改来源");
    for (std::size_t index = 0; index != valid.events.size(); ++index) {
        Require(BranchOriginModel::Contains(valid.state, kC, valid.events.size(), index, valid.events.at(index)),
            "三枝各自真实位置均落在出生和离开双界");
    }
    Require(!BranchOriginModel::Contains(valid.state, kC, valid.events.size(), 10, valid.events.at(9)),
        "根发布不能越过它离开前缀位置");
    Require(!BranchOriginModel::Contains(valid.state, kC, valid.events.size(), 9, valid.events.at(10)),
        "中间枝来源不能借祖先前缀位置");
    Require(!BranchOriginModel::Contains(valid.state, kC, valid.events.size(), 14, valid.events.back()),
        "当前枝来源不能超出完整事件长度");
    for (unsigned change = 0; change != 12; ++change) {
        auto invalid = valid;
        switch (change) {
            case 0: invalid.events.at(10).revision = 4; invalid.events.at(10).time = 2; break;
            case 1: invalid.events.at(3).revision = 11; invalid.events.at(3).time = 5; break;
            case 2: invalid.events.at(3).time = 6; break;
            case 3: invalid.events.at(10).time = 4; break;
            case 4: invalid.events.at(12).revision = 12; break;
            case 5: invalid.events.at(12).time = 6; break;
            case 6: invalid.events.at(10).address = kSibling; break;
            case 7: invalid.events.at(12).address = kA; break;
            case 8: invalid.events.at(10).address = {759, 2}; break;
            case 9: invalid.events.at(10).address = {758, 0}; break;
            case 10: invalid.events.at(10).time_domain = 8; break;
            default: invalid.events.at(10).event_id = 0; break;
        }
        ExpectInvalid(invalid, "出生前、离开后、兄弟或错误语境来源拒绝");
    }
}

void TestEmptyBoundaries() {
    stage = "empty-boundaries";
    auto value = ThreeBranches();
    value.state.forks.at(1) = {kB, kC, 10, 5, kDomain, 1, 1, 10, value.events.at(9)};
    value.events.erase(value.events.begin() + 10, value.events.begin() + 12);
    Require(Validate(value) == ErrorCode::SUCCESS, "未演化中间枝的空发布分区合法");
    auto impossible = Origin(kB, 11, 11, 5);
    Require(!BranchOriginModel::Contains(value.state, kC, value.events.size(), 10, impossible),
        "空分区不能容纳中间枝自己的发布");
    Fixture empty;
    empty.state.root_address = kA;
    empty.address = kC;
    empty.revision = 0;
    empty.time = 17;
    empty.state.forks = {{kA, kB, 0, 17, kDomain, 1, 1, 0, {}},
        {kB, kC, 0, 17, kDomain, 1, 1, 0, {}}};
    Require(Validate(empty) == ErrorCode::SUCCESS, "非零初始时刻空fork无虚构发布来源");
    const auto empty_original = empty;
    empty.events.push_back(Origin(kC, 1, 1, 17, 1, 1, WorldEventKind::ENTITY_CREATED));
    empty.revision = 1;
    Require(Validate(empty) == ErrorCode::SUCCESS, "空fork后的首实体发布属于当前新枝");
    auto invalid = empty_original;
    invalid.state.forks.at(0).anchor.time = 17;
    ExpectInvalid(invalid, "空fork的半份anchor不能冒充absence");
    invalid = empty_original;
    invalid.state.forks.at(0).revision = 1;
    ExpectInvalid(invalid, "空前缀不能声称有非零发布修订");
    invalid = empty_original;
    invalid.state.forks.at(1).time = 16;
    ExpectInvalid(invalid, "连续空fork的初始时间不得倒退");
    invalid = empty_original;
    invalid.state.forks.at(1).time = 18;
    invalid.time = 18;
    ExpectInvalid(invalid, "没有发布的连续空fork也不能递增初始时间");
    invalid = empty_original;
    invalid.time = 18;
    ExpectInvalid(invalid, "全空事件当前时刻不能脱离末出生边界");
    value.definition = value.time_version = 2;
    value.state.forks.at(1).definition_version = value.state.forks.at(1).time_domain_version = 2;
    for (std::size_t index = 10; index != value.events.size(); ++index) {
        value.events.at(index).definition_version = value.events.at(index).time_domain_version = 2;
    }
    Require(Validate(value) == ErrorCode::SUCCESS,
        "无新增事件的中间枝显式版本升级不制造时间或发布推进");
}

void TestChainAndAnchors() {
    stage = "chain-and-anchors";
    const auto good = ThreeBranches();
    for (unsigned change = 0; change != 22; ++change) {
        auto invalid = good;
        switch (change) {
            case 0: invalid.state.root_address = kB; break;
            case 1: invalid.state.root_address.world_id = 759; break;
            case 2: invalid.state.forks.at(0).parent = kB; break;
            case 3: invalid.state.forks.at(0).child = kA; break;
            case 4: invalid.state.forks.at(1).child = kB; break;
            case 5: invalid.state.forks.at(1).child = kA; break;
            case 6: invalid.state.forks.at(1).parent = kA; break;
            case 7: invalid.address = kSibling; break;
            case 8: invalid.state.forks.at(1).event_prefix = 9; break;
            case 9: invalid.state.forks.at(1).event_prefix = 15; break;
            case 10: invalid.state.forks.at(1).anchor = good.events.at(10); break;
            case 11: invalid.state.forks.at(1).anchor.address = kC; break;
            case 12: invalid.state.forks.at(1).revision = 11; break;
            case 13: invalid.state.forks.at(1).time = 6; break;
            case 14: invalid.state.forks.at(1).time_domain = 8; break;
            case 15: invalid.state.forks.at(1).definition_version = 0; break;
            case 16: invalid.state.forks.at(1).time_domain_version = 0; break;
            case 17: invalid.state.forks.at(1).definition_version = 2; break;
            case 18: invalid.state.forks.at(1).time_domain_version = 2; break;
            case 19: invalid.definition = 0; break;
            case 20: invalid.time_version = 0; break;
            default: invalid.domain = 0; break;
        }
        ExpectInvalid(invalid, "非连续链、错误锚、前缀或声明版本拒绝");
    }
    auto unknown = good;
    unknown.state.proof_version = 2;
    const auto unknown_original = unknown;
    Require(Validate(unknown) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && Same(unknown, unknown_original),
        "未知分支证明版本明确拒绝且来源不动");
    auto root = good;
    root.state.forks.clear(); root.address = kA; root.revision = 10; root.time = 5;
    root.events.resize(10);
    Require(Validate(root) == ErrorCode::SUCCESS, "无fork根分支的非空发布历史合法");
}

void TestHistoricalVersions() {
    stage = "historical-versions";
    auto value = ThreeBranches();
    value.definition = value.time_version = 2;
    value.state.forks.at(0).definition_version = value.state.forks.at(0).time_domain_version = 2;
    value.state.forks.at(1).definition_version = value.state.forks.at(1).time_domain_version = 2;
    for (std::size_t index = 10; index != value.events.size(); ++index) {
        value.events.at(index).definition_version = value.events.at(index).time_domain_version = 2;
    }
    value.state.forks.at(1).anchor = value.events.at(11);
    Require(Validate(value) == ErrorCode::SUCCESS && value.state.forks.front().anchor.definition_version == 1,
        "迁移current版本2而末祖先event历史版本1仍可fork");
    for (unsigned field = 0; field != 2; ++field) {
        auto invalid = value;
        if (field == 0) invalid.events.at(10).definition_version = 1;
        else invalid.events.at(10).time_domain_version = 1;
        ExpectInvalid(invalid, "中间枝新发布版本不能早于其真实出生安装版本");
    }
    auto leaving = value;
    leaving.state.forks.at(0).definition_version = leaving.state.forks.at(0).time_domain_version = 1;
    leaving.events.at(10).definition_version = leaving.events.at(10).time_domain_version = 1;
    Require(Validate(leaving) == ErrorCode::SUCCESS, "中间枝在自身演化内显式升级版本合法");
    for (unsigned field = 0; field != 2; ++field) {
        auto invalid = leaving;
        if (field == 0) invalid.events.at(3).definition_version = 2;
        else invalid.events.at(3).time_domain_version = 2;
        ExpectInvalid(invalid, "祖先非anchor发布版本不能晚于该祖先离开安装版本");
    }
    for (unsigned field = 0; field != 2; ++field) {
        auto invalid = value;
        if (field == 0) invalid.events.at(3).definition_version = 2;
        else invalid.events.at(3).time_domain_version = 2;
        ExpectInvalid(invalid, "根分区内历史发布版本不能在已升级后倒退");
        invalid = leaving;
        if (field == 0) {
            invalid.events.at(10).definition_version = 2;
            invalid.events.at(11).definition_version = 1;
        } else {
            invalid.events.at(10).time_domain_version = 2;
            invalid.events.at(11).time_domain_version = 1;
        }
        invalid.state.forks.at(1).anchor = invalid.events.at(11);
        ExpectInvalid(invalid, "中间分区内的版本倒退不能因合法出生离开界而放行");
    }
}

Fixture MaximumChain(std::size_t depth) {
    Fixture value;
    value.state.root_address = kA;
    value.address = {kA.world_id, 1 + depth};
    value.revision = depth + 1;
    value.time = static_cast<WorldTime>(depth + 1);
    for (std::size_t i = 0; i <= depth; ++i) {
        const WorldAddress issuing{kA.world_id, 1 + i};
        value.events.push_back(Origin(issuing, 1 + i, 1 + i, static_cast<WorldTime>(1 + i)));
        if (i < depth) value.state.forks.push_back({issuing, {kA.world_id, 2 + i}, 1 + i,
            static_cast<WorldTime>(1 + i), kDomain, 1, 1, 1 + i, value.events.back()});
    }
    return value;
}
void TestCapacity() {
    stage = "ancestor-capacity";
    const auto maximum = MaximumChain(64);
    Require(maximum.state.forks.size() == 64 && Validate(maximum) == ErrorCode::SUCCESS,
        "根不占edge容量且完整64条真实发布分叉合法");
    for (std::size_t i = 0; i != maximum.events.size(); ++i) {
        Require(BranchOriginModel::Contains(maximum.state, maximum.address, maximum.events.size(), i, maximum.events.at(i)),
            "最大链的全部祖先和当前发布仍可达");
    }
    const auto exceeded = MaximumChain(65);
    ExpectInvalid(exceeded, "第65条edge拒绝且不截断历史");
}

void TestOwningSection() {
    stage = "owning-section";
    static_assert(noexcept(std::declval<BranchOriginSection&>().Swap(std::declval<BranchOriginSection&>())));
    static_assert(noexcept(std::declval<BranchOriginState&>().Swap(std::declval<BranchOriginState&>())));
    Arm(0);
    BranchOriginSection absent;
    Disarm();
    Require(!absent.IsPresent() && absent.Get() == nullptr && allocation_calls == 0 && !injected,
        "absent section默认构造不分配");
    const auto full_state = MaximumChain(64).state;
    const BranchOriginSection source(full_state);
    const BranchOriginSection saved(source);
    auto altered = source;
    altered.Get()->forks.at(0).time = 900;
    Require(source == saved && altered != source && source.Get() != altered.Get(), "存在section深复制保护完整旧来源");
    auto old_state = ThreeBranches().state;
    old_state.root_address = {759, 91};
    BranchOriginSection old_target(old_state);
    const BranchOriginSection target_original(old_target);
    BranchOriginSection measured(old_target);
    Arm(std::numeric_limits<std::size_t>::max());
    measured = source;
    Disarm();
    const auto points = allocation_calls;
    Require(points != 0 && measured == source && source == saved && old_target == target_original,
        "完整copy赋值成功控制保护独立非空旧对象");
    for (std::size_t offset = 0; offset != points; ++offset) {
        BranchOriginSection target(old_target);
        bool caught = false;
        Arm(offset);
        try { target = source; }
        catch (const std::bad_alloc&) { caught = true; }
        Disarm();
        Require(caught && injected && target == target_original && source == saved,
            "每个实际section复制分配失败保护非空旧target和完整source");
        target = source;
        Require(target == source && source == saved, "同一完整复制输入失败后可成功重试");
    }
    BranchOriginSection full(source);
    Arm(0);
    absent.Swap(full);
    Disarm();
    Require(allocation_calls == 0 && !injected && absent == source && !full.IsPresent() && source == saved,
        "presence Swap无分配并完整交换拥有状态");
    Arm(0);
    old_target.Swap(absent);
    Disarm();
    Require(allocation_calls == 0 && !injected && old_target == source && absent == target_original && source == saved,
        "两个非空section Swap无分配且保护独立source");
    auto left_state = full_state;
    auto right_state = old_state;
    Arm(0);
    left_state.Swap(right_state);
    Disarm();
    Require(allocation_calls == 0 && !injected && left_state == old_state && right_state == full_state,
        "最大chain State Swap只交换完整容器与声明");
    std::printf("allocation_group=section_copy points=%zu success_control=passed\n", points);
}
}

int main() {
    TestOriginValues();
    TestPartitions();
    TestEmptyBoundaries();
    TestChainAndAnchors();
    TestCapacity();
    TestOwningSection();
    TestHistoricalVersions();
    std::printf("world_branch_origins checks=%zu status=passed\n", checks);
    return 0;
}
