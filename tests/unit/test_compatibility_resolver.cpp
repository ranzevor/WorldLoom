#include "../support/capability_fixtures.hpp"

#include <worldloom/package/compatibility_resolver.hpp>

#include <cassert>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace worldloom;
using namespace worldloom::package;

namespace {

SemVerRange MustRange(std::string_view spec) {
    SemVerRange range;
    assert(ParseSemVerRange(spec, range));
    return range;
}

SemVerVersion MustVer(std::string_view text) {
    SemVerVersion v;
    assert(ParseSemVer(text, v));
    return v;
}

} // namespace

void TestSemVerRangesAndSubtyping() {
    SemVerVersion v;
    assert(!ParseSemVer("01.0.0", v));
    assert(!ParseSemVer("1.2", v));
    assert(!ParseSemVer("1.2.3.4", v));
    assert(ParseSemVer("0.2.3", v) && FormatSemVer(v) == "0.2.3");

    const auto zero_caret = MustRange("^0.2.3");
    assert(SatisfiesRange(MustVer("0.2.3"), zero_caret));
    assert(SatisfiesRange(MustVer("0.2.9"), zero_caret));
    assert(!SatisfiesRange(MustVer("0.3.0"), zero_caret));
    assert(!SatisfiesRange(MustVer("0.2.2"), zero_caret));

    const auto compound = MustRange(">=1.2.0 <2.0.0 || ^3.1.0");
    assert(SatisfiesRange(MustVer("1.2.0"), compound));
    assert(SatisfiesRange(MustVer("1.9.9"), compound));
    assert(!SatisfiesRange(MustVer("2.0.0"), compound));
    assert(SatisfiesRange(MustVer("3.4.0"), compound));
    assert(!SatisfiesRange(MustVer("4.0.0"), compound));

    tests::CapabilityFixture fixture;
    auto int_domain = fixture.Domain("value", "0", "10");
    auto frac_domain = fixture.Domain("value", "0", "10");
    frac_domain.type = "number";
    frac_domain.allowed = std::vector<core::Value>{core::Value(core::Decimal{"1.5"})};
    assert(!capability_detail::Contains(int_domain, frac_domain));

    auto zero_scale = fixture.Mapping("zero-scale");
    zero_scale.source.type = "number";
    zero_scale.scale = core::Decimal{"0"};
    zero_scale.offset = core::Decimal{"7"};
    CapabilityDomain mapped;
    assert(capability_detail::TransformDomain(zero_scale.source, zero_scale, mapped));
    assert(mapped.type == "integer" && mapped.minimum && mapped.minimum->text == "7e0");
}

void TestDiamondBacktrackingAndDeduplication() {
    CompatibilityDependencySolver solver;
    assert(solver.AddCandidate({"pkg-shared", MustVer("1.2.0"), "sha-shared-120", {}, {}}));
    assert(solver.AddCandidate({"pkg-shared", MustVer("1.3.0"), "sha-shared-130", {}, {}}));
    assert(solver.AddCandidate({"pkg-shared", MustVer("2.0.0"), "sha-shared-200", {}, {}}));

    assert(solver.AddCandidate({"pkg-a", MustVer("1.1.0"), "sha-a-110", {{"pkg-shared", MustRange("^1.0.0")}}, {}}));
    assert(solver.AddCandidate({"pkg-a", MustVer("1.2.0"), "sha-a-120", {{"pkg-shared", MustRange(">=2.0.0")}}, {}}));
    assert(solver.AddCandidate({"pkg-b", MustVer("1.0.0"), "sha-b-100", {{"pkg-shared", MustRange("^1.0.0")}}, {}}));

    // Duplicate edges on the same target package are combined cleanly.
    assert(solver.AddCandidate({"app-root", MustVer("1.0.0"), "sha-root-100",
        {
            {"pkg-a", MustRange(">=1.0.0")},
            {"pkg-a", MustRange("<2.0.0")},
            {"pkg-b", MustRange("^1.0.0")}
        }, {}}));

    const auto result = solver.Solve({{"app-root", MustRange("^1.0.0")}});
    assert(result.status == DependencySolveStatus::RESOLVED);
    assert(result.load_order.size() == 4);
    std::map<std::string, std::size_t> pos;
    std::map<std::string, SemVerVersion> ver;
    for (std::size_t i = 0; i < result.assignments.size(); ++i) {
        pos[result.assignments[i].package_id] = i;
        ver[result.assignments[i].package_id] = result.assignments[i].version;
    }
    assert(ver["pkg-a"] == MustVer("1.1.0"));
    assert(ver["pkg-b"] == MustVer("1.0.0"));
    assert(ver["pkg-shared"] == MustVer("1.3.0"));
    assert(pos["pkg-shared"] < pos["pkg-a"]);
    assert(pos["pkg-shared"] < pos["pkg-b"]);
    assert(pos["pkg-a"] < pos["app-root"]);
    assert(pos["pkg-b"] < pos["app-root"]);
    assert(!result.lock_digest.empty());

    const auto repeat = solver.Solve({{"app-root", MustRange("^1.0.0")}});
    assert(repeat.status == DependencySolveStatus::RESOLVED && repeat.lock_digest == result.lock_digest);
}

void TestArbitraryScaleBeyondLegacyPodLimits() {
    CompatibilityDependencySolver solver;
    std::vector<PackageDependencyEdge> hub_deps;
    // 320 packages and 16 hub dependencies exceed the legacy 256-node / 8-edge POD bounds.
    for (int i = 0; i < 320; ++i) {
        const std::string id = "mod-" + std::to_string(i);
        std::vector<PackageDependencyEdge> deps;
        if (i > 0) {
            deps.push_back({"mod-" + std::to_string(i - 1), MustRange("^1.0.0")});
        }
        assert(solver.AddCandidate({id, MustVer("1.0.0"), "sha-" + std::to_string(i), std::move(deps), {}}));
    }
    for (int j = 0; j < 16; ++j) {
        hub_deps.push_back({"mod-" + std::to_string(300 + j), MustRange("^1.0.0")});
    }
    assert(solver.AddCandidate({"world-hub", MustVer("1.0.0"), "sha-hub", std::move(hub_deps), {}}));

    const auto res = solver.Solve({{"world-hub", MustRange("^1.0.0")}});
    assert(res.status == DependencySolveStatus::RESOLVED);
    assert(res.load_order.size() == 317);
    assert(res.load_order.front() == "mod-0");
    assert(res.load_order.back() == "world-hub");
}

void TestUnsatisfiableMissingAndCycles() {
    CompatibilityDependencySolver solver;
    assert(solver.AddCandidate({"core", MustVer("1.0.0"), "c1", {}, {}}));
    assert(solver.AddCandidate({"core", MustVer("2.0.0"), "c2", {}, {}}));
    assert(solver.AddCandidate({"left", MustVer("1.0.0"), "l1", {{"core", MustRange("^1.0.0")}}, {}}));
    assert(solver.AddCandidate({"right", MustVer("1.0.0"), "r1", {{"core", MustRange("^2.0.0")}}, {}}));

    const auto conflict = solver.Solve({{"left", MustRange("^1.0.0")}, {"right", MustRange("^1.0.0")}});
    assert(conflict.status == DependencySolveStatus::UNSATISFIABLE_CONSTRAINTS);
    assert(!conflict.conflicting_constraints.empty());
    assert(conflict.conflicting_constraints.front().target_package == "core");

    const auto missing = solver.Solve({{"absent-mod", MustRange("^1.0.0")}});
    assert(missing.status == DependencySolveStatus::MISSING_PACKAGE);

    CompatibilityDependencySolver cyclic;
    assert(cyclic.AddCandidate({"a", MustVer("1.0.0"), "a1", {{"b", MustRange("^1.0.0")}}, {}}));
    assert(cyclic.AddCandidate({"b", MustVer("1.0.0"), "b1", {{"c", MustRange("^1.0.0")}}, {}}));
    assert(cyclic.AddCandidate({"c", MustVer("1.0.0"), "c1", {{"a", MustRange("^1.0.0")}}, {}}));
    const auto cyc_res = cyclic.Solve({{"a", MustRange("^1.0.0")}});
    assert(cyc_res.status == DependencySolveStatus::CYCLIC_DEPENDENCY);
    assert(cyc_res.cycle_path.size() >= 4);
    assert(cyc_res.cycle_path.front() == cyc_res.cycle_path.back());

    // Prefer acyclic earlier version if latest version forms a cycle.
    CompatibilityDependencySolver fallback;
    assert(fallback.AddCandidate({"node-a", MustVer("2.0.0"), "na2", {{"node-b", MustRange("^1.0.0")}}, {}}));
    assert(fallback.AddCandidate({"node-a", MustVer("1.0.0"), "na1", {}, {}}));
    assert(fallback.AddCandidate({"node-b", MustVer("1.0.0"), "nb1", {{"node-a", MustRange("^2.0.0")}}, {}}));
    const auto acyclic = fallback.Solve({{"node-b", MustRange("^1.0.0")}});
    assert(acyclic.status == DependencySolveStatus::CYCLIC_DEPENDENCY);
    const auto clean = fallback.Solve({{"node-a", MustRange(">=1.0.0")}});
    assert(clean.status == DependencySolveStatus::RESOLVED);
    assert(clean.assignments.size() == 1 && clean.assignments.front().version == MustVer("1.0.0"));
}

void TestAuthorUpgradeDispositions() {
    tests::CapabilityFixture fixture;
    const auto meaning_v1 = fixture.meaning;
    const auto meaning_v2 = tests::InstallArtifact(fixture.definitions.catalog, "doubled-meaning", "y=2x/1");

    auto req_v1_contract = fixture.Contract("req-v1", "100");
    req_v1_contract.meaning = meaning_v1;
    req_v1_contract.output.meaning = meaning_v1;
    const auto req_v1 = fixture.Publish(req_v1_contract);

    auto prov_w1_contract = fixture.Contract("prov-w1", "200");
    prov_w1_contract.meaning = meaning_v1;
    prov_w1_contract.output.meaning = meaning_v1;
    const auto prov_w1 = fixture.Publish(prov_w1_contract);

    auto prov_w2_contract = fixture.Contract("prov-w2", "200");
    prov_w2_contract.meaning = meaning_v2;
    prov_w2_contract.output.meaning = meaning_v2;
    const auto prov_w2 = fixture.Publish(prov_w2_contract);

    auto req_v2_contract = fixture.Contract("req-v2", "100");
    req_v2_contract.meaning = meaning_v2;
    req_v2_contract.output.meaning = meaning_v2;
    req_v2_contract.retained = {meaning_v1};
    const auto req_v2 = fixture.Publish(req_v2_contract);

    const kernel::VersionRef w1_world{{"test", "world", "w1"}, "1", "sha-w1"};
    const core::Value ctx(core::Value::Object{{"mode", core::Value("upgrade")}});

    UpgradeEvaluationResult eval;

    // 1. Unspecified disposition maintains W1 and reports missing policy.
    {
        const ConsumerCapabilityBindingSpec spec{
            "y-query", req_v1, prov_w1, std::nullopt, prov_w2, {},
            UpgradeDisposition::UNSPECIFIED, true, "", w1_world, 12
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, {&spec, 1}, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::MISSING_POLICY && !eval.target_adopted);
        assert(eval.bindings.front().state == BindingState::MISSING_DISPOSITION);
    }

    // 2. BLOCK_UPGRADE preserves W1 on semantic mismatch.
    {
        const ConsumerCapabilityBindingSpec spec{
            "y-query", req_v1, prov_w1, std::nullopt, prov_w2, {},
            UpgradeDisposition::BLOCK_UPGRADE, true, "", w1_world, 12
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, {&spec, 1}, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::BLOCKED && !eval.target_adopted);
        assert(eval.bindings.front().state == BindingState::BLOCKED_CONFLICT);
        assert(eval.bindings.front().active_provider == prov_w1);
    }

    // 3. SYNCHRONOUS_MIGRATE failure rolls back whole batch; retry adopts target.
    {
        const ConsumerCapabilityBindingSpec failed_specs[2] = {
            {"unchanged-cap", req_v1, prov_w1, req_v1, prov_w1, {}, UpgradeDisposition::SYNCHRONOUS_MIGRATE, true, "", w1_world, 12},
            {"y-query", req_v1, prov_w1, req_v2, prov_w2, {}, UpgradeDisposition::SYNCHRONOUS_MIGRATE, false, "consumer V2 staging failed", w1_world, 12}
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, failed_specs, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::PREPARATION_FAILED && !eval.target_adopted);
        assert(eval.bindings[0].state == BindingState::ACTIVE_ON_SOURCE);
        assert(eval.bindings[1].state == BindingState::PREPARATION_ERROR);

        const ConsumerCapabilityBindingSpec fixed_specs[2] = {
            {"unchanged-cap", req_v1, prov_w1, req_v1, prov_w1, {}, UpgradeDisposition::SYNCHRONOUS_MIGRATE, true, "", w1_world, 12},
            {"y-query", req_v1, prov_w1, req_v2, prov_w2, {}, UpgradeDisposition::SYNCHRONOUS_MIGRATE, true, "", w1_world, 12}
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, fixed_specs, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::ADOPTED_TARGET && eval.target_adopted);
        assert(eval.bindings[1].state == BindingState::ACTIVE_ON_TARGET);
        assert(eval.bindings[1].active_requirement == req_v2 && eval.bindings[1].active_provider == prov_w2);
        assert(ValidateBindingWriteAccess(eval.bindings[1]));
    }

    // 4. DEFER_BINDING adopts target world for compatible bindings and suspends incompatible one with recovery conditions.
    {
        const ConsumerCapabilityBindingSpec deferred_specs[2] = {
            {"stable-cap", req_v1, prov_w1, std::nullopt, prov_w1, {}, UpgradeDisposition::BLOCK_UPGRADE, true, "", w1_world, 12},
            {"y-query", req_v1, prov_w1, std::nullopt, prov_w2, {}, UpgradeDisposition::DEFER_BINDING, true, "", w1_world, 12}
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, deferred_specs, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::ADOPTED_WITH_DEFERRED && eval.target_adopted && eval.has_deferred);
        assert(eval.bindings[0].state == BindingState::ACTIVE_ON_TARGET);
        assert(eval.bindings[1].state == BindingState::DEFERRED && !eval.bindings[1].recovery_conditions.empty());
        std::string write_err;
        assert(!ValidateBindingWriteAccess(eval.bindings[1], &write_err));
    }

    // 5. ISOLATED_COMPATIBLE pins legacy view to read-only historical world boundary while W2 advances.
    {
        const ConsumerCapabilityBindingSpec iso_specs[2] = {
            {"modern-cap", req_v1, prov_w1, req_v2, prov_w2, {}, UpgradeDisposition::SYNCHRONOUS_MIGRATE, true, "", w1_world, 12},
            {"legacy-view", req_v1, prov_w1, std::nullopt, prov_w2, {}, UpgradeDisposition::ISOLATED_COMPATIBLE, true, "", w1_world, 42}
        };
        assert(EvaluateWorldUpgrade(fixture.definitions.catalog.Snapshot(), nullptr, iso_specs, ctx, eval) == kernel::DefinitionError::NONE);
        assert(eval.outcome == UpgradeOutcome::ADOPTED_WITH_ISOLATION && eval.target_adopted && eval.has_isolated);
        assert(eval.bindings[0].state == BindingState::ACTIVE_ON_TARGET);
        const auto& legacy = eval.bindings[1];
        assert(legacy.state == BindingState::ISOLATED_READ_ONLY && legacy.read_only && !legacy.allows_write);
        assert(legacy.isolation_pin && legacy.isolation_pin->pinned_revision == 42 && legacy.isolation_pin->source_world == w1_world);
        std::string write_err;
        assert(!ValidateBindingWriteAccess(legacy, &write_err) && write_err.find("read-only") != std::string::npos);
    }
}

int main() {
    TestSemVerRangesAndSubtyping();
    TestDiamondBacktrackingAndDeduplication();
    TestArbitraryScaleBeyondLegacyPodLimits();
    TestUnsatisfiableMissingAndCycles();
    TestAuthorUpgradeDispositions();
    std::cout << "status=passed suite=compatibility_resolver scenarios=5\n";
    return 0;
}
