#include <worldloom/core/json.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/state_derivation.hpp>

#include <array>
#include <cassert>
#include <iostream>
#include <map>
#include <string>

using namespace worldloom;
using namespace worldloom::kernel;

namespace {

void TestThreeTierFieldDerivation() {
    std::cout << "[Test 1] Running TestThreeTierFieldDerivation...\n";

    const std::map<u32, PropertyValue> base_human{
        {1, PropertyValue(static_cast<i64>(100))}, // max_hp
        {2, PropertyValue(static_cast<i64>(100))}, // cur_hp
        {3, PropertyValue(5.0)},                   // move_speed
        {4, PropertyValue(static_cast<i64>(10))}   // atk
    };

    PrototypeFieldLayer berserker{};
    berserker.layer_id = 1;
    berserker.label = "berserker";
    berserker.fields.emplace(3, PropertyValue(8.0));
    berserker.fields.emplace(4, PropertyValue(static_cast<i64>(25)));

    const std::array<PrototypeFieldLayer, 1> traits{berserker};
    const std::map<u32, PropertyValue> local{
        {2, PropertyValue(static_cast<i64>(70))},
        {99999, PropertyValue(std::string("scarred"))} // arbitrary high field ID & string scalar
    };

    const auto derived = SchemaStateDerivationEngine::DeriveFields(base_human, traits, local);
    assert(std::get<i64>(derived.at(1).StorageValue()) == 100);
    assert(std::get<i64>(derived.at(2).StorageValue()) == 70);
    assert(std::get<core::f64>(derived.at(3).StorageValue()) == 8.0);
    assert(std::get<i64>(derived.at(4).StorageValue()) == 25);
    assert(std::get<std::string>(derived.at(99999).StorageValue()) == "scarred");

    std::cout << "  -> Passed TestThreeTierFieldDerivation.\n";
}

void TestMinimalOverridesCompaction() {
    std::cout << "[Test 2] Running TestMinimalOverridesCompaction...\n";

    const std::map<u32, PropertyValue> base{
        {1, PropertyValue(static_cast<i64>(100))},
        {2, PropertyValue(static_cast<i64>(100))},
        {3, PropertyValue(5.0)}
    };
    PrototypeFieldLayer speed_trait{};
    speed_trait.layer_id = 2;
    speed_trait.fields.emplace(3, PropertyValue(8.0));
    const std::array<PrototypeFieldLayer, 1> traits{speed_trait};

    const std::map<u32, PropertyValue> damaged{
        {1, PropertyValue(static_cast<i64>(100))},
        {2, PropertyValue(static_cast<i64>(70))},
        {3, PropertyValue(8.0)}
    };
    const auto comp1 = SchemaStateDerivationEngine::ComputeMinimalOverrides(base, traits, damaged);
    assert(!comp1.purely_derived);
    assert(comp1.stripped_derived_fields == 2);
    assert(comp1.minimal_overrides.size() == 1);
    assert(std::get<i64>(comp1.minimal_overrides.at(2).StorageValue()) == 70);

    const std::map<u32, PropertyValue> healed{
        {1, PropertyValue(static_cast<i64>(100))},
        {2, PropertyValue(static_cast<i64>(100))},
        {3, PropertyValue(8.0)}
    };
    const auto comp2 = SchemaStateDerivationEngine::ComputeMinimalOverrides(base, traits, healed);
    assert(comp2.purely_derived && comp2.minimal_overrides.empty() && comp2.stripped_derived_fields == 3);

    const auto mutations = SchemaStateDerivationEngine::BuildDiffMutations(
        PersistentIdentity{42}, damaged, healed);
    assert(mutations.size() == 1 && mutations[0].field_id == 2);

    std::cout << "  -> Passed TestMinimalOverridesCompaction.\n";
}

void TestCatalogDefaultsDerivation() {
    std::cout << "[Test 3] Running TestCatalogDefaultsDerivation...\n";

    core::Value parsed;
    assert(core::ParseJson(R"({"default_fields":{"1":120,"3":6.5,"5":true,"9":"oak"}})", parsed) == core::JsonError::NONE);

    DefinitionCatalog catalog;
    const auto passthrough = [](const DefinitionBody&, const DefinitionSnapshot&, core::Value&,
                                DefinitionDiagnostic*, const ResourceRef*) {
        return DefinitionError::NONE;
    };
    const std::string_view schema_bytes = "prototype-schema-v1";
    const std::string_view sem_bytes = "prototype-semantics-v1";
    const auto s_span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(schema_bytes.data()), schema_bytes.size());
    const auto m_span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(sem_bytes.data()), sem_bytes.size());
    const VersionRef schema_ref{{"test", "schema", "proto"}, "1", definition_detail::Digest(s_span)};
    const VersionRef sem_ref{{"test", "semantics", "proto"}, "1", definition_detail::Digest(m_span)};
    assert(catalog.RegisterArtifact(schema_ref, s_span, catalog.Snapshot().Revision(), passthrough) == DefinitionError::NONE);
    assert(catalog.RegisterArtifact(sem_ref, m_span, catalog.Snapshot().Revision()) == DefinitionError::NONE);

    DefinitionBody body{};
    body.schema = schema_ref;
    body.semantics = sem_ref;
    body.content = parsed;
    CompiledDefinition compiled;
    assert(catalog.Compile(body, compiled) == DefinitionError::NONE);
    DefinitionLease lease;
    assert(catalog.Register(compiled, {"test", "prototype", "oak_hero"}, "1", {"test", "operation", "seed"},
                            catalog.Snapshot().Revision(), lease) == DefinitionError::NONE);

    const auto snap = catalog.Snapshot();
    PrototypeFieldLayer buff{};
    buff.layer_id = 7;
    buff.fields.emplace(3, PropertyValue(9.5));
    const std::array<PrototypeFieldLayer, 1> traits{buff};

    EntityState entity{};
    entity.identity = PersistentIdentity{77};
    entity.fields.emplace(1, PropertyValue(static_cast<i64>(85)));

    const auto derived = SchemaStateDerivationEngine::DeriveFromCatalog(
        snap, lease.Record()->reference, traits, entity);
    assert(std::get<i64>(derived.at(1).StorageValue()) == 85);
    assert(std::get<core::f64>(derived.at(3).StorageValue()) == 9.5);
    assert(std::get<bool>(derived.at(5).StorageValue()) == true);
    assert(std::get<std::string>(derived.at(9).StorageValue()) == "oak");

    std::cout << "  -> Passed TestCatalogDefaultsDerivation.\n";
}

} // namespace

int main() {
    TestThreeTierFieldDerivation();
    TestMinimalOverridesCompaction();
    TestCatalogDefaultsDerivation();
    std::cout << "ALL SCHEMA STATE DERIVATION TESTS PASSED!\n";
    return 0;
}
