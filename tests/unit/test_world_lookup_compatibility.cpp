// 零句柄旧调用保持源码兼容，完整发行键查询保持强类型约束。
#include <worldloom/kernel/world_runtime.hpp>

#include <concepts>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{797, 1};
unsigned checks = 0;
void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL check=%u %s\n", checks, reason); std::exit(1); }
}
ActionRequest Request(const WorldRuntime& runtime) {
    ActionRequest result; result.address = runtime.GetAddress(); result.actor = {1}; result.target = {1};
    result.rule_id = 11; result.request_id = 111; return result;
}
ActionEvaluation Increment(const ActionSnapshot& view) {
    ActionEvaluation result; result.state = ActionState::COMPLETED;
    result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})}}; return result;
}
void TestLegacyEmptyHandles() {
    WorldRuntime runtime(kAddress);
    Require(runtime.CreateEntity({1}, {{1, PropertyValue(i64{7})}}).Succeeded(), "旧入口正式创建字段");
    Require(runtime.RegisterRule(11, Increment) == ErrorCode::SUCCESS, "旧入口安装真实数值规则");
    const auto receipt = runtime.SubmitAction(Request(runtime));
    Require(receipt.Succeeded() && runtime.ReadField({1}, 1) == PropertyValue(i64{8}), "旧入口真实行动采用字段");
    const auto snapshot = runtime.Snapshot();
    const bool empty_entity = snapshot.HasEntity({});
    const auto empty_field = snapshot.ReadField({}, 1);
    const auto empty_action = runtime.GetAction({});
    Require(!empty_entity && !empty_field && !empty_action, "三个旧空句柄调用均保持未找到行为");
    Require(snapshot.HasEntity({1}) && snapshot.ReadField({1}, 1) == PropertyValue(i64{8}) &&
        runtime.GetAction({1})->action_id == receipt.action_id, "旧非零花括号句柄可查询真实对象");
    Require(!snapshot.HasEntity(PersistentIdentity{}) && !snapshot.ReadField(PersistentIdentity{}, 1) &&
        !runtime.GetAction(ActionId{}), "显式旧零句柄与空花括号结果相同");
}

#if __has_include(<worldloom/kernel/world_branch_origins.hpp>)
template<class Identity>
concept SnapshotEntityQuery = requires(const WorldSnapshot& snapshot, const Identity& key) {
    { snapshot.HasEntity(key) } -> std::same_as<bool>;
};
template<class Identity>
concept SnapshotFieldQuery = requires(const WorldSnapshot& snapshot, const Identity& key) {
    { snapshot.ReadField(key, 1) } -> std::same_as<std::optional<PropertyValue>>;
};
template<class Identity>
concept RuntimeActionQuery = requires(const WorldRuntime& runtime, const Identity& key) {
    { runtime.GetAction(key) } -> std::same_as<std::optional<ActionRecord>>;
};
static_assert(SnapshotEntityQuery<IssuedEntityIdentity> && SnapshotFieldQuery<IssuedEntityIdentity>);
static_assert(!SnapshotEntityQuery<IssuedActionIdentity> && !SnapshotEntityQuery<IssuedEventIdentity> &&
    !SnapshotEntityQuery<IssuedRelationIdentity>);
static_assert(!SnapshotFieldQuery<IssuedActionIdentity> && !SnapshotFieldQuery<IssuedEventIdentity> &&
    !SnapshotFieldQuery<IssuedRelationIdentity>);
static_assert(RuntimeActionQuery<IssuedActionIdentity> && !RuntimeActionQuery<IssuedEntityIdentity> &&
    !RuntimeActionQuery<IssuedEventIdentity> && !RuntimeActionQuery<IssuedRelationIdentity>);
static_assert(!std::is_convertible_v<IssuedEntityIdentity, PersistentIdentity> &&
    !std::is_convertible_v<IssuedActionIdentity, ActionId>);

RelationOptions Options() {
    RelationOptions result; result.limits.source = {"lookup-capacity", 1, 79701};
    RelationTypeDefinition type; type.key = {100, 1}; type.meaning = "物件归属";
    type.source = {"lookup-kind", 1, 79702}; type.roles = {{1, "物件", 1, 1, true}};
    result.types.emplace(type.key, type); return result;
}
void TestTypedIssuedHandles() {
    WorldRuntime runtime(kAddress, 4, 0, 2, 3, Options());
    Require(runtime.CreateEntity({1}, {{1, PropertyValue(i64{7})}}).Succeeded(), "关系入口真实实体出生");
    Require(runtime.RegisterRule(11, Increment, {"lookup-increment", 1, 79703}) == ErrorCode::SUCCESS,
        "关系入口安装带来源的真实规则");
    const auto receipt = runtime.SubmitAction(Request(runtime));
    Require(receipt.Succeeded(), "关系入口真实采用数值效果");
    const IssuedEntityIdentity entity{kAddress, 1}; const IssuedActionIdentity action{kAddress, receipt.action_id};
    const auto snapshot = runtime.Snapshot();
    Require(snapshot.HasEntity(entity) && snapshot.ReadField(entity, 1) == PropertyValue(i64{8}) &&
        runtime.GetAction(action)->action_id == receipt.action_id, "具名完整键查询真实实体字段和行动");
    Require(!snapshot.HasEntity(IssuedEntityIdentity{{797, 2}, 1}) &&
        !snapshot.ReadField(IssuedEntityIdentity{{797, 2}, 1}, 1) &&
        !runtime.GetAction(IssuedActionIdentity{{797, 2}, receipt.action_id}), "完整键查询拒绝不同发行地址");
    Require(!snapshot.HasEntity(IssuedEntityIdentity{}) && !snapshot.ReadField(IssuedEntityIdentity{}, 1) &&
        !runtime.GetAction(IssuedActionIdentity{}), "具名完整零键保持未找到");
    Require(snapshot.HasEntity({1}) && !snapshot.HasEntity({}) && snapshot.ReadField({1}, 1) == PropertyValue(i64{8}) &&
        !snapshot.ReadField({}, 1) && runtime.GetAction({1})->action_id == receipt.action_id && !runtime.GetAction({}),
        "关系世界同样保留全部旧花括号查询");
}
#endif
}

int main() {
    TestLegacyEmptyHandles();
#if __has_include(<worldloom/kernel/world_branch_origins.hpp>)
    TestTypedIssuedHandles();
#endif
    std::printf("world_lookup_compatibility checks=%u\n", checks);
}
