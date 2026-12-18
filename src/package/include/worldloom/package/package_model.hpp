#pragma once

#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/core/json.hpp>

namespace worldloom::package::package_model {
[[nodiscard]] inline core::JsonLimits ModelJsonLimits() noexcept {
    core::JsonLimits lim;
    lim.max_depth = 64;
    lim.max_nodes = 500'000u;
    lim.max_bytes = 8u * 1024u * 1024u;
    lim.max_string_bytes = 4u * 1024u * 1024u;
    lim.max_container_items = 100'000u;
    return lim;
}

[[nodiscard]] inline bool DecodePayload(std::string_view encoded, core::Value& out) {
    if (encoded.empty()) {
        out = core::Value(core::Value::Object{});
        return true;
    }
    core::Value wrap;
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size());
    if (core::DecodeValue(bytes, wrap) == core::ValueError::NONE) {
        if (const auto* p = core::Member(wrap, "payload")) {
            if (const auto* s = std::get_if<std::string>(&p->data)) {
                return core::ParseJson(*s, out, nullptr, ModelJsonLimits()) == core::JsonError::NONE;
            }
        }
    }
    return core::ParseJson(encoded, out, nullptr, ModelJsonLimits()) == core::JsonError::NONE;
}

[[nodiscard]] inline WorldModelDefinition MakeModelSkeleton(
    std::string id,
    std::map<kernel::RuleId, kernel::RuleImplementationSource> rules,
    std::function<core::ErrorCode(kernel::WorldRuntime&, std::string*)> bind_fn,
    std::function<core::ErrorCode(const kernel::WorldSnapshot&, kernel::PersistentIdentity, std::string_view, WorldModelQueryResult*, std::string*)> query_fn = nullptr
) {
    WorldModelDefinition def;
    def.contract.schema_version = 1;
    def.contract.key = {std::move(id), 1};
    def.contract.implementation_fingerprint = 0x574C4D31ULL ^ static_cast<core::u64>(rules.size());
    def.contract.extension_level = WorldExtensionLevel::MODEL;
    def.contract.profile = kernel::WorldRuntimeProfile::RELATIONS;
    def.contract.time_unit = "tick";
    def.contract.checkpoint_schema = "worldloom.checkpoint/1";
    def.contract.random_policy = "deterministic_splitmix64";
    def.contract.presentation_policy = "manifest_driven_v1";
    def.contract.rule_sources = std::move(rules);
    def.contract.queries = {{"summary", "World capability summary JSON", "json", kernel::PropertyValueKind::TEXT}};
    def.contract.retained_semantics = {"world_state", "relations"};
    def.bind = std::move(bind_fn);
    def.validate_checkpoint = [](const kernel::WorldCheckpoint&, std::string*) { return core::ErrorCode::SUCCESS; };
    def.checkpoint_validation_reads_entities = false;
    if (query_fn) {
        def.query = std::move(query_fn);
    } else {
        def.query = [](const kernel::WorldSnapshot& snap, kernel::PersistentIdentity, std::string_view,
                       WorldModelQueryResult* out, std::string*) {
            out->knowledge = WorldModelKnowledge::KNOWN;
            out->value = kernel::PropertyValue(std::string("{\"revision\":") + std::to_string(snap.revision) + "}");
            out->source = "worldloom.builtin";
            return core::ErrorCode::SUCCESS;
        };
    }
    def.evolution.next_boundary = [](const kernel::WorldRuntime&, kernel::WorldTime, std::optional<kernel::WorldTime>* out, std::string*) {
        if (out) *out = std::nullopt;
        return core::ErrorCode::SUCCESS;
    };
    def.evolution.process_due = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
    def.evolution.complete_actions = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
    return def;
}

[[nodiscard]] inline std::shared_ptr<const NativeModelProvider> WrapProvider(
    std::string capability_id,
    WorldModelDefinition model_def
) {
    auto prov = std::make_shared<NativeModelProvider>();
    prov->resource = {"worldloom.builtin", "model", capability_id};
    prov->descriptor.contract = model_def.contract;
    auto shared_def = std::make_shared<WorldModelDefinition>(std::move(model_def));
    prov->instantiate = [shared_def](const core::Value&, const std::vector<NativeFieldBinding>&,
                                     WorldModelDefinition& out_def, std::string*) -> core::ErrorCode {
        out_def = *shared_def;
        return core::ErrorCode::SUCCESS;
    };
    return prov;
}

} // namespace worldloom::package::package_model
