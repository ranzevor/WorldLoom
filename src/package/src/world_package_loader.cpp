#include <set>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/model_frame.hpp>
#include <worldloom/core/directory_entries.hpp>
#include <worldloom/core/json_schema.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <fstream>
#include <sstream>

namespace worldloom::package {

namespace {

[[nodiscard]] core::JsonLimits PkgJsonLimits() noexcept {
    core::JsonLimits lim;
    lim.max_depth = 64;
    lim.max_nodes = 1'000'000u;
    lim.max_bytes = 16u * 1024u * 1024u;
    lim.max_string_bytes = 8u * 1024u * 1024u;
    lim.max_container_items = 200'000u;
    return lim;
}

[[nodiscard]] bool ReadFileBytes(const std::filesystem::path& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

[[nodiscard]] bool ReadJsonFromFile(const std::filesystem::path& path, core::Value& out, std::string* err) {
    std::string bytes;
    if (!ReadFileBytes(path, bytes)) {
        if (err) *err = "Failed to read file: " + path.string();
        return false;
    }
    if (core::ParseJson(bytes, out, nullptr, PkgJsonLimits()) != core::JsonError::NONE) {
        if (err) *err = "Invalid JSON in file: " + path.string();
        return false;
    }
    return true;
}

[[nodiscard]] std::string ReadStrField(const core::Value& obj, std::string_view key, std::string def = {}) {
    const auto* m = core::Member(obj, key);
    if (m && std::holds_alternative<std::string>(m->data)) return std::get<std::string>(m->data);
    return def;
}

template<typename Integer>
[[nodiscard]] bool ReadInteger(const core::Value* value, Integer& result) {
    if (!value) return false;
    if (const auto* text = std::get_if<std::string>(&value->data)) return core::ParseJsonInteger(*text, result);
    const auto* decimal = std::get_if<core::Decimal>(&value->data);
    return decimal && core::ParseJsonInteger(decimal->text, result);
}

[[nodiscard]] std::uint64_t ReadU64Field(const core::Value& obj, std::string_view key, std::uint64_t def = 0) {
    std::uint64_t value;
    return ReadInteger(core::Member(obj, key), value) ? value : def;
}

[[nodiscard]] std::uint32_t HashPackageId32(std::string_view id) noexcept {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : id) { h ^= c; h *= 16777619u; }
    return h == 0 ? 1u : h;
}

class WorldSnapshotEntityStateProvider final : public IEntityStateSnapshotProvider {
    std::array<core::u32,3> axes_{};
public:
    explicit WorldSnapshotEntityStateProvider(const kernel::WorldSnapshot* snap,std::array<core::u32,3> axes,bool observe=false) noexcept
        :axes_(axes),snap_(snap),observe_(observe) {}

    std::span<const kernel::PersistentIdentity> Reads() const noexcept {return {visited_.data(),count_};}
    bool More() const noexcept {return clipped_;}

    bool GetPosition(kernel::PersistentIdentity entity, ComponentTransformPOD& out_pos) const noexcept override {
        if (!axes_[0] || !axes_[1] || !snap_ || !snap_->HasEntity(entity)) return false;
        auto rd = [&](core::u32 fid) -> double {
            const auto v = snap_->ReadField(entity, fid);
            if (!v) return 0.0;
            if (const auto* d = std::get_if<core::f64>(&v->StorageValue())) return *d;
            if (const auto* i = std::get_if<core::i64>(&v->StorageValue())) return static_cast<double>(*i);
            return 0.0;
        };
        if (!snap_->ReadField(entity,axes_[0]) || !snap_->ReadField(entity,axes_[1]))
            return false;
        if (observe_ && (!count_ || visited_[count_-1]!=entity)) {
            if (count_<visited_.size()) visited_[count_++]=entity;
            else clipped_=true;
        }
        out_pos.x = rd(axes_[0]);
        out_pos.y = rd(axes_[1]);
        out_pos.z = rd(axes_[2]);
        return true;
    }

    size_t QueryEntitiesInRadius(double center_x, double center_y, double radius,
                                 std::span<core::u64> out_entity_ids) const noexcept override {
        if (!snap_ || radius < 0.0) return 0;
        const double r2 = radius * radius;
        size_t count = 0;
        for (const auto& [eid, _] : snap_->entities) {
            if (count >= out_entity_ids.size()) break;
            ComponentTransformPOD pos{};
            if (!GetPosition(eid, pos)) continue;
            const double dx = pos.x - center_x;
            const double dy = pos.y - center_y;
            if (dx * dx + dy * dy <= r2) {
                out_entity_ids[count++] = eid.value;
            }
        }
        return count;
    }

private:
    const kernel::WorldSnapshot* snap_{nullptr};
    bool observe_{};
    mutable std::array<kernel::PersistentIdentity,512> visited_{};
    mutable std::size_t count_{};
    mutable bool clipped_{};
};

[[nodiscard]] std::shared_ptr<NativeModelProvider> MakeWasmModelProvider(
    kernel::ResourceRef resource,
    NativeModelDescriptor desc,
    std::shared_ptr<WasmBytecodeModule> mod,
    std::string export_symbol,
    WasmFuncType signature,
    std::shared_ptr<const ModelFrame> frame,
    std::uint64_t fuel_budget, std::array<core::u32,3> axes
) {
    auto prov = std::make_shared<NativeModelProvider>();
    prov->resource = std::move(resource);
    prov->descriptor = std::move(desc);
    auto contract = prov->descriptor.contract;
    prov->instantiate = [contract, frame, mod = std::move(mod), sym = std::move(export_symbol), signature = std::move(signature), fuel_budget, axes](
                            const core::Value&, const std::vector<NativeFieldBinding>&,
                            WorldModelDefinition& out_def, std::string*) -> core::ErrorCode {
        out_def.contract = contract;
        out_def.bind = [contract, frame, mod, sym, signature, fuel_budget, axes](kernel::WorldRuntime& rt, std::string*) -> core::ErrorCode {
            for (const auto& [rid, src] : contract.rule_sources) {
                kernel::RuleDefinition rd;
                rd.source = src;
                rd.evaluator = [mod, frame, sym, signature, fuel_budget, axes](const kernel::ActionSnapshot& snap) -> kernel::ActionEvaluation {
                    kernel::ActionEvaluation ev;
                    WasmSandboxInstance sb(1u, 1u, 4u, fuel_budget);
                    driver::WorldPatchBatch patches;
                    WorldSnapshotEntityStateProvider state_prov(&snap,axes,snap.observations!=nullptr);
                    WasmFFIBindingManager ffi(sb, patches, &state_prov);
                    WasmSandboxHost vm;
                    vm.BindWorldLoomHostImports(&ffi);
                    if (vm.Instantiate(*mod, sb) != core::ErrorCode::SUCCESS) {
                        ev.state = kernel::ActionState::REJECTED;
                        ev.reason = "Wasm L3 model instantiation failed";
                        return ev;
                    }
                    Value arguments;
                    std::vector<kernel::PropertyValue> observed;
                    std::vector<WasmValue> args;
                    if (!ModelFrame::Parameters(snap.request,arguments) ||
                        !frame->WasmInputs(signature,snap,snap.request.actor,snap.request.target,arguments,
                                           snap.time,args,ev.reason,&observed)) {
                        ev.state=kernel::ActionState::REJECTED;
                        if (ev.reason.empty()) ev.reason="Wasm input mismatch";
                        return ev;
                    }
                    std::vector<WasmValue> out;
                    if (vm.CallExport(sym, args, out) != core::ErrorCode::SUCCESS) {
                        ev.state = kernel::ActionState::REJECTED;
                        ev.reason = "Wasm L3 model execution trapped or exhausted fuel";
                        return ev;
                    }
                    for (const auto& p : patches.Patches()) {
                        if (!frame->Allows(snap,p.entity,p.field_id)) {
                            kernel::ActionEvaluation denied;
                            denied.state=kernel::ActionState::REJECTED;
                            denied.reason="Wasm mutation outside the declared write set";
                            return denied;
                        }
                        const auto mop = (p.op == driver::WorldPatchOp::ADD) ? kernel::MutationOp::ADD : kernel::MutationOp::SET;
                        kernel::PropertyValue pval = p.value;
                        if (pval.Kind() == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
                            if (const auto cur = snap.ReadField(p.entity, p.field_id);
                                cur && cur->Kind() == kernel::PropertyValueKind::SIGNED_INTEGER) {
                                pval = kernel::PropertyValue(static_cast<core::i64>(std::get<core::u64>(pval.StorageValue())));
                            }
                        }
                        ev.mutations.push_back({p.entity, p.field_id, mop, std::move(pval)});
                    }
                    if (!frame->outputs.empty() && !patches.RelationEffects().empty()) {
                        kernel::ActionEvaluation denied;
                        denied.state=kernel::ActionState::REJECTED;
                        denied.reason="Wasm binding did not declare relation effects";
                        return denied;
                    }
                    for (const auto& re : patches.RelationEffects()) {
                        ev.relation_effects.push_back(re);
                    }
                    frame->Observe(snap,observed,ev,arguments,state_prov.Reads(),state_prov.More(),axes);
                    ev.state = kernel::ActionState::COMPLETED;
                    return ev;
                };
                if (const auto rc = rt.RegisterRuleSet(rid, rd); rc != core::ErrorCode::SUCCESS) return rc;
            }
            return core::ErrorCode::SUCCESS;
        };
        out_def.validate_checkpoint = [](const kernel::WorldCheckpoint&, std::string*) { return core::ErrorCode::SUCCESS; };
        out_def.query = [mod, frame, sym, signature, fuel_budget, axes, contract](const kernel::WorldSnapshot& snap, kernel::PersistentIdentity eid,
                                                          std::string_view, WorldModelQueryResult* out, std::string* error) {
            out->source = contract.key.id;
            if (signature.results.size() != 1 || (signature.results[0] != WasmValType::I32 && signature.results[0] != WasmValType::I64)) {
                out->knowledge = WorldModelKnowledge::UNSUPPORTED;
                out->reason = "Wasm export does not return an integer query result";
                return core::ErrorCode::SUCCESS;
            }
            WasmSandboxInstance sb(1u, 1u, 4u, fuel_budget);
            driver::WorldPatchBatch patches;
            WorldSnapshotEntityStateProvider state_prov(&snap,axes);
            WasmFFIBindingManager ffi(sb, patches, &state_prov);
            WasmSandboxHost vm;
            vm.BindWorldLoomHostImports(&ffi);
            const auto init = vm.Instantiate(*mod, sb, kMaxWasmPagesAllowed, error);
            if (init != core::ErrorCode::SUCCESS) return init;
            std::vector<WasmValue> args;
            if (!frame->WasmInputs(signature,snap,eid,{},Value(Value::Object{}),
                static_cast<std::int64_t>(snap.revision),args,out->reason)) {
                out->knowledge=WorldModelKnowledge::UNKNOWN;
                return core::ErrorCode::SUCCESS;
            }
            std::vector<WasmValue> values;
            const auto rc = vm.CallExport(sym, args, values, error);
            if (rc != core::ErrorCode::SUCCESS) return rc;
            if (values.size() != 1 || values.front().type != signature.results[0]) return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            const auto& value = values.front();
            out->value = kernel::PropertyValue(value.type == WasmValType::I64 ? value.AsI64() : static_cast<std::int64_t>(value.AsI32()));
            out->knowledge = WorldModelKnowledge::KNOWN;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.next_boundary = [](const kernel::WorldRuntime&, kernel::WorldTime,
                                             std::optional<kernel::WorldTime>* out, std::string*) {
            if (out) *out = std::nullopt;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.process_due = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
        out_def.evolution.complete_actions = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
        return core::ErrorCode::SUCCESS;
    };
    return prov;
}

[[nodiscard]] std::shared_ptr<NativeModelProvider> MakeWorkerModelProvider(
    kernel::ResourceRef resource,
    NativeModelDescriptor desc,
    std::shared_ptr<ProcessWorkerSandboxHost> worker,
    std::shared_ptr<const ModelFrame> frame,
    std::string export_symbol
) {
    auto prov = std::make_shared<NativeModelProvider>();
    prov->resource = std::move(resource);
    prov->descriptor = std::move(desc);
    auto contract = prov->descriptor.contract;
    auto mtx = std::make_shared<std::mutex>();
    prov->instantiate = [contract, frame, worker = std::move(worker), sym = std::move(export_symbol), mtx](
                            const core::Value&, const std::vector<NativeFieldBinding>&,
                            WorldModelDefinition& out_def, std::string*) -> core::ErrorCode {
        out_def.contract = contract;
        out_def.bind = [contract, frame, worker, sym, mtx](kernel::WorldRuntime& rt, std::string*) -> core::ErrorCode {
            for (const auto& [rid, src] : contract.rule_sources) {
                kernel::RuleDefinition rd;
                rd.source = src;
                rd.evaluator = [worker, frame, sym, mtx](const kernel::ActionSnapshot& snap) -> kernel::ActionEvaluation {
                    kernel::ActionEvaluation ev;
                    core::Value arguments;
                    std::vector<kernel::PropertyValue> values;
                    if (!ModelFrame::Parameters(snap.request,arguments) ||
                        !frame->ReadInputs(snap,snap.request.actor,snap.request.target,arguments,values,ev.reason)) {
                        ev.state=kernel::ActionState::REJECTED;
                        if (ev.reason.empty()) ev.reason="Invalid worker inputs";
                        return ev;
                    }
                    core::Value req(core::Value::Object{
                        {"op", core::Value{"eval"}},
                        {"inputs",frame->Named(values)},
                        {"parameters",arguments},
                        {"target_id",core::Value(std::to_string(snap.request.target.value))},
                        {"symbol", core::Value{sym}},
                        {"time", core::Value{std::to_string(snap.time)}},
                        {"revision", core::Value{std::to_string(snap.revision)}},
                        {"actor_id", core::Value{std::to_string(snap.request.actor.value)}},
                    });
                    core::Value resp;
                    std::string werr;
                    bool ok = false;
                    {
                        std::lock_guard<std::mutex> lk(*mtx);
                        ok = worker->SendRequestWithTimeout(req, resp, 1500ULL, &werr);
                    }
                    if (!ok) {
                        ev.state = kernel::ActionState::REJECTED;
                        ev.reason = "L3 worker IPC failed: " + werr;
                        return ev;
                    }
                    auto reject = [](std::string reason) {
                        kernel::ActionEvaluation rejected;
                        rejected.state = kernel::ActionState::REJECTED;
                        rejected.reason = std::move(reason);
                        return rejected;
                    };
                    const auto* status = core::Member(resp, "ok");
                    if (status && *status != core::Value(true)) return reject("L3 worker rejected the action");
                    const auto* mutations = core::Member(resp, "mutations");
                    const auto* rows = mutations ? std::get_if<core::Value::Array>(&mutations->data) : nullptr;
                    if (!rows) return reject("L3 worker returned no action mutation batch");
                    for (const auto& row : *rows) {
                        std::uint64_t entity = snap.request.actor.value, field = 0;
                        const auto* entity_value = core::Member(row, "entity_id");
                        const auto* op = core::Member(row, "op");
                        const auto* value = core::Member(row, "value");
                        if ((entity_value && !ReadInteger(entity_value, entity)) || !entity ||
                            !ReadInteger(core::Member(row, "field_id"), field) || !field ||
                            field > (std::numeric_limits<core::u32>::max)() || !value ||
                            (op && *op != core::Value("set") && *op != core::Value("add"))) {
                            return reject("Invalid L3 worker mutation target or operation");
                        }
                        const kernel::PersistentIdentity target{entity};
                        const auto fid=static_cast<core::u32>(field);
                        const auto current=snap.ReadField(target,fid);
                        kernel::PropertyValue property;
                        if (!frame->Allows(snap,target,fid) || !current ||
                            !native_definition_detail::NativeValue(*value,current->Kind(),property))
                            return reject("L3 mutation outside the declared write set or field domain");
                        const auto operation = op && *op == core::Value("add") ? kernel::MutationOp::ADD : kernel::MutationOp::SET;
                        ev.mutations.push_back({{entity}, static_cast<core::u32>(field), operation, std::move(property)});
                    }
                    frame->Observe(snap,values,ev,arguments);
                    ev.state = kernel::ActionState::COMPLETED;
                    return ev;
                };
                if (const auto rc = rt.RegisterRuleSet(rid, rd); rc != core::ErrorCode::SUCCESS) return rc;
            }
            return core::ErrorCode::SUCCESS;
        };
        out_def.validate_checkpoint = [](const kernel::WorldCheckpoint&, std::string*) { return core::ErrorCode::SUCCESS; };
        out_def.query = [worker, frame, sym, mtx, contract](const kernel::WorldSnapshot& snap, kernel::PersistentIdentity eid,
                                                     std::string_view, WorldModelQueryResult* out, std::string* error) {
            std::vector<kernel::PropertyValue> inputs;
            if (!frame->ReadInputs(snap,eid,{},Value(Value::Object{}),inputs,out->reason)) {
                out->source=contract.key.id;
                out->knowledge=WorldModelKnowledge::UNKNOWN;
                return core::ErrorCode::SUCCESS;
            }
            core::Value req(core::Value::Object{
                {"inputs",frame->Named(inputs)},
                {"op", core::Value{"query"}}, {"symbol", core::Value{sym}},
                {"x", core::Value{std::to_string(snap.revision)}},
                {"revision", core::Value{std::to_string(snap.revision)}},
                {"entity_id", core::Value{std::to_string(eid.value)}},
            });
            core::Value resp;
            {
                std::lock_guard<std::mutex> lk(*mtx);
                if (!worker->SendRequestWithTimeout(req, resp, 1000ULL, error)) return core::ErrorCode::ERR_DRIVER_INVALID_CONTEXT;
            }
            const auto* status = core::Member(resp, "ok");
            const auto* value = core::Member(resp, "value");
            if (!value) value = core::Member(resp, "result");
            std::int64_t val;
            if ((status && *status != core::Value(true)) || !ReadInteger(value, val)) {
                if (error) *error = "L3 worker did not return a signed integer query result";
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            out->value = kernel::PropertyValue(static_cast<core::i64>(val));
            out->knowledge = WorldModelKnowledge::KNOWN;
            out->source = contract.key.id;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.next_boundary = [](const kernel::WorldRuntime&, kernel::WorldTime,
                                             std::optional<kernel::WorldTime>* out, std::string*) {
            if (out) *out = std::nullopt;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.process_due = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
        out_def.evolution.complete_actions = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
        return core::ErrorCode::SUCCESS;
    };
    return prov;
}

[[nodiscard]] NativeModelDescriptor ExternalDescriptor(const PackageExternalModelSpec& spec, std::uint64_t fingerprint,
                                                        const std::string& time_unit) {
    NativeModelDescriptor desc;
    desc.contract.key = {spec.model_id, 1};
    desc.contract.implementation_fingerprint = fingerprint;
    desc.contract.extension_level = WorldExtensionLevel::MODEL;
    desc.contract.profile = kernel::WorldRuntimeProfile::RELATIONS;
    desc.contract.time_unit = time_unit;
    desc.contract.checkpoint_schema = "worldloom.checkpoint/1";
    desc.contract.random_policy = "deterministic";
    desc.contract.presentation_policy = "manifest_driven_v1";
    desc.contract.queries={{"eval","Evaluate the bound package capability for a subject and revision",
                            "units",kernel::PropertyValueKind::SIGNED_INTEGER}};
    desc.capabilities.push_back({{{"worldloom.ext","capability",spec.capability_id},{},{}},0,"eval"});
    return desc;
}

} // namespace

bool WorldPackageLoader::ParseSemVer(std::string_view text, SemVerVersionPOD& out) noexcept {
    if (text.empty()) return false;
    const auto dot1 = text.find('.');
    if (dot1 == std::string_view::npos) return false;
    const auto dot2 = text.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos) return false;
    std::uint32_t maj = 0, min = 0, pat = 0;
    const auto r1 = std::from_chars(text.data(), text.data() + dot1, maj);
    const auto r2 = std::from_chars(text.data() + dot1 + 1, text.data() + dot2, min);
    const auto r3 = std::from_chars(text.data() + dot2 + 1, text.data() + text.size(), pat);
    if (r1.ec != std::errc{} || r1.ptr != text.data() + dot1 ||
        r2.ec != std::errc{} || r2.ptr != text.data() + dot2 ||
        r3.ec != std::errc{} || r3.ptr != text.data() + text.size()) {
        return false;
    }
    out = {maj, min, pat};
    return true;
}

bool WorldPackageLoader::ParseConstraint(std::string_view text, ConstraintOp& out_op, SemVerVersionPOD& out_ver) noexcept {
    if (text.empty()) return false;
    if (text.starts_with(">=")) {
        out_op = ConstraintOp::OP_GTE;
        return ParseSemVer(text.substr(2), out_ver);
    }
    if (text[0] == '^') {
        out_op = ConstraintOp::OP_CARET;
        return ParseSemVer(text.substr(1), out_ver);
    }
    if (text[0] == '~') {
        out_op = ConstraintOp::OP_TILDE;
        return ParseSemVer(text.substr(1), out_ver);
    }
    if (text[0] == '=') {
        out_op = ConstraintOp::OP_EXACT;
        return ParseSemVer(text.substr(1), out_ver);
    }
    out_op = ConstraintOp::OP_EXACT;
    return ParseSemVer(text, out_ver);
}

core::ErrorCode WorldPackageLoader::VerifyPackageLock(
    const std::filesystem::path& package_dir,
    const core::Value& lock_json,
    std::vector<PackageLockFileEntry>* out_entries,
    std::string* out_error
) {
    const auto* files_val = core::Member(lock_json, "files");
    if (!files_val || !std::holds_alternative<core::Value::Array>(files_val->data)) {
        if (out_error) *out_error = "package.lock.json missing 'files' array";
        return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
    }
    const auto& files_arr = std::get<core::Value::Array>(files_val->data);
    if (files_arr.empty()) {
        if (out_error) *out_error = "package.lock.json 'files' array is empty";
        return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
    }
    std::vector<PackageLockFileEntry> entries;
    std::set<std::string> paths;
    for (const auto& item : files_arr) {
        PackageLockFileEntry e;
        e.relative_path = ReadStrField(item, "path");
        if (!ReadInteger(core::Member(item, "bytes"), e.byte_length)) {
            if (out_error) *out_error = "Invalid byte length for locked file: " + e.relative_path;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
        e.sha256_hex = ReadStrField(item, "sha256");
        if (e.relative_path.empty() || !LayeredVFSManager::ValidatePathSecurity(e.relative_path)) {
            if (out_error) *out_error = "Unsafe or empty relative path in package.lock.json: " + e.relative_path;
            return core::ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT;
        }
        std::string raw;
        if (!ReadFileBytes(package_dir / e.relative_path, raw)) {
            if (out_error) *out_error = "Locked file missing on disk: " + e.relative_path;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
        if (static_cast<std::uint64_t>(raw.size()) != e.byte_length) {
            if (out_error) *out_error = "Byte length mismatch for " + e.relative_path;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
        const std::string actual_prefixed = core::Sha256::HashPrefixedHex(raw);
        const std::string expected_prefixed = e.sha256_hex.starts_with("sha256:") ? e.sha256_hex : ("sha256:" + e.sha256_hex);
        if (actual_prefixed != expected_prefixed) {
            if (out_error) *out_error = "SHA-256 mismatch for " + e.relative_path;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
        if (!paths.insert(e.relative_path).second) {
            if (out_error) *out_error = "Duplicate package lock path: " + e.relative_path;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
        e.verified_bytes = std::move(raw);
        entries.push_back(std::move(e));
    }
    if (out_entries) *out_entries = std::move(entries);
    return core::ErrorCode::SUCCESS;
}

core::ErrorCode WorldPackageLoader::LoadPackageDirectory(
    const std::filesystem::path& package_dir,
    LoadedWorldPackage* out_pkg,
    std::string* out_error
) {
    core::Value manifest, lock_doc;
    if (!ReadJsonFromFile(package_dir / "package.manifest.json", manifest, out_error)) {
        return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
    if (!ReadJsonFromFile(package_dir / "package.lock.json", lock_doc, out_error)) {
        return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
    }

    LoadedWorldPackage pkg;
    pkg.root_dir = package_dir;
    pkg.schema = ReadStrField(manifest, "schema");
    if (pkg.schema != "worldloom.package-bundle/1") {
        if (out_error) *out_error = "Unsupported package manifest schema: " + pkg.schema;
        return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_VERSION;
    }
    pkg.package_id = ReadStrField(manifest, "package_id");
    pkg.display_name = ReadStrField(manifest, "display_name", pkg.package_id);
    pkg.version_text = ReadStrField(manifest, "version", "1.0.0");
    if (pkg.package_id.empty() || !ParseSemVer(pkg.version_text, pkg.version)) {
        if (out_error) *out_error = "Invalid package_id or SemVer in package.manifest.json";
        return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
    }
    pkg.overlay_priority = static_cast<std::uint16_t>(ReadU64Field(manifest, "overlay_priority", 100));

    // Mandatory full-file SHA-256 + byte-length verification against package.lock.json
    const auto lock_rc = VerifyPackageLock(package_dir, lock_doc, &pkg.lock_entries, out_error);
    if (lock_rc != core::ErrorCode::SUCCESS) return lock_rc;
    const auto locked = [&](std::string_view path) -> const PackageLockFileEntry* {
        const auto it = std::find_if(pkg.lock_entries.begin(), pkg.lock_entries.end(), [&](const auto& entry) { return entry.relative_path == path; });
        return it == pkg.lock_entries.end() ? nullptr : &*it;
    };
    const auto* manifest_file = locked("package.manifest.json");
    const auto* definition_file = locked("definition_catalog.json");
    core::Value locked_manifest;
    if (!manifest_file || !definition_file || core::ParseJson(manifest_file->verified_bytes, locked_manifest, nullptr, PkgJsonLimits()) != core::JsonError::NONE ||
        locked_manifest != manifest) {
        if (out_error) *out_error = "Manifest and definition catalog must match their locked inputs";
        return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
    }
    pkg.lock_verified = true;

    // Parse dependencies
    if (const auto* dm = core::Member(manifest, "dependencies")) {
        const auto* da = std::get_if<core::Value::Array>(&dm->data);
        if (!da || da->size() > std::size(ModManifestNodePOD{}.dependencies)) {
            if (out_error) *out_error = "Invalid dependency list for " + pkg.package_id;
            return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
        }
        std::set<std::string> declared;
        for (const auto& el : *da) {
            PackageDependencySpec dep;
            dep.package_id = ReadStrField(el, "package_id");
            dep.version_constraint = ReadStrField(el, "version", "^1.0.0");
            if (dep.package_id.empty() || !declared.insert(dep.package_id).second || !ParseConstraint(dep.version_constraint, dep.op, dep.version)) {
                if (out_error) *out_error = "Invalid required package dependency";
                return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
            }
            pkg.dependencies.push_back(std::move(dep));
        }
    }
    if (const auto* pins = core::Member(lock_doc, "dependencies")) {
        const auto* rows = std::get_if<core::Value::Array>(&pins->data);
        if (!rows || rows->size() != pkg.dependencies.size()) return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        for (const auto& row : *rows) {
            const auto name = ReadStrField(row, "package_id");
            const auto id = ReadStrField(row, "content_id");
            auto dep = std::find_if(pkg.dependencies.begin(), pkg.dependencies.end(), [&](const auto& d) { return d.package_id == name; });
            if (dep == pkg.dependencies.end() || !dep->content_digest.empty() || id.empty()) return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
            dep->content_digest = id;
        }
    }
    // Parse capability_bindings & driver_capabilities
    if (const auto* cm = core::Member(manifest, "capability_bindings")) {
        if (const auto* ca = std::get_if<core::Value::Array>(&cm->data)) {
            for (const auto& el : *ca) if (const auto* s = std::get_if<std::string>(&el.data)) pkg.capability_bindings.push_back(*s);
        }
    }
    if (const auto* dcm = core::Member(manifest, "driver_capabilities")) {
        if (const auto* dca = std::get_if<core::Value::Array>(&dcm->data)) {
            for (const auto& el : *dca) if (const auto* s = std::get_if<std::string>(&el.data)) pkg.driver_capabilities.push_back(*s);
        }
    }
    // Optional L3 external models
    if (const auto* em = core::Member(manifest, "external_models")) {
        const auto* ea = std::get_if<core::Value::Array>(&em->data);
        if (!ea) {
            if (out_error) *out_error = "external_models must be an array";
            return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        }
        std::set<std::uint64_t> external_rules;
        std::set<std::string> capabilities,models;
        for (const auto& el : *ea) {
            PackageExternalModelSpec spec;
            spec.capability_id = ReadStrField(el, "capability_id");
            spec.model_id = ReadStrField(el, "model_id", spec.capability_id);
            spec.kind = ReadStrField(el, "kind", "wasm");
            spec.relative_path = ReadStrField(el, "path");
            spec.export_symbol = ReadStrField(el, "export_symbol", "worldloom_ext_query_i64");
            const auto* fuel = core::Member(el, "fuel_budget");
            if (spec.capability_id.empty() || spec.model_id.empty() || spec.relative_path.empty() || spec.export_symbol.empty() ||
                (spec.kind != "worker" && spec.kind != "wasm" && spec.kind != "native_shared") ||
                (fuel && !ReadInteger(fuel, spec.fuel_budget))) {
                if (out_error) *out_error = "Invalid external model declaration: " + spec.capability_id;
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            spec.platform=ReadStrField(el,"platform",spec.kind=="wasm"?"portable":"");
            if ((core::Member(el,"platform") && spec.platform.empty()) ||
                (spec.kind=="wasm" && (spec.platform!="portable" || !spec.fuel_budget)) ||
                (spec.kind!="wasm" && spec.platform=="portable") ||
                !capabilities.insert(spec.capability_id).second || !models.insert(spec.model_id).second) {
                if (out_error) *out_error="Invalid platform, fuel or duplicate external binding: "+spec.capability_id;
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            if (spec.kind=="wasm" || spec.kind=="worker") {
                spec.rule_id=(spec.kind=="wasm"?5000ULL:7000ULL)+HashPackageId32(spec.capability_id)%900ULL;
                if (const auto* id=core::Member(el,"rule_id");id &&
                    (!ReadInteger(id,spec.rule_id) || spec.rule_id<5000)) {
                    if (out_error) *out_error="An external rule must use an integer id of at least 5000";
                    return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                }
                if (!external_rules.insert(spec.rule_id).second) {
                    if (out_error) *out_error="Overlapping external rules. Assign a unique rule_id to "+spec.capability_id;
                    return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                }
                if (const auto* clock=core::Member(el,"schedule")) {
                    if (!ReadInteger(core::Member(*clock,"every"),spec.every) || !spec.every ||
                        (core::Member(*clock,"offset") && !ReadInteger(core::Member(*clock,"offset"),spec.offset)) ||
                        spec.offset>=spec.every) {
                        if (out_error) *out_error="A scheduled rule needs every > offset >= 0";
                        return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                    }
                }
            } else if (core::Member(el,"rule_id") || core::Member(el,"schedule")) {
                if (out_error) *out_error="A native query has no world mutation rule: "+spec.capability_id;
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            if (!LayeredVFSManager::ValidatePathSecurity(spec.relative_path)) {
                if (out_error) *out_error = "Unsafe external model path: " + spec.relative_path;
                return core::ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT;
            }
            if (!locked(spec.relative_path)) {
                if (out_error) *out_error = "External model is missing from package lock: " + spec.relative_path;
                return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
            }
            auto binding=std::make_shared<ModelFrame>();
            std::string error;
            if (!binding->Read(el,spec,error)) {
                if (out_error) *out_error=std::move(error);
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            if (const auto* action=core::Member(el,"action")) spec.action=*action;
            spec.frame=std::move(binding);
            pkg.external_models.push_back(std::move(spec));
        }
    }
    if (const auto* rb = core::Member(manifest, "renderer_binding")) pkg.renderer_binding_json = *rb;
    if (const auto* ps = core::Member(manifest,"instantiation_params_schema")) {
        if (!std::holds_alternative<Value::Object>(ps->data)) {
            if (out_error) *out_error="Package parameters must declare named properties";
            return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        }
        pkg.instantiation_params_schema=*ps;
    }
    if (const auto* ap = core::Member(manifest, "initial_adoption_policy")) pkg.initial_adoption_policy_json = *ap;
    if (const auto* cats = core::Member(pkg.initial_adoption_policy_json, "categories")) {
        const auto* list = std::get_if<core::Value::Array>(&cats->data);
        const auto mode = ReadStrField(pkg.initial_adoption_policy_json, "mode", "");
        if (!list || (mode != "AUTO_ADOPT" && mode != "MANUAL_CONFIRM") ||
            std::any_of(list->begin(), list->end(), [](const auto& v) {
                const auto* s = std::get_if<std::string>(&v.data);
                return !s || s->empty();
            })) {
            if (out_error) *out_error = "Invalid initial adoption categories or mode";
            return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
        }
    }
    pkg.manifest_json = std::move(manifest);

    // Load definition_catalog.json (required) & resolve content_catalog_path + capability_bindings from it
    if (core::ParseJson(definition_file->verified_bytes, pkg.definition_catalog_json, nullptr, PkgJsonLimits()) != core::JsonError::NONE) {
        return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
    if (const auto* dcb = core::Member(pkg.definition_catalog_json, "capability_bindings")) {
        if (const auto* dca = std::get_if<core::Value::Array>(&dcb->data)) {
            if (pkg.capability_bindings.empty()) {
                for (const auto& el : *dca) {
                    if (const auto* s = std::get_if<std::string>(&el.data)) pkg.capability_bindings.push_back(*s);
                }
            }
        }
    }
    std::string content_rel = ReadStrField(pkg.definition_catalog_json, "content_catalog_path", "content_catalog.json");
    if (content_rel.empty() || !LayeredVFSManager::ValidatePathSecurity(content_rel)) {
        if (out_error) *out_error = "Unsafe content_catalog_path in definition_catalog.json: " + content_rel;
        return core::ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT;
    }
    if (const auto* content = locked(content_rel)) {
        if (core::ParseJson(content->verified_bytes, pkg.content_catalog_json, nullptr, PkgJsonLimits()) != core::JsonError::NONE) {
            return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
        }
    } else {
        if (core::Member(pkg.definition_catalog_json, "content_catalog_path") || std::filesystem::exists(package_dir / content_rel)) {
            if (out_error) *out_error = "Content catalog is missing from package lock: " + content_rel;
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        }
    }

    pkg.extension=ReadStrField(pkg.definition_catalog_json,"extension","");
    std::string extension_error;
    if (!Extensions()->Resolve(pkg.manifest_json,pkg.native_extensions,extension_error)) {
        if (out_error) *out_error=pkg.package_id+" · "+extension_error;
        return core::ErrorCode::ERR_MOD_DEPENDENCY_MISSING;
    }
    if (!pkg.extension.empty()) {
        const auto* provider=pkg.native_extensions?pkg.native_extensions->Find<PackageExtension>("package",pkg.extension):nullptr;
        std::string reason;
        if (!provider || provider->id!=pkg.extension || !provider->load ||
            !provider->load(pkg,reason) || !pkg.content) {
            if (out_error) *out_error=reason.empty()?"Unavailable package extension: "+pkg.extension:reason;
            return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        }
    } else if (!pkg.driver_capabilities.empty()) {
        if (out_error) *out_error="Package drivers require a declared provider";
        return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    }
    std::string digest_src;
    for (const auto& le : pkg.lock_entries) digest_src += le.relative_path + ":" + le.sha256_hex + ";";
    for (const auto& dep : pkg.dependencies) if (!dep.content_digest.empty()) digest_src += dep.package_id + "=" + dep.content_digest + ";";
    if (pkg.native_extensions) {
        std::string contract;
        if (core::SerializeCanonicalJson(pkg.native_extensions->Lock(),contract)!=core::JsonError::NONE)
            return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        digest_src+="native:"+contract;
    }
    pkg.content_digest = core::Sha256::HashPrefixedHex(digest_src);

    return RegisterPackage(std::move(pkg), out_pkg, out_error);
}

core::ErrorCode WorldPackageLoader::RegisterPackage(LoadedWorldPackage pkg, LoadedWorldPackage* out, std::string* error) {
    std::lock_guard guard(mutex_);
    const auto id=pkg.package_id;
    if (const auto* known=FindPackage(id,pkg.content_digest)) {
        if (out) *out=*known;
        return core::ErrorCode::SUCCESS;
    }
    for (const auto* records:{&packages_,&archived_packages_}) {
        for (const auto& [_,known]:*records)
            if (known->package_id==id && known->version==pkg.version) {
                if (error) *error="Conflicting content for immutable package version: "+id;
                return core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
            }
    }
    auto record=std::make_shared<const LoadedWorldPackage>(std::move(pkg));
    if (out) *out=*record;
    const auto existing=packages_.find(id);
    if (existing!=packages_.end()) {
        const auto& old=existing->second;
        if (record->version<old->version) {
            archived_packages_.emplace(record->content_digest,record);
            return core::ErrorCode::SUCCESS;
        }
        archived_packages_.emplace(old->content_digest,old);
    }
    packages_.insert_or_assign(id,std::move(record));
    return core::ErrorCode::SUCCESS;
}

std::vector<std::string> WorldPackageLoader::DiscoveryIssues() const {
    std::lock_guard guard(mutex_);
    return discovery_issues_;
}

std::vector<std::string> WorldPackageLoader::Discover(const std::filesystem::path& root) {
    std::lock_guard guard(mutex_);
    discovery_issues_.clear();
    if (root.empty()) return {};
    std::error_code ec;
    std::vector<std::filesystem::path> directories;
    for (std::filesystem::directory_iterator it(root,ec),end; !ec && it!=end;it.increment(ec)) {
        std::error_code status;
        if (it->is_directory(status) && std::filesystem::is_regular_file(it->path()/"package.manifest.json",status))
            directories.push_back(it->path());
    }
    if (ec) {
        discovery_issues_.emplace_back("无法读取作品包目录");
        return discovery_issues_;
    }
    std::sort(directories.begin(),directories.end());
    std::unique_ptr<WorldPackageLoader> next;
    for (const auto& directory:directories) {
        const auto timestamp=std::filesystem::last_write_time(directory/"package.lock.json",ec);
        if (!ec && installed_.contains(directory) && installed_.at(directory)==timestamp) continue;
        if (!next) {
            next=std::make_unique<WorldPackageLoader>();
            next->UseExtensions(Extensions());
            next->packages_=packages_;
            next->archived_packages_=archived_packages_;
            next->installed_=installed_;
        }
        std::string issue;
        if (next->LoadPackageDirectory(directory,nullptr,&issue)!=core::ErrorCode::SUCCESS) {
            discovery_issues_.push_back(issue.empty()?"作品包无法装载":std::move(issue));
            continue;
        }
        next->installed_[directory]=timestamp;
    }
    if (next && next->installed_!=installed_) {
        std::string issue;
        if (next->ResolveDependenciesAndMountVfs(nullptr,&issue)!=core::ErrorCode::SUCCESS) {
            discovery_issues_.push_back(issue.empty()?"作品包依赖无法解析":std::move(issue));
        } else {
            packages_.swap(next->packages_);
            archived_packages_.swap(next->archived_packages_);
            installed_.swap(next->installed_);
            resolved_order_.swap(next->resolved_order_);
            vfs_=std::move(next->vfs_);
        }
    }
    return discovery_issues_;
}

core::ErrorCode WorldPackageLoader::ScanPackagesDirectory(
    const std::filesystem::path& packages_dir,
    std::string* out_error
) {
    std::error_code ec;
    if (!std::filesystem::exists(packages_dir, ec) || !std::filesystem::is_directory(packages_dir, ec)) {
        if (out_error) *out_error = "Packages directory does not exist: " + packages_dir.string();
        return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
    std::vector<std::filesystem::path> dirs;
    for (const auto& entry : std::filesystem::directory_iterator(packages_dir, ec)) {
        if (entry.is_directory(ec) && std::filesystem::exists(entry.path() / "package.manifest.json", ec)) {
            dirs.push_back(entry.path());
        }
    }
    std::sort(dirs.begin(), dirs.end());
    for (const auto& d : dirs) {
        const auto rc = LoadPackageDirectory(d, nullptr, out_error);
        if (rc != core::ErrorCode::SUCCESS) return rc;
    }
    return ResolveDependenciesAndMountVfs(nullptr, out_error);
}

const LoadedWorldPackage* WorldPackageLoader::ResolveDependency(const PackageDependencySpec& dep, std::string_view pin) const {
    std::lock_guard guard(mutex_);
    if (!dep.content_digest.empty() && !pin.empty() && pin != dep.content_digest) return nullptr;
    if (pin.empty()) pin = dep.content_digest;
    const auto matches = [&](const LoadedWorldPackage& candidate) {
        return candidate.package_id == dep.package_id && (pin.empty() || candidate.content_digest == pin) &&
            SemVerDependencyResolver<256>::CheckVersionConstraint(candidate.version, dep.op, dep.version);
    };
    const auto* best = FindPackage(dep.package_id, pin);
    if (best && matches(*best)) return best;
    best = nullptr;
    for (const auto& [digest, release] : archived_packages_) {
        (void)digest;
        if (matches(*release) && (!best || best->version < release->version)) best = release.get();
    }
    return best;
}

core::ErrorCode WorldPackageLoader::ResolveDependenciesAndMountVfs(
    std::vector<std::string>* out_load_order,
    std::string* out_error
) {
    std::lock_guard guard(mutex_);
    SemVerDependencyResolver<256> resolver;
    std::vector<const LoadedWorldPackage*> releases{nullptr};
    std::map<std::string, std::uint32_t> ids;
    for (const auto* registry : {&packages_, &archived_packages_}) {
        for (const auto& [key, release] : *registry) {
            (void)key;
            ids.emplace(release->content_digest, static_cast<std::uint32_t>(releases.size()));
            releases.push_back(release.get());
        }
    }
    for (std::size_t idx = 1; idx < releases.size(); ++idx) {
        const auto& pkg = *releases[idx];
        const auto& pid = pkg.package_id;
        const auto mid = static_cast<std::uint32_t>(idx);
        ModManifestNodePOD node{};
        node.mod_id = mid;
        node.version = pkg.version;
        node.load_priority = pkg.overlay_priority;
        if (pkg.dependencies.size() > std::size(node.dependencies)) {
            if (out_error) *out_error = "Dependency list exceeds resolver capacity: " + pid;
            return core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
        }
        node.dependency_count = static_cast<std::uint16_t>(pkg.dependencies.size());
        for (std::uint16_t i = 0; i < node.dependency_count; ++i) {
            const auto* dependency = ResolveDependency(pkg.dependencies[i]);
            if (!dependency) {
                if (out_error) *out_error = "No compatible installed release of " + pkg.dependencies[i].package_id + " for " + pid;
                return core::ErrorCode::ERR_MOD_DEPENDENCY_MISSING;
            }
            node.dependencies[i].target_mod_id = ids.at(dependency->content_digest);
            node.dependencies[i].constraint_op = pkg.dependencies[i].op;
            node.dependencies[i].target_version = pkg.dependencies[i].version;
        }
        if (!resolver.AddModManifest(node)) {
            if (out_error) *out_error = "SemVerDependencyResolver rejected package: " + pid;
            return resolver.GetLastErrorCode();
        }
    }
    std::array<std::uint32_t, 256> order{};
    std::size_t order_count = 0;
    if (!resolver.ResolveLoadOrder(order, order_count)) {
        if (out_error) *out_error = "SemVer dependency resolution failed";
        return resolver.GetLastErrorCode();
    }

    resolved_order_.clear();
    vfs_ = LayeredVFSManager{};
    std::uint16_t layer_seq = 1;
    for (std::size_t i = 0; i < order_count; ++i) {
        const auto& pkg = *releases.at(order[i]);
        const auto& pid = pkg.package_id;
        if (FindPackage(pid) != &pkg) continue;
        resolved_order_.push_back(pid);
        if (pkg.root_dir.empty() || pkg.lock_entries.empty()) continue;

        VfsMountLayerPOD layer{};
        layer.layer_id = layer_seq++;
        layer.priority = pkg.overlay_priority;
        layer.layer_flags = 0x01; // READ_ONLY
        layer.mount_point_hash = HashFNV1a64(pid);
        std::strncpy(layer.layer_name, pid.c_str(), sizeof(layer.layer_name) - 1);

        std::vector<std::uint8_t> combined_buf;
        std::vector<VfsFileEntryPOD> entries;
        for (const auto& le : pkg.lock_entries) {
            const auto& raw = le.verified_bytes;
            const std::uint64_t off = combined_buf.size();
            combined_buf.insert(combined_buf.end(), raw.begin(), raw.end());
            VfsFileEntryPOD fe{};
            fe.path_hash = HashFNV1a64(le.relative_path);
            fe.owner_layer_id = layer.layer_id;
            fe.compression_type = 0;
            fe.uncompressed_size = static_cast<std::uint32_t>(raw.size());
            fe.compressed_size = static_cast<std::uint32_t>(raw.size());
            fe.archive_byte_offset = off;
            fe.crc32_checksum = protocol::Spec26CRC32::Compute(
                std::span(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()));
            entries.push_back(fe);
            // Also register collision-free package-namespaced virtual path "<package_id>/<relative_path>"
            VfsFileEntryPOD ns_fe = fe;
            ns_fe.path_hash = HashFNV1a64(pid + "/" + le.relative_path);
            entries.push_back(ns_fe);
        }
        if (!entries.empty() && !vfs_.MountLayer(layer, entries, combined_buf, false)) {
            if (out_error) *out_error = "LayeredVFSManager failed to mount layer for: " + pid;
            return vfs_.GetLastErrorCode();
        }
    }
    if (out_load_order) *out_load_order = resolved_order_;
    return core::ErrorCode::SUCCESS;
}

bool WorldPackageLoader::ReadLayeredAsset(
    std::string_view virtual_path,
    std::string& out_bytes,
    core::ErrorCode* out_error
) const {
    std::lock_guard guard(mutex_);
    if (!LayeredVFSManager::ValidatePathSecurity(virtual_path)) {
        if (out_error) *out_error = core::ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT;
        return false;
    }
    const auto* handle = vfs_.ResolveFile(virtual_path);
    if (!handle) {
        if (out_error) *out_error = core::ErrorCode::ERR_VFS_FILE_NOT_FOUND;
        return false;
    }
    out_bytes.resize(handle->byte_size);
    std::uint32_t read_n = 0;
    if (!vfs_.ReadFileContent(virtual_path, out_bytes.data(), out_bytes.size(), read_n)) {
        if (out_error) *out_error = vfs_.GetLastErrorCode();
        return false;
    }
    out_bytes.resize(read_n);
    if (out_error) *out_error = core::ErrorCode::SUCCESS;
    return true;
}

const LoadedWorldPackage* WorldPackageLoader::FindPackage(std::string_view package_id, std::string_view content_digest) const noexcept {
    std::lock_guard guard(mutex_);
    const auto it = packages_.find(package_id);
    if (it != packages_.end() && (content_digest.empty() || it->second->content_digest == content_digest)) return it->second.get();
    const auto old = archived_packages_.find(content_digest);
    return old != archived_packages_.end() && old->second->package_id == package_id ? old->second.get() : nullptr;
}

std::vector<const LoadedWorldPackage*> WorldPackageLoader::ListPackages() const {
    std::lock_guard guard(mutex_);
    std::vector<const LoadedWorldPackage*> out;
    out.reserve(packages_.size());
    for (const auto& [_, p] : packages_) out.push_back(p.get());
    return out;
}

WorldPackageInstantiationResult WorldPackageLoader::InstantiatePackage(
    std::string_view package_id,
    kernel::WorldAddress address,
    const core::Value& instantiation_params,
    std::span<const std::shared_ptr<const NativeModelProvider>> extra_providers, std::string_view content_digest,
    const std::map<std::string, std::string>* saved_dependencies
) const {
    std::lock_guard guard(mutex_);
    WorldPackageInstantiationResult res;
    const auto* pkg = FindPackage(package_id, content_digest);
    if (pkg) {
        std::set<std::string> visiting;
        std::vector<native::Dependencies> native_sets;
        const auto resolve = [&](auto&& self, const LoadedWorldPackage& current) -> bool {
            if (!visiting.insert(current.package_id).second) {
                res.error_message = "Cyclic package dependency: " + current.package_id;
                return false;
            }
            for (const auto& dep : current.dependencies) {
                std::string_view pin;
                if (saved_dependencies) {
                    const auto it = saved_dependencies->find(dep.package_id);
                    if (it == saved_dependencies->end()) {
                        res.error_message = "Saved closure lacks required dependency: " + dep.package_id;
                        return false;
                    }
                    pin = it->second;
                }
                const auto* found = ResolveDependency(dep, pin);
                if (!found || visiting.contains(dep.package_id)) {
                    res.error_message = "Missing or cyclic locked dependency: " + dep.package_id;
                    return false;
                }
                const auto [it, inserted] = res.dependency_lock.emplace(dep.package_id, found->content_digest);
                if (it->second != found->content_digest) {
                    res.error_message = "Conflicting dependency versions: " + dep.package_id;
                    return false;
                }
                if (inserted && !self(self, *found)) return false;
            }
            if (current.native_extensions) native_sets.push_back(current.native_extensions);
            visiting.erase(current.package_id);
            return true;
        };
        if (!resolve(resolve,*pkg) || !native::Combine(native_sets,res.native_extensions,res.error_message)) {
            res.error_code = core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
            return res;
        }
        if (saved_dependencies && res.dependency_lock != *saved_dependencies) {
            res.error_code = core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
            res.error_message = "Saved dependency closure differs from installed package";
            return res;
        }
    }
    if (!pkg) {
        res.error_code = core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING;
        res.error_message = "Package not found: " + std::string(package_id);
        return res;
    }
    if (!pkg->lock_verified) {
        res.error_code = core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
        res.error_message = "Package lock not verified: " + std::string(package_id);
        return res;
    }

    if (!std::holds_alternative<core::Value::Object>(instantiation_params.data)) {
        res.error_code = core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
        res.error_message = "World instance parameters must be an object";
        return res;
    }
    if (std::holds_alternative<core::Value::Object>(pkg->instantiation_params_schema.data)) {
        const core::Value schema_doc(core::Value::Object{
            {"type", core::Value("object")}, {"properties", pkg->instantiation_params_schema}});
        core::JsonSchema schema;
        core::SchemaViolation violation;
        if (!core::JsonSchema::Create(schema_doc, schema, &res.error_message) ||
            !schema.Validate(instantiation_params, &violation)) {
            res.error_code = core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
            if (res.error_message.empty()) res.error_message = violation.instance_path + ": " + violation.message;
            return res;
        }
    }

    PackageAssembly assembly;
    const auto ready=pkg->content ?
        pkg->content->Instantiate(*pkg,instantiation_params,assembly,res.error_message) :
        PrepareObjectDefinition(pkg->definition_catalog_json,pkg->content_catalog_json,
                                instantiation_params,pkg->display_name,assembly,res.error_message);
    if (!ready || !assembly.context || assembly.context->extension!=pkg->extension) {
        res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        if (res.error_message.empty()) res.error_message="Package context does not match the selected extension";
        return res;
    }
    auto shared=assembly.context;
    std::set<kernel::RuleId> provided;
    for (const auto& provider:assembly.providers)
        for (const auto& [id,_]:provider->descriptor.contract.rule_sources) provided.insert(id);
    if (const auto* entries=core::Member(pkg->definition_catalog_json,"schedule")) {
        const auto* rows=std::get_if<core::Value::Array>(&entries->data);
        const auto add=[&](const core::Value& row) {
            const auto id=ReadU64Field(row,"rule_id");
            const auto every=ReadU64Field(row,"every");
            const auto offset=ReadU64Field(row,"offset");
            if (!id || !provided.contains(id) || !every || every<=offset || assembly.payload_rules.contains(id)
                || !shared->schedule.emplace(id,std::make_pair(every,offset)).second) return false;
            shared->ordering.push_back(id);
            return true;
        };
        if (!rows || !std::all_of(rows->begin(),rows->end(),add)) {
            res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            res.error_message="Invalid schedule or unavailable scheduled rule";
            return res;
        }
    }
    const auto cfg_tick_hz = static_cast<std::int32_t>(ReadU64Field(pkg->definition_catalog_json, "tick_hz", 20));
    if (cfg_tick_hz > 0 && cfg_tick_hz <= 240) shared->configured_tick_hz = cfg_tick_hz;
    shared->scheduled_history_revisions = ReadU64Field(pkg->definition_catalog_json, "scheduled_history_revisions", 0);
    const auto clock_policy = ReadStrField(pkg->definition_catalog_json, "clock_policy", "realtime");
    if (clock_policy == "while_subscribed") shared->clock_policy = PackageContext::ClockPolicy::WHILE_SUBSCRIBED;
    else if (clock_policy == "manual") shared->clock_policy = PackageContext::ClockPolicy::MANUAL;
    else if (clock_policy != "realtime") {
        res.error_code = core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
        res.error_message = "Unknown clock_policy: " + clock_policy;
        return res;
    }
    res.shared_state = shared;

    // Optional L3 external extensions (Wasm + WasmFFIBindingManager / ProcessWorker WLW1 / NativeShared C ABI)
    std::vector<std::shared_ptr<const NativeModelProvider>> ext_provs(extra_providers.begin(), extra_providers.end());
    if (!pkg->AvailableOn(PackageExecutionPlatform())) {
        res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        res.error_message="Package extensions are not built for "+PackageExecutionPlatform();
        return res;
    }
    for (const auto& em : pkg->external_models) {
        const auto frame=em.frame?em.frame:std::make_shared<const ModelFrame>();
        if (frame->interactive && !shared->object_state) {
            res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            res.error_message="Player actions require an object state binding";
            return res;
        }
        if (shared->object_state) {
            const auto& bindings=shared->object_state->bindings;
            const auto exists=[&](core::u32 id){return std::any_of(bindings.begin(),bindings.end(),
                [&](const auto& field){return field.field_id==id;});};
            for (const auto& port:frame->ports) if (port.field && !exists(port.field)) {
                res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message=em.capability_id+" refers to an unknown input field "+std::to_string(port.field);
                return res;
            }
            for (const auto& [id,_]:frame->outputs) if (id<256 || !exists(id)) {
                res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message=em.capability_id+" refers to an unknown or intrinsic output field "+std::to_string(id);
                return res;
            }
        }
        const std::filesystem::path bin_path = pkg->root_dir / em.relative_path;
        const auto artifact = std::find_if(pkg->lock_entries.begin(), pkg->lock_entries.end(), [&](const auto& entry) { return entry.relative_path == em.relative_path; });
        if (artifact == pkg->lock_entries.end()) { res.error_code = core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH; return res; }
        const auto fingerprint = HashFNV1a64(artifact->sha256_hex + ":" + em.export_symbol + ":" + std::to_string(em.fuel_budget));
        auto desc = ExternalDescriptor(em, fingerprint, ReadStrField(pkg->definition_catalog_json, "time_unit", "tick"));
        if (em.kind != "wasm") {
            std::string disk_bytes;
            if (!ReadFileBytes(bin_path, disk_bytes) || disk_bytes != artifact->verified_bytes) {
                res.error_code = core::ErrorCode::ERR_PACKAGE_LOCK_MISMATCH;
                res.error_message = "Installed model has changed: " + em.relative_path;
                return res;
            }
        }
        if (em.kind == "wasm") {
            const auto& raw = artifact->verified_bytes;
            if (raw.empty()) {
                res.error_code = core::ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
                res.error_message = "Missing Wasm model: " + em.relative_path;
                return res;
            }
            auto mod = std::make_shared<WasmBytecodeModule>();
            std::string diag;
            std::vector<std::uint8_t> bytes(raw.begin(), raw.end());
            if (!WasmBytecodeModule::Decode(bytes, *mod, &diag)) {
                res.error_code = core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message = "Wasm decode failed: " + diag;
                return res;
            }
            const auto symbol = mod->FindExportedFunc(em.export_symbol);
            if (!symbol) {
                res.error_code = core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message = "Missing Wasm model export: " + em.export_symbol;
                return res;
            }
            const auto& signature=mod->GetFuncTypeByIndex(*symbol);
            if (frame->ports.empty()?signature.params.size()>2:signature.params.size()!=frame->ports.size()) {
                res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message=em.capability_id+" needs one binding for each Wasm parameter";
                return res;
            }
            res.loaded_wasm_modules.push_back(mod);
            const kernel::ResourceRef res_id{"worldloom.ext", "model", em.model_id};
            desc.contract.rule_sources.emplace(em.rule_id,
                kernel::RuleImplementationSource{em.model_id, 1, fingerprint});
            desc.contract.retained_semantics = {"wasm_l3"};
            ext_provs.push_back(MakeWasmModelProvider(res_id, std::move(desc), mod, em.export_symbol,
                                                      signature, frame, em.fuel_budget,shared->position_fields));
        } else if (em.kind == "worker") {
            auto worker = std::make_shared<ProcessWorkerSandboxHost>();
            std::string werr;
            if (!worker->Start(bin_path.string(), {}, pkg->root_dir.string(), &werr)) {
                res.error_code = core::ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
                res.error_message = "Failed to start L3 worker process: " + em.relative_path + " (" + werr + ")";
                return res;
            }
            res.loaded_workers.push_back(worker);
            const kernel::ResourceRef res_id{"worldloom.worker_ext", "model", em.model_id};
            desc.contract.rule_sources.emplace(em.rule_id,
                kernel::RuleImplementationSource{em.model_id, 1, fingerprint});
            desc.contract.retained_semantics = {"worker_l3"};
            ext_provs.push_back(MakeWorkerModelProvider(res_id, std::move(desc), worker, frame, em.export_symbol));
        } else if (em.kind == "native_shared") {
            auto lib = std::make_shared<DynamicLibraryHandle>();
            std::string lerr;
            if (!lib->Open(bin_path.string(), &lerr)) {
                res.error_code = core::ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
                res.error_message = "Failed to load native_shared: " + lerr;
                return res;
            }
            res.loaded_native_libs.push_back(lib);
            ExtQueryI64Fn query = nullptr;
            if (auto reg_fn = lib->GetSymbol<WorldLoomRegisterPackageProvidersV1Fn>("worldloom_register_package_providers_v1")) {
                struct Registration {
                    const PackageExternalModelSpec& spec;
                    ExtQueryI64Fn query{};
                    std::uint64_t version{1};
                } matched{em};
                WorldLoomPackageProviderRegistryC registry;
                registry.host_context = &matched;
                registry.register_query_provider = [](void* context, const char* capability, const char* model,
                                                       std::uint64_t version, ExtQueryI64Fn fn) -> std::int32_t {
                    if (!context || !capability || !model || !fn) return -1;
                    auto& entry = *static_cast<Registration*>(context);
                    if (entry.spec.capability_id != capability || entry.spec.model_id != model) return 0;
                    if (entry.query) return -1;
                    entry.query = fn;
                    entry.version = version ? version : 1;
                    return 0;
                };
                if (reg_fn(&registry) == 0) query = matched.query;
                desc.contract.key.version = matched.version;
            } else {
                query = lib->GetSymbol<ExtQueryI64Fn>(em.export_symbol.c_str());
            }
            if (!query) {
                res.error_code = core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                res.error_message = "Native library did not provide the declared query: " + em.capability_id;
                return res;
            }
            desc.contract.retained_semantics = {"native_l3"};
            auto provider = BuildNativeModelProviderFromQuery({"worldloom.native_ext", "model", em.model_id},
                std::move(desc), [lib, query](std::int64_t first, std::int64_t subject) { return query(first, subject); },
                [frame](const kernel::WorldSnapshot& snapshot,kernel::PersistentIdentity id,
                        std::int64_t& first,std::int64_t& second,std::string& error) {
                    if (frame->ports.empty()) return true;
                    std::vector<kernel::PropertyValue> values;
                    if (!frame->ReadInputs(snapshot,id,{},Value(Value::Object{}),values,error)) return false;
                    if (values.size()==2 && ModelFrame::Integer(values[0],first) && ModelFrame::Integer(values[1],second))
                        return true;
                    error="Native binary needs two signed integer inputs";
                    return false;
                });
            ext_provs.push_back(std::make_shared<NativeModelProvider>(std::move(provider)));
        }
    }

    // Build DefinitionCatalog + NativeWorldDefinition using definition_catalog.json & capability_bindings
    const std::string world_def_id = ReadStrField(pkg->definition_catalog_json, "world_definition_id", pkg->package_id);
    DefinitionCatalog def_catalog;
    kernel::DefinitionLease world_lease;
    std::vector<std::shared_ptr<const NativeModelProvider>> built_provs;
    std::string berr;
    const auto brc = BuildPackageDefinition(
        assembly, world_def_id, pkg->capability_bindings, instantiation_params, def_catalog, world_lease, built_provs, &berr, ext_provs);
    if (brc != core::ErrorCode::SUCCESS) {
        res.error_code = brc;
        res.error_message = berr;
        return res;
    }

    // Enforce declared initial_adoption_policy_json on model adoption authorization
    const core::Value adoption_policy = pkg->initial_adoption_policy_json;
    NativeRuntimeContext rt_ctx;
    rt_ctx.address = address;
    rt_ctx.adoption.authority = kernel::PersistentIdentity{assembly.authority};
    rt_ctx.adoption.authorize = [adoption_policy](const kernel::WorldSnapshot&, kernel::PersistentIdentity authority,
                                                  std::span<const WorldModelKey> models, std::string* diag) {
        const std::string mode = ReadStrField(adoption_policy, "mode", "");
        if (mode == "deny_all") {
            if (diag) *diag = "Package initial_adoption_policy forbids model adoption (mode=deny_all)";
            return core::ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        if (const auto* auths = core::Member(adoption_policy, "allowed_authorities")) {
            if (const auto* arr = std::get_if<core::Value::Array>(&auths->data); arr && !arr->empty()) {
                bool ok_auth = false;
                for (const auto& el : *arr) {
                    if (ReadU64Field(core::Value(core::Value::Object{{"v", el}}), "v", 0) == authority.value) {
                        ok_auth = true;
                        break;
                    }
                }
                if (!ok_auth) {
                    if (diag) *diag = "Authority not permitted by package initial_adoption_policy";
                    return core::ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
                }
            }
        }
        if (const auto* denied = core::Member(adoption_policy, "denied_models")) {
            if (const auto* arr = std::get_if<core::Value::Array>(&denied->data)) {
                for (const auto& mk : models) {
                    for (const auto& el : *arr) {
                        if (const auto* s = std::get_if<std::string>(&el.data); s && *s == mk.id) {
                            if (diag) *diag = "Model '" + mk.id + "' denied by package initial_adoption_policy";
                            return core::ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
                        }
                    }
                }
            }
        }
        return core::ErrorCode::SUCCESS;
    };
    rt_ctx.providers = std::move(built_provs);

    std::string cerr;
    const auto crc = DefinitionRuntimeFactory::Create(def_catalog, world_lease, rt_ctx, &res.session, &cerr);
    if (crc != core::ErrorCode::SUCCESS) {
        res.error_code = crc;
        res.error_message = cerr;
        return res;
    }

    if (shared->object_state && !shared->object_state->initial_links.empty()) {
        const core::Value opening(core::Value::Object{{"links",core::Value(shared->object_state->initial_links)}});
        if (!res.session || !DeclaredState::Submit(*res.session,opening,res.error_message)) {
            res.error_code=core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            return res;
        }
    }
    res.projection=shared->projection;
    if (res.session && res.projection) {
        res.session->SetProjectionAdapter(res.projection);
    }
    res.ok = true;
    res.error_code = core::ErrorCode::SUCCESS;
    return res;
}

} // namespace worldloom::package
