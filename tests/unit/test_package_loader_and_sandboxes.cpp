#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/package/extension_toolchain.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace worldloom;
using namespace worldloom::package;

namespace {

int g_passed = 0;
int g_failed = 0;

void Check(bool cond, const char* msg) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << msg << "\n";
    }
}

core::Value Dec(std::int64_t v) {
    std::string n;
    (void)core::NormalizeNumber(std::to_string(v), n);
    return core::Value(core::Decimal{std::move(n)});
}

void WriteLockedPackage(
    const fs::path& dir,
    const std::string& manifest_json,
    const std::string& def_json,
    const std::optional<std::string>& content_json = std::nullopt,
    const std::vector<std::pair<std::string, std::string>>& extra_files = {}
) {
    fs::create_directories(dir);
    struct Entry { std::string rel; std::string bytes; };
    std::vector<Entry> all = {
        {"package.manifest.json", manifest_json},
        {"definition_catalog.json", def_json},
    };
    if (content_json.has_value()) all.push_back({"content_catalog.json", *content_json});
    for (const auto& [r, b] : extra_files) all.push_back({r, b});

    core::Value::Array files_arr;
    for (const auto& e : all) {
        const fs::path target = dir / e.rel;
        fs::create_directories(target.parent_path());
        std::ofstream ofs(target, std::ios::binary);
        ofs.write(e.bytes.data(), static_cast<std::streamsize>(e.bytes.size()));
        ofs.close();
        files_arr.emplace_back(core::Value::Object{
            {"path", core::Value(e.rel)},
            {"bytes", Dec(static_cast<std::int64_t>(e.bytes.size()))},
            {"sha256", core::Value(core::Sha256::HashPrefixedHex(e.bytes))},
        });
    }
    core::Value lock_doc(core::Value::Object{
        {"schema", core::Value("worldloom.package-lock/1")},
        {"files", core::Value(std::move(files_arr))},
    });
    std::string lock_str;
    (void)core::SerializeCanonicalJson(lock_doc, lock_str);
    std::ofstream lofs(dir / "package.lock.json", std::ios::binary);
    lofs.write(lock_str.data(), static_cast<std::streamsize>(lock_str.size()));
}

void TestPackagedModelQueries(const fs::path& tmp_root) {
    auto load_query_package = [&](const std::string& kind, const std::string& filename, const std::string& bytes,
                                  const std::string& symbol, unsigned fuel) {
        const auto dir = tmp_root / ("query-" + kind + "-" + std::to_string(fuel));
        const auto manifest = R"({"schema":"worldloom.package-bundle/1","package_id":"query-world","display_name":"Query","version":"1.0.0","external_models":[{"capability_id":"model.score.read","model_id":"model.score","kind":")" + kind +
            R"(","path":")" + filename + R"(","export_symbol":")" + symbol + R"(","fuel_budget":)" + std::to_string(fuel) + "}]}";
        WriteLockedPackage(dir, manifest, R"({"world_definition_id":"world.query"})", std::nullopt, {{filename, bytes}});
        if (kind == "worker") fs::permissions(dir / filename, fs::perms::owner_exec, fs::perm_options::add);
        WorldPackageLoader loader;
        std::string error;
        auto code = loader.LoadPackageDirectory(dir, nullptr, &error);
        Check(code == core::ErrorCode::SUCCESS, error.c_str());
        return loader.InstantiatePackage("query-world", {9, 3});
    };
    auto query_score = [](const DefinitionRuntimeSession& session, std::shared_ptr<const WorldModelQueryResult>* result) {
        for (const auto& model : session.WorldDefinition().models)
            if (model.model.resource.id == "model.score") return session.Query(model.model, {10}, "eval", result);
        return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    };
    const auto minus = ExtensionWasmCompiler::CompileToWasm("int score(int r, int subject) { return 0 - subject; }");
    Check(minus.ok, "Compile a signed model query");
    if (minus.ok) {
        const std::string bytes(minus.wasm_bytes.begin(), minus.wasm_bytes.end());
        auto model = load_query_package("wasm", "score.wasm", bytes, "score", 50000);
        std::shared_ptr<const WorldModelQueryResult> answer;
        Check(model.ok && query_score(*model.session, &answer) == core::ErrorCode::SUCCESS && answer->value &&
              *answer->value == kernel::PropertyValue(std::int64_t{-10}), "A packaged Wasm query sign-extends its i32 result");
        const auto known = answer;
        auto exhausted = load_query_package("wasm", "score.wasm", bytes, "score", 1);
        Check(exhausted.ok && query_score(*exhausted.session, &answer) != core::ErrorCode::SUCCESS && answer == known,
              "A failed packaged query preserves the previous answer");
        Check(!load_query_package("wasm", "score.wasm", bytes, "absent", 2000).ok, "A missing declared Wasm export prevents instantiation");
    }
    const std::string formula = R"(
        WORLDLOOM_EXT_API std::int64_t worldloom_ext_query_i64(std::int64_t revision, std::int64_t subject) {
            return -20 * revision - subject;
        }
    )";
    for (const std::string kind : {"native_shared", "worker"}) {
        const auto artifact = kind == "worker"
            ? NativeExtensionCompiler::CompileWorkerExecutable(formula, tmp_root.string(), "score-worker")
            : NativeExtensionCompiler::CompileSharedLibrary(formula, tmp_root.string(), "score-native");
        Check(artifact.ok, artifact.diagnostics.c_str());
        if (!artifact.ok) continue;
        std::ifstream input(artifact.output_path, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(input), {}};
        const auto filename = fs::path(artifact.output_path).filename().string();
        auto model = load_query_package(kind, filename, bytes, "worldloom_ext_query_i64", 10000);
        Check(model.ok, model.error_message.c_str());
        if (!model.ok) continue;
        model.loaded_native_libs.clear();
        std::shared_ptr<const WorldModelQueryResult> answer;
        const auto expected = -20 * static_cast<std::int64_t>(model.session->Runtime().GetRevision()) - 10;
        Check(query_score(*model.session, &answer) == core::ErrorCode::SUCCESS && answer->value &&
              *answer->value == kernel::PropertyValue(expected), "The packaged query evaluates the signed result for its actual revision and entity");
        if (kind == "worker") {
            model.loaded_workers.at(0)->Stop();
            const auto known = answer;
            Check(query_score(*model.session, &answer) != core::ErrorCode::SUCCESS && answer == known,
                  "An unavailable worker cannot produce a known query value");
        } else {
            std::shared_ptr<const NativeCapabilityQueryResult> capability;
            Check(model.session->QueryCapability("model.score.read", {10}, &capability) == core::ErrorCode::SUCCESS &&
                  answer && capability && capability->native && capability->native->value == answer->value,
                  "Native query capability is reachable by the ID declared in the package");
            Check(!load_query_package(kind, filename, bytes, "absent", 2000).ok, "A native library must supply its declared query");
        }
    }
}

} // namespace

int main() {
    const fs::path tmp_root = fs::temp_directory_path() / "worldloom_pkg_loader_test_dir";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    fs::create_directories(tmp_root, ec);

    // =========================================================================
    // LayeredVFSManager overlay shadowing & path escape rejection
    // =========================================================================
    {
        const fs::path vfs_dir = tmp_root / "vfs_pkgs";
        WriteLockedPackage(vfs_dir / "base-world",
            R"({"schema":"worldloom.package-bundle/1","package_id":"base-world","display_name":"Base","version":"1.0.0","overlay_priority":100,"dependencies":[],"capability_bindings":["worldloom.model.spatial_terrain.v1"]})",
            R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.base"})",
            std::nullopt,
            {{"assets/config.txt", "BASE_VALUE"}});
        WriteLockedPackage(vfs_dir / "overlay-pack",
            R"({"schema":"worldloom.package-bundle/1","package_id":"overlay-pack","display_name":"Overlay","version":"1.1.0","overlay_priority":200,"dependencies":[{"package_id":"base-world","version":"^1.0.0"}],"capability_bindings":["worldloom.model.spatial_terrain.v1"]})",
            R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.overlay"})",
            std::nullopt,
            {{"assets/config.txt", "OVERLAY_VALUE"}});

        WorldPackageLoader vloader;
        std::string verr;
        Check(vloader.ScanPackagesDirectory(vfs_dir, &verr) == core::ErrorCode::SUCCESS,
              "SemVer dependent base + overlay packages mount cleanly");
        std::string content;
        core::ErrorCode rerr = core::ErrorCode::SUCCESS;
        Check(vloader.ReadLayeredAsset("assets/config.txt", content, &rerr) && content == "OVERLAY_VALUE",
              "Higher-priority overlay shadows base asset in LayeredVFSManager");
        Check(!vloader.ReadLayeredAsset("../secret.txt", content, &rerr) &&
              rerr == core::ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT,
              "Path traversal rejected with ERR_VFS_PATH_ESCAPE_ATTEMPT");
    }

    // =========================================================================
    // A new compatible release may become the default while saved instances retain their exact closure.
    {
        const auto dir = tmp_root / "versioned";
        const std::string definition = R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.pinned"})";
        auto write = [&](const char* folder, const std::string& id, const std::string& version, std::string_view deps) {
            WriteLockedPackage(dir / folder, "{\"schema\":\"worldloom.package-bundle/1\",\"package_id\":\"" + id +
                "\",\"version\":\"" + version + "\",\"dependencies\":" + std::string(deps) + "}", definition);
        };
        write("base-old", "material", "1.0.0", "[]");
        write("root", "game", "1.0.0", R"([{"package_id":"material","version":"^1.0.0"}])");
        WorldPackageLoader releases;
        Check(releases.ScanPackagesDirectory(dir) == core::ErrorCode::SUCCESS, "load original exact releases");
        const core::Value parameters(core::Value::Object{});
        const auto first = releases.InstantiatePackage("game", {77, 1}, parameters);
        Check(first.ok && first.dependency_lock.size() == 1, "capture transitive dependency content");
        const auto old_digest = first.dependency_lock.at("material");
        write("base-new", "material", "1.2.0", "[]");
        Check(releases.LoadPackageDirectory(dir / "base-new") == core::ErrorCode::SUCCESS, "load a new compatible version");
        const auto current = releases.InstantiatePackage("game", {78, 1}, parameters);
        const auto pinned = releases.InstantiatePackage("game", {77, 1}, parameters, {}, {}, &first.dependency_lock);
        Check(current.ok && current.dependency_lock.at("material") != old_digest && pinned.ok &&
              pinned.dependency_lock == first.dependency_lock && releases.FindPackage("material", old_digest),
              "new instances and restored instances resolve their correct bytes");
        write("leaf-a", "leaf-a", "1.0.0", R"([{"package_id":"leaf-b","version":"^1.0.0"}])");
        write("leaf-b", "leaf-b", "1.0.0", R"([{"package_id":"leaf-a","version":"^1.0.0"}])");
        write("cycle-root", "cycle-root", "1.0.0", R"([{"package_id":"leaf-a","version":"^1.0.0"}])");
        for (const auto* leaf : {"leaf-a", "leaf-b", "cycle-root"})
            Check(releases.LoadPackageDirectory(dir / leaf) == core::ErrorCode::SUCCESS, "load dependency declarations");
        Check(!releases.InstantiatePackage("cycle-root", {79, 1}, parameters).ok, "reject a cycle below the root");
    }

    // 7. Zero-C++ custom third-party pure-data worlds (spatial flat_grid + non-spatial 0D)
    // =========================================================================
    {
        const fs::path custom_dir = tmp_root / "custom_worlds";
        WriteLockedPackage(custom_dir / "custom-farm-2d",
            R"({"schema":"worldloom.package-bundle/1","package_id":"custom-farm-2d","display_name":"Custom Farm","version":"1.0.0","capability_bindings":["worldloom.model.spatial_terrain.v1","worldloom.model.spatial_edit.v1","worldloom.model.container_craft_economy.v1","worldloom.model.spatial_projection.v1"]})",
            R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.custom-farm"})",
            R"({"catalog_id":"custom-farm.v1","display_name":"Custom Farm","renderer_kind":"tile_2d","dimensions":2,"chunk_sx":16,"chunk_sy":16,"chunk_sz":1,"default_width":64,"default_height":64,"generator_profile":"flat_grid","default_stone_cell":1,"cells":[{"id":0,"key":"air","name":"Air","solid":false,"transparent":true,"hardness":0,"drop_item":0},{"id":1,"key":"soil","name":"Soil","solid":true,"hardness":1,"drop_item":1,"color_hex":"#7c4a21"},{"id":2,"key":"wheat_crop","name":"Wheat","solid":false,"transparent":true,"hardness":1,"drop_item":2,"color_hex":"#eab308"}],"items":[{"id":1,"key":"soil","name":"Soil","category":"tile","place_cell":1},{"id":2,"key":"wheat","name":"Wheat","category":"material"},{"id":3,"key":"flour","name":"Flour","category":"food","heal_hp":5}],"recipes":[{"id":"mill_flour","station_cell":0,"output_item":3,"output_count":1,"inputs":[{"item":2,"count":2}]}],"starter_kit":[{"item_id":2,"count":4,"durability":0,"prefix":""}]})");

        WriteLockedPackage(custom_dir / "custom-logistics-0d",
            R"({"schema":"worldloom.package-bundle/1","package_id":"custom-logistics-0d","display_name":"Warehouse Logistics","version":"1.0.0","capability_bindings":["worldloom.model.container_craft_economy.v1"],"renderer_binding":{"renderer_kind":"generic_actor_view","dimensions":0}})",
            R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.custom-logistics"})");

        WorldPackageLoader cloader;
        std::string cerr;
        Check(cloader.ScanPackagesDirectory(custom_dir, &cerr) == core::ErrorCode::SUCCESS,
              "Zero-C++ third-party spatial & non-spatial packages scan cleanly");

        auto farm = cloader.InstantiatePackage("custom-farm-2d", {2, 1001});
        Check(farm.ok && farm.projection->IsSpatial() && farm.projection->Dimensions() == 2,
              "Custom 2D flat_grid spatial world instantiated with zero C++ changes");

        auto logi = cloader.InstantiatePackage("custom-logistics-0d", {2, 2002});
        Check(logi.ok && logi.projection != nullptr && !logi.projection->IsSpatial() && logi.projection->Dimensions() == 0,
              "Custom 0D non-spatial logistics world uses NonSpatialDefaultProjectionAdapter");
    }

    // =========================================================================
    // 8. L3 Wasm Extension Sandbox + WasmFFIBindingManager + Fuel Trap Recovery
    // =========================================================================
    {
        const auto compiled = ExtensionWasmCompiler::CompileToWasm(
            "int worldloom_ext_query_i64(int a, int b) { return a + b * 2; }");
        Check(compiled.ok && !compiled.wasm_bytes.empty(), "ExtensionWasmCompiler compiles Wasm L3 module");
        if (compiled.ok) {
            const fs::path wasm_pkg_dir = tmp_root / "wasm_pkg";
            std::string wasm_str(reinterpret_cast<const char*>(compiled.wasm_bytes.data()), compiled.wasm_bytes.size());
            WriteLockedPackage(wasm_pkg_dir,
                R"({"schema":"worldloom.package-bundle/1","package_id":"custom-wasm-world","display_name":"Wasm Extended World","version":"1.0.0","capability_bindings":["worldloom.model.spatial_terrain.v1"],"external_models":[{"capability_id":"ext.score.v1","model_id":"ext.wasm.score","kind":"wasm","path":"models/score.wasm","export_symbol":"worldloom_ext_query_i64","fuel_budget":50000}]})",
                R"({"schema":"worldloom.definition-catalog-bundle/1","world_definition_id":"world.custom-wasm"})",
                std::nullopt,
                {{"models/score.wasm", wasm_str}});

            WorldPackageLoader wloader;
            std::string werr;
            Check(wloader.LoadPackageDirectory(wasm_pkg_dir, nullptr, &werr) == core::ErrorCode::SUCCESS,
                  "L3 Wasm package loads with verified SHA-256 lock");
            auto winst = wloader.InstantiatePackage("custom-wasm-world", {3, 3001});
            Check(winst.ok && winst.loaded_wasm_modules.size() == 1u,
                  "L3 Wasm module decoded & attached during InstantiatePackage");

            // Execute directly through WasmSandboxHost + WasmFFIBindingManager
            WasmSandboxInstance sb(1u, 1u, 4u, 50000ULL);
            driver::WorldPatchBatch patches;
            WasmFFIBindingManager ffi(sb, patches, nullptr);
            WasmSandboxHost host;
            host.BindWorldLoomHostImports(&ffi);
            Check(host.Instantiate(*winst.loaded_wasm_modules[0], sb) == core::ErrorCode::SUCCESS,
                  "WasmSandboxHost instantiates loaded Wasm L3 module");
            std::vector<WasmValue> out;
            const std::vector<WasmValue> args = {WasmValue::MakeI32(10), WasmValue::MakeI32(7)};
            Check(host.CallExport("worldloom_ext_query_i64", args, out) == core::ErrorCode::SUCCESS &&
                  out.size() == 1u && out[0].AsI32() == 24,
                  "L3 Wasm export computes 10 + 7*2 = 24 inside sandbox");

            // Fuel exhaustion trap recovery (tiny fuel = 1)
            WasmSandboxInstance low_fuel_sb(2u, 1u, 4u, 1ULL);
            WasmSandboxHost trap_host;
            trap_host.BindWorldLoomHostImports(&ffi);
            Check(trap_host.Instantiate(*winst.loaded_wasm_modules[0], low_fuel_sb) == core::ErrorCode::SUCCESS,
                  "Low-fuel sandbox instantiates");
            std::vector<WasmValue> out2;
            const auto trap_rc = trap_host.CallExport("worldloom_ext_query_i64", args, out2);
            Check(trap_rc != core::ErrorCode::SUCCESS,
                  "Wasm fuel exhaustion deterministically traps without crashing host");
        }
    }

    TestPackagedModelQueries(tmp_root);
    fs::remove_all(tmp_root, ec);
    std::cout << "test_package_loader_and_sandboxes: " << g_passed << " passed, " << g_failed << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
