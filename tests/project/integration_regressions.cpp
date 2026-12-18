#include <worldloom/kernel/world_presentation.hpp>
#include <worldloom/kernel/state_derivation.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/package/world_package_install_session.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>

static std::atomic<bool> fail_next{false};
void* operator new(std::size_t n) {
    if (fail_next.exchange(false)) throw std::bad_alloc();
    if (auto p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;

static int checks = 0, failures = 0;
void Check(bool value, const char* message) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << message << '\n';
    }
}

void Feedback() {
    WorldPresentationFeedbackDeduplicator dedup;
    WorldPresentationFeedback first;
    first.address = {1, 1};
    first.observer = {1};
    first.action_id = 1;
    first.revision = 1;
    first.knowledge = WorldObservationKnowledge::KNOWN;
    first.detail = WorldPresentationActionDetail{1, {1}, {2}, ActionState::COMPLETED, true, "ok"};
    bool deliver = false, all = true;
    for (u64 i = 1; i <= 1024; ++i) {
        auto f = first;
        f.action_id = i;
        all &= dedup.Accept(f, &deliver) == ErrorCode::SUCCESS && deliver;
    }
    Check(all && dedup.Size() == 1024, "dedup filled with real distinct feedback");
    Check(dedup.Accept(first, &deliver) == ErrorCode::SUCCESS && !deliver, "existing feedback suppressed");
    auto next = first;
    next.action_id = 1025;
    next.detail->reason = std::string(200, 'x');
    fail_next = true;
    auto code = dedup.Accept(next, &deliver);
    fail_next = false;
    Check(code != ErrorCode::SUCCESS && !deliver && dedup.Size() == 1024,
          "failed feedback adoption not delivered");
    Check(dedup.Accept(first, &deliver) == ErrorCode::SUCCESS && !deliver,
          "failed new feedback retains oldest dedup fact");
    Check(dedup.Accept(next, &deliver) == ErrorCode::SUCCESS && deliver, "legal feedback adopted");
    Check(dedup.Accept(first, &deliver) == ErrorCode::SUCCESS && deliver,
          "successful full queue evicts oldest only");
}

void Derivation() {
    const std::map<u32, PropertyValue> base{{1, PropertyValue(i64{100})}, {2, PropertyValue(5.0)}};
    PrototypeFieldLayer t1{1, "agile", {{2, PropertyValue(8.0)}}};
    const std::array<PrototypeFieldLayer, 1> traits{t1};
    const std::map<u32, PropertyValue> local{{1, PropertyValue(i64{80})}};
    const auto derived = SchemaStateDerivationEngine::DeriveFields(base, traits, local);
    Check(std::get<i64>(derived.at(1).StorageValue()) == 80 &&
          std::get<f64>(derived.at(2).StorageValue()) == 8.0,
          "schema 3-tier derivation overlays base -> trait -> local");
    const auto comp = SchemaStateDerivationEngine::ComputeMinimalOverrides(base, traits, derived);
    Check(comp.minimal_overrides.size() == 1 && !comp.purely_derived,
          "schema compaction strips redundant trait-matching fields");
}

void Classes() {
    ClassRevisionRegistry<3> registry;
    bool success = true;
    for (u32 i = 0; i < 3; ++i) {
        ClassRevisionPOD value{};
        value.class_id = i;
        value.revision_hash[31] = static_cast<u8>(i + 1);
        success &= registry.RegisterRevision(value) == ErrorCode::SUCCESS;
        success &= registry.FindByHash(value.revision_hash) != nullptr;
    }
    Check(success && registry.GetCount() == 3,
          "non-power-of-two registry collision chain terminates and resolves");
}

void Macro() {
    const std::vector<f64> init{10.0, 2.0};
    std::vector<f64> out = init;
    const OdeDerivativeFn fn = [](f64, std::span<const f64> y, std::span<const f64>, std::span<f64> dy) {
        dy[0] = -0.1 * y[0];
        dy[1] = 0.05 * y[0] - 0.1 * y[1];
    };
    Check(!GenericRK4Solver::StepRK4(0.0, init, {}, -1.0, fn, out) && out == init,
          "generic RK4 rejects negative dt and preserves output");
    const std::vector<f64> bad_state{std::numeric_limits<f64>::quiet_NaN(), 1.0};
    Check(!GenericRK4Solver::StepRK4(0.0, bad_state, {}, 1.0, fn, out) && out == init,
          "generic RK4 rejects NaN state and preserves output");
    Check(GenericRK4Solver::Integrate(0.0, 1.0, 0.25, init, {}, fn, out) && out.size() == 2,
          "generic RK4 integrates dynamic state");
}

void Graph() {
    DynamicCsrGraph<u32> graph;
    std::vector<DynamicEdgeInput<u32>> one{{1, 2, 10}};
    Check(graph.BuildFromEdges(one) && graph.EdgeCount() == 1, "legal CSR graph built");
    fail_next = true;
    const bool rebuilt = graph.BuildFromEdges(one);
    fail_next = false;
    Check(!rebuilt && graph.EdgeCount() == 1,
          "failed CSR candidate allocation preserves existing graph");

    std::vector<DynamicEdgeInput<u32>> chain;
    for (u32 i = 1; i <= 16; ++i) chain.push_back({i, i + 1, 10});
    Check(graph.BuildFromEdges(chain), "17-node chain built");
    const auto path = graph.FindShortestPath(1, 16, [](u32 tag) { return tag == 10; });
    Check(path.size() == 16 && path.front() == 1 && path.back() == 16,
          "CSR BFS path retains full vertex chain");
}

WorldPackageInstallableBundle Bundle() {
    const std::array<u8, 4> bytes{1, 2, 3, 4};
    std::vector<WorldPackageLockEntry> entries{{800, {1, 0, 0}, WorldPackageRole::FOUNDATION, 17, 23, 9}};
    std::vector<WorldPackageReleaseContentDescriptor> descriptors{{800, {1, 0, 0}, ComputeWorldPackageContentFingerprint(bytes), 4}};
    WorldPackageReleaseDocument release;
    WorldPackageInstallableBundle bundle;
    std::array<WorldPackageContentBlob, 1> blobs{{{800, {1, 0, 0}, bytes}}};
    if (WorldPackageReleaseBuilder::Build(entries, descriptors, &release) != ErrorCode::SUCCESS ||
        WorldPackageInstallableBundleCodec::Build(release, blobs, &bundle) != ErrorCode::SUCCESS) {
        throw std::runtime_error("bundle fixture");
    }
    return bundle;
}

void BundleBounds() {
    auto bundle = Bundle();
    std::vector<u8> encoded;
    WorldPackageInstallableBundle decoded;
    Check(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded) == ErrorCode::SUCCESS &&
          WorldPackageInstallableBundleCodec::Decode(encoded, &decoded) == ErrorCode::SUCCESS,
          "legal installable round trip");
    WorldPackageReleaseDocument release;
    Check(WorldPackageReleaseCodec::Decode(bundle.release_document_bytes, &release) == ErrorCode::SUCCESS,
          "release fixture decoded");
    const auto old = release.entries[0];
    std::vector<WorldPackageLockEntry> locks{old.lock_entry};
    std::vector<WorldPackageReleaseContentDescriptor> sizes{{800, {1, 0, 0}, old.content_fingerprint, (u64{1} << 32) + 4}};
    Check(WorldPackageReleaseBuilder::Build(locks, sizes, &release) == ErrorCode::SUCCESS,
          "oversized declaration fixture fingerprinted without large allocation");
    Check(WorldPackageReleaseCodec::Encode(release, &bundle.release_document_bytes) == ErrorCode::SUCCESS,
          "large size declaration encoded");
    bundle.header.release_fingerprint = release.release_fingerprint;
    bundle.header.release_document_bytes = static_cast<u32>(bundle.release_document_bytes.size());
    Check(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded) == ErrorCode::SUCCESS,
          "small forged byte stream encoded for decoder test");
    const auto old_fingerprint = decoded.header.release_fingerprint;
    Check(WorldPackageInstallableBundleCodec::Decode(encoded, &decoded) != ErrorCode::SUCCESS &&
          decoded.header.release_fingerprint == old_fingerprint,
          "u64 release size cannot alias u32 bundle content size; old output preserved");
}

void Wal(const std::filesystem::path& root) {
    const auto path = (root / "sequence.wal").string();
    WalWriter writer;
    Check(writer.Open(path.c_str(), true) == ErrorCode::SUCCESS, "WAL file opened");
    Check(writer.WriteTransaction(2, 2, {}, 55) == ErrorCode::SUCCESS, "initial WAL revision accepted for caller base1");
    const auto offset = writer.GetFileOffset();
    Check(writer.WriteTransaction(1, 1, {}, 55) == ErrorCode::ERR_WAL_SEQUENCE_INVALID && writer.GetFileOffset() == offset,
          "decreasing WAL rejected before buffered adoption");
    Check(writer.WriteTransaction(3, 2, {}, 55) == ErrorCode::ERR_WAL_SEQUENCE_INVALID && writer.GetFileOffset() == offset,
          "WAL same revision with different transaction rejected");
    Check(writer.WriteTransaction(2, 2, {}, 55) == ErrorCode::SUCCESS, "exact adjacent WAL retry accepted");
    Check(writer.Finish() == ErrorCode::SUCCESS, "accepted WAL finalized");
    std::vector<AtomicComponentPatch> patches;
    WalRecoveryOptions options{};
    options.base_revision = 1;
    auto recovered = WalRecoveryEngine::RecoverAndReplay(path.c_str(), patches, options);
    Check(recovered.error_code == ErrorCode::SUCCESS && recovered.recovered_revision == 2 && recovered.duplicates_skipped == 1,
          "writer-confirmed frames recover under declared base");
    Check(writer.Open(path.c_str()) == ErrorCode::SUCCESS, "validated WAL reopened");
    Check(writer.WriteTransaction(1, 1, {}) == ErrorCode::ERR_WAL_SEQUENCE_INVALID,
          "reopen inherits last accepted sequence");
    Check(writer.WriteTransaction(3, 3, {}, 77) == ErrorCode::SUCCESS && writer.Finish() == ErrorCode::SUCCESS,
          "legal next transaction appended after reopen");
}

void Install(const std::filesystem::path& root) {
    WorldPackageInstallSession session;
    auto bundle = Bundle();
    const auto install = root / "install";
    Check(WorldPackageInstallSession::OpenOrCreate(install.string(), &session) == ErrorCode::SUCCESS,
          "install root opened");
    Check(session.Install(bundle) == ErrorCode::SUCCESS, "actual bundle installed");
    WorldPackageInstallSessionIndexPersistenceCallbacks cb;
    cb.replace = [](const std::string&, const std::string&) { return false; };
    auto code = session.Uninstall(800, {1, 0, 0}, nullptr, cb);
    Check(code != ErrorCode::SUCCESS && session.ListInstalled().size() == 1,
          "failed index replacement retains installed entry");
    WorldPackageInstallableBundle loaded;
    Check(session.LoadBundle(800, {1, 0, 0}, &loaded) == ErrorCode::SUCCESS,
          "failed uninstall retains usable original bundle bytes");
}

int main() {
    const auto root = std::filesystem::current_path() /
        ("integration-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(root);
    Classes();
    Feedback();
    Derivation();
    Macro();
    Graph();
    BundleBounds();
    Wal(root);
    Install(root);
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures ? 1 : 0;
}
