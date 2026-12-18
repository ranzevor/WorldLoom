#include <worldloom/package/compatibility_report_service.hpp>

#include "../support/capability_fixtures.hpp"

#include <cassert>
#include <cstdio>
#include <string>

namespace {

using namespace worldloom::core;
using namespace worldloom::package;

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
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", message);
        std::exit(1);
    }
}

CapabilityContract MakeNumericContract(
    const worldloom::tests::CapabilityFixture& fixture,
    std::string id,
    std::string abs_err
) {
    auto contract = fixture.Contract(std::move(id), "100");
    contract.output.type = "number";
    contract.output.unit = "units";
    contract.absolute_error = Decimal{std::move(abs_err)};
    return contract;
}

void TestExCompat07ReportReuseAndConditionChanges() {
    worldloom::tests::CapabilityFixture fixture;

    // EX-COMPAT-04 / EX-COMPAT-07 composition: provider(0.03) + mapping(0.05) = 0.08 <= req(0.10).
    const auto provider = fixture.Publish(MakeNumericContract(fixture, "provider-a", "0.03"));
    auto mapping = fixture.Mapping("map-a");
    mapping.source.type = "number";
    mapping.source.unit = "units";
    mapping.target.type = "number";
    mapping.target.unit = "units";
    mapping.scale = Decimal{"1"};
    mapping.offset = Decimal{"0"};
    mapping.absolute_error = Decimal{"0.05"};
    const auto mapping_ref = fixture.Publish(mapping);
    const auto req_ok = fixture.Publish(MakeNumericContract(fixture, "req-010", "0.10"));

    AuthorizationService auth("worldloom.local");
    const CommonPrincipalRef author{"worldloom.local", "author"};
    CommonScope scope;
    scope.project = CommonResourceRef{"worldloom.local", "project", "proj-compat"};
    scope.world = CommonResourceRef{"worldloom.local", "world", "w-compat"};
    auth.GrantPermission(author, "capability:check", scope);
    auth.GrantPermission(author, "capability:adopt", scope);

    CompatibilityReportService svc("worldloom.local");
    const CompatibilityCheckInput input1{
        req_ok,
        provider,
        {mapping_ref},
        Value(Value::Object{{"mode", Value("deterministic")}})};

    VerifiedCompatibilityEntry entry1;
    CommonServiceError err;
    Require(svc.EvaluateOrReuse(fixture.definitions.catalog.Snapshot(), input1, author, scope, auth, entry1, &err),
            "Initial compatibility check succeeds");
    Check(!entry1.reused_from_cache && svc.EvaluationCount() == 1 && svc.CacheSize() == 1,
          "First check evaluates fresh and populates cache");
    Check(entry1.report.status == CompatibilityStatus::SATISFIED &&
              entry1.report.absolute_error.text == "8e-2",
          "Composed absolute error equals 0.08 (8e-2) <= 0.10 (1e-1)");

    // Second request with identical inputs and snapshot reuses cached report without re-evaluating.
    VerifiedCompatibilityEntry entry2;
    Require(svc.EvaluateOrReuse(fixture.definitions.catalog.Snapshot(), input1, author, scope, auth, entry2, &err),
            "Repeated check with identical inputs succeeds");
    Check(entry2.reused_from_cache && svc.EvaluationCount() == 1 &&
              entry2.input_id == entry1.input_id &&
              entry2.report_ref == entry1.report_ref,
          "EX-COMPAT-07: Identical request reuses cached compatibility report");

    // Pre-adoption verification checks baseline & adoption authority and reuses valid report.
    VerifiedCompatibilityEntry adopted_verified;
    Require(svc.VerifyReportForAdoption(
                fixture.definitions.catalog.Snapshot(), entry1, input1, author, scope, auth, adopted_verified, &err),
            "Pre-adoption verification succeeds when authorized and baseline matches");
    Check(adopted_verified.reused_from_cache && svc.EvaluationCount() == 1,
          "Adoption verification reuses valid matching report");

    // Revoking capability:adopt must fail adoption check even if cached report exists.
    (void)auth.RevokePermission(author, "capability:adopt", scope);
    VerifiedCompatibilityEntry auth_fail_out;
    Check(!svc.VerifyReportForAdoption(
              fixture.definitions.catalog.Snapshot(), entry1, input1, author, scope, auth, auth_fail_out, &err) &&
              err.code == ServiceErrorCode::WL_AUTH_DENIED,
          "Adoption verification denies when capability:adopt authority is revoked");
    auth.GrantPermission(author, "capability:adopt", scope);

    // Tighten requirement upper bound from 0.10 to 0.05 before adoption -> invalidates reuse, returns UNSATISFIED.
    const auto req_tight = fixture.Publish(MakeNumericContract(fixture, "req-005", "0.05"));
    const CompatibilityCheckInput input_tight{
        req_tight,
        provider,
        {mapping_ref},
        input1.runtime_context};

    VerifiedCompatibilityEntry tight_verified;
    Check(!svc.VerifyReportForAdoption(
              fixture.definitions.catalog.Snapshot(), entry1, input_tight, author, scope, auth, tight_verified, &err),
          "EX-COMPAT-07: Tightening bound to 0.05 rejects adoption");
    Check(svc.EvaluationCount() == 2 &&
              !tight_verified.reused_from_cache &&
              tight_verified.report.status == CompatibilityStatus::UNSATISFIED &&
              tight_verified.report.requirement == req_tight &&
              tight_verified.report.absolute_error.text == "8e-2" &&
              err.code == ServiceErrorCode::WL_RULE_REJECTED &&
              err.reason.find("8e-2") != std::string::npos &&
              err.reason.find("5e-2") != std::string::npos,
          "EX-COMPAT-07: Report records tightened requirement ref and 8e-2 vs 5e-2 comparison");

    // Changing provider or runtime context produces fresh evaluation with updated inputs.
    const auto provider2 = fixture.Publish(MakeNumericContract(fixture, "provider-b", "0.04"));
    const CompatibilityCheckInput input_new_provider{
        req_ok,
        provider2,
        {mapping_ref},
        Value(Value::Object{{"mode", Value("updated-runtime")}})};
    VerifiedCompatibilityEntry entry_new_prov;
    Require(svc.EvaluateOrReuse(
                fixture.definitions.catalog.Snapshot(), input_new_provider, author, scope, auth, entry_new_prov, &err),
            "Changed provider/runtime context succeeds");
    Check(!entry_new_prov.reused_from_cache && svc.EvaluationCount() == 3 &&
              entry_new_prov.report.provider == provider2 &&
              entry_new_prov.report.absolute_error.text == "9e-2",
          "Changed provider & context produce fresh report referencing new provider (0.04+0.05=0.09)");
}

} // namespace

int main() {
    TestExCompat07ReportReuseAndConditionChanges();
    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=compatibility_report_reuse checks=%u\n", g_checks);
    return 0;
}
