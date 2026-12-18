#include "authoring_trial.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/kernel/world_persistence.hpp>

#include <algorithm>
#include <array>
#include <fstream>

namespace worldloom::apps::authoring {
namespace {

using namespace core;
using namespace kernel;
using package::AuthoringWorkbenchService;

std::string ManifestPath(const std::filesystem::path& dir) {
    return (dir / "hosted_worlds" / "manifest.json").string();
}

Value* Entry(Value& manifest, std::string_view key) {
    auto* object = std::get_if<Value::Object>(&manifest.data);
    if (!object) return nullptr;
    for (auto& [name, value] : *object) {
        if (name != "worlds") continue;
        auto* worlds = std::get_if<Value::Array>(&value.data);
        if (!worlds) return nullptr;
        for (auto& world : *worlds) {
            std::string id;
            if (common_detail::ReadString(world, "world_key", id) && id == key) return &world;
        }
    }
    return nullptr;
}

bool ClearIntent(const std::filesystem::path& dir, Value& manifest) {
    auto& entries = std::get<Value::Object>(manifest.data);
    std::erase_if(entries, [](const auto& row) { return row.first == "pending_adoption"; });
    return op_detail::WriteJsonFileAtomically(ManifestPath(dir), manifest);
}

} // namespace

bool ReadAdoptionTarget(const std::filesystem::path& dir, const HostedWorldSession& world,
                        Value& manifest, bool& found) {
    found = false;
    const auto path = ManifestPath(dir);
    std::error_code ec;
    if (!std::filesystem::exists(dir / "hosted_worlds" / "manifest.json", ec)) return !ec;
    if (!op_detail::ReadJsonFile(path, manifest) || Member(manifest, "pending_adoption") ||
        !Member(manifest, "worlds") || !std::holds_alternative<Value::Array>(Member(manifest, "worlds")->data)) return false;
    const auto* row = Entry(manifest, world.world_key);
    if (!row) return true;
    u64 id{}, branch{};
    found = sub_detail::ReadU64Json(*row, "numeric_world_id", id) && id == world.numeric_world_id &&
            sub_detail::ReadU64Json(*row, "numeric_branch_id", branch) && branch == world.numeric_branch_id;
    return found;
}

bool PrepareAdoption(const std::filesystem::path& dir, Value& manifest, const HostedWorldSession& scene,
                     const CommonSnapshotRef& head, const WorldCheckpoint& checkpoint,const Value& closed, std::string& error) {
    std::vector<u8> bytes;
    if (WorldCheckpointCodec::Encode(checkpoint, &bytes, &error) != ErrorCode::SUCCESS) return false;
    Value::Object pending{{"world_key", Value(scene.world_key)}, {"draft", head.ToValue()},
                          {"checkpoint", Value(Sha256::HashPrefixedHex(bytes))},{"closed",closed}};
    pending.emplace_back("next_action_req_seq",sub_detail::DecU64(scene.next_action_req_seq));
    Value::Array events;
    events.reserve(scene.event_audits.size());
    for (const auto& [_,event]:scene.event_audits) events.push_back(event.Describe(true));
    pending.emplace_back("causal_history",Value(std::move(events)));
    if (scene.adopted_release) pending.emplace_back("adopted_release",scene.adopted_release->ToValue());
    if (std::holds_alternative<Value::Object>(scene.authored_opening.data))
        pending.emplace_back("authored_opening",scene.authored_opening);
    if (scene.runtime) {
        Value::Array rules;
        for (const auto& rule : scene.rules) rules.push_back(rule.ToValue());
        pending.emplace_back("rules", Value(std::move(rules)));
        pending.emplace_back("action_terms",scene.SaveActionTerms());
        Value::Array fields,labels,categories,relations;
        for (const auto& [_,type]:scene.relation_types) relations.push_back(type.ToValue());
        pending.emplace_back("relation_types",Value(std::move(relations)));
        for (const auto& [_,f]:scene.field_defs) fields.push_back(f.ToValue());
        for (const auto& [id,label]:scene.entity_labels) labels.push_back(label.ToValue(id.value));
        for (const auto& [_,category]:scene.categories) categories.push_back(category.ToValue());
        pending.emplace_back("field_defs",Value(std::move(fields)));
        pending.emplace_back("entity_labels",Value(std::move(labels)));
        pending.emplace_back("categories",Value(std::move(categories)));
        pending.emplace_back("title",Value(scene.title));
        pending.emplace_back("summary",Value(scene.summary));
        pending.emplace_back("gameplay",scene.gameplay ? scene.gameplay->source : Value{});
        pending.emplace_back("views",Value(scene.views));
        pending.emplace_back("application",scene.application);
        if (scene.native_extensions) scene.native_extensions->Write(pending);
        else {
            pending.emplace_back("native_extensions",Value{});
            pending.emplace_back("native_lock",Value{});
        }
        if (scene.rule_bridge && scene.rule_bridge->semantics) scene.rule_bridge->SaveSemantics(pending);
        else {
            pending.emplace_back("semantics",Value{});
            pending.emplace_back("semantics_lock",Value{});
        }
        Value::Object seats;
        blueprint_play::Save(scene,seats);
        for (auto& [name,entry]:seats)
            if (name=="play_seats") pending.emplace_back(name,std::move(entry));
    }
    std::get<Value::Object>(manifest.data).emplace_back("pending_adoption", Value(std::move(pending)));
    return op_detail::WriteJsonFileAtomically(ManifestPath(dir), manifest);
}

bool FinishAdoption(const std::filesystem::path& dir, Value& manifest, AuthoringWorkbenchService& workbench) {
    const auto* pending = Member(manifest, "pending_adoption");
    std::string key;
    CommonSnapshotRef head;
    if (!pending || !common_detail::ReadString(*pending, "world_key", key) ||
        !common_detail::ReadStruct(*pending, "draft", head)) return false;
    auto* row = Entry(manifest, key);
    u64 id{}, branch{}, revision{};
    if (!row || !sub_detail::ReadU64Json(*row, "numeric_world_id", id) ||
        !sub_detail::ReadU64Json(*row, "numeric_branch_id", branch) ||
        head.resource.id != "instance-edits-" + std::to_string(id) + "-" + std::to_string(branch) ||
        !ParseRevisionU64(head.revision, revision)) return false;
    auto& entries=std::get<Value::Object>(row->data);
    for (const auto* field:{"rules","action_terms","field_defs","entity_labels","categories","title","summary",
                            "next_action_req_seq","causal_history","relation_types",
                            "gameplay","views","application","native_extensions","native_lock","play_seats","semantics","semantics_lock","authored_opening","adopted_release"}) {
        const auto* value=Member(*pending,field);
        if (!value) continue;
        const auto name=std::string_view(field);
        const bool clear=(name=="gameplay" || name=="application" || name=="native_extensions" || name=="native_lock" || name=="semantics" || name=="semantics_lock") &&
            std::holds_alternative<std::monostate>(value->data);
        if (name=="gameplay" || name=="application" || name=="semantics" || name=="authored_opening" || name=="adopted_release") {
            if (!clear && !std::holds_alternative<Value::Object>(value->data)) return false;
        } else if (name=="next_action_req_seq") {
            u64 number{};
            if (!sub_detail::ReadU64Json(*pending,field,number)) return false;
        } else if (name=="title" || name=="summary") {
            if (!std::holds_alternative<std::string>(value->data)) return false;
        } else if (!clear && !std::holds_alternative<Value::Array>(value->data)) return false;
        std::erase_if(entries,[&](const auto& item){return item.first==name;});
        if (!clear) entries.emplace_back(field,*value);
    }
    const auto stored = workbench.GetStoredDraft(head.resource);
    if (!stored) return false;
    if (stored->draft == head) {
        CommonSnapshotRef closed;
        const auto* final=Member(*pending,"closed");
        bool active{};
        if (final && (!common_detail::ReadBool(*final,"active",active) || active)) return false;
        if (!workbench.StoreInstanceEdits(head,final?*final:Value(Value::Object{{"active",Value(false)}}),closed)) return false;
    } else if (stored->draft.revision != FormatRevisionU64(revision + 1)) return false;
    return workbench.SaveToDirectory(dir.string()) && ClearIntent(dir, manifest);
}

bool RecoverAdoption(const std::filesystem::path& dir, Value& manifest, const std::filesystem::path& checkpoint,
                      AuthoringWorkbenchService& workbench) {
    const auto* pending = Member(manifest, "pending_adoption");
    std::string digest;
    if (!pending || !common_detail::ReadString(*pending, "checkpoint", digest)) return false;
    std::ifstream input(checkpoint, std::ios::binary);
    if (!input) return false;
    Sha256 hash;
    std::array<u8, 16384> buffer;
    while (input.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || input.gcount() > 0)
        hash.Update(std::span(buffer).first(static_cast<std::size_t>(input.gcount())));
    if (!input.eof() || input.bad()) return false;
    // A process may exit on either side of the atomic WLC1 replacement.
    // Only the published image consumes the exact draft that produced it.
    if (Sha256::ToPrefixedHex(hash.Finalize()) != digest) return ClearIntent(dir, manifest);
    return FinishAdoption(dir, manifest, workbench);
}

} // namespace worldloom::apps::authoring
