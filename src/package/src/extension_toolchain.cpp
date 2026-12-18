#include <worldloom/package/extension_toolchain.hpp>

namespace worldloom::package {

NativeSharedDriver::NativeSharedDriver(
        std::shared_ptr<DynamicLibraryHandle> library,
        std::string driver_name,
        std::string step_symbol): library_(std::move(library)),
          driver_name_(std::move(driver_name)),
          step_symbol_(std::move(step_symbol)) {}

ErrorCode NativeSharedDriver::Initialize(const driver::WorldDriverInitParams& params) noexcept {
    capability_key_ = params.capability_key;
    priority_ = params.priority;
    if (!library_ || !library_->IsLoaded()) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    step_fn_ = library_->GetSymbol<ExtStepDriverFn>(step_symbol_.c_str());
    if (step_fn_ == nullptr) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
    initialized_ = true;
    return ErrorCode::SUCCESS;
}

ErrorCode NativeSharedDriver::Step(
        const driver::WorldDriverContext& ctx,
        driver::WorldPatchBatch& out_patches
    ) noexcept {
    if (!initialized_ || step_fn_ == nullptr) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    try {
        WorldLoomExtPatchC buf[64]{};
        uint32_t count = 0;
        const int32_t rc = step_fn_(ctx.execution_tick, buf, 64u, &count);
        if (rc != 0) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        const uint32_t n = (std::min<uint32_t>)(count, 64u);
        for (uint32_t i = 0; i < n; ++i) {
            const auto& raw = buf[i];
            driver::WorldFieldPatch p;
            p.entity = kernel::PersistentIdentity{raw.entity_id};
            p.field_id = raw.field_id;
            p.op = static_cast<driver::WorldPatchOp>(raw.op);
            p.value = (raw.is_real != 0u)
                ? kernel::PropertyValue(raw.f64_val)
                : kernel::PropertyValue(raw.u64_val);
            if (p.Validate() != ErrorCode::SUCCESS || !out_patches.Push(std::move(p))) {
                return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
            }
        }
        return ErrorCode::SUCCESS;
    } catch (...) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
}

ErrorCode NativeSharedDriver::Shutdown() noexcept {
    initialized_ = false;
    step_fn_ = nullptr;
    library_.reset();
    return ErrorCode::SUCCESS;
}

WasmCompileResult ExtensionWasmCompiler::CompileToWasm(std::string_view source_code) {
    WasmCompileResult res;
    if (source_code.empty()) {
        res.diagnostics = "compile_error: invalid extension source code (empty)";
        return res;
    }
    std::vector<wasm_cc_detail::Token> toks;
    if (!wasm_cc_detail::TokenizeCSubset(source_code, toks, res.diagnostics)) return res;
    wasm_cc_detail::CompilerParser parser(std::move(toks));
    static_cast<void>(parser.CompileAll(res));
    return res;
}

bool NativeExtensionCompiler::DetectHostCxxToolchain(
        HostCxxToolchainInfo& out,
        std::string* diag) {
    out = HostCxxToolchainInfo{};
#if defined(_WIN32)
    // 1. Check if cl.exe is already configured on PATH (e.g. inside VsDevCmd).
    if (auto direct_cl = FindExecutableOnPath("cl.exe")) {
        out.available = true;
        out.kind = "msvc_direct";
        out.compiler_path = *direct_cl;
        return true;
    }
    // 2. Discover VsDevCmd.bat via vswhere.exe or standard BuildTools / VS paths.
    const std::vector<std::string> vswhere_cands = {
        "C:\\Program Files (x86)\\Microsoft Visual Studio\\Installer\\vswhere.exe",
    };
    for (const auto& vsw : vswhere_cands) {
        std::error_code ec;
        if (std::filesystem::exists(core::PlatformPath(vsw), ec)) {
            SubprocessRunOptions opts;
            opts.executable = vsw;
            opts.args = {
                "-latest", "-products", "*",
                "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property", "installationPath",
            };
            opts.timeout_ms = 10000ULL;
            const auto r = RunSubprocessWithTimeout(opts);
            if (r.launched && !r.timed_out && r.exit_code == 0) {
                std::string inst = TrimLine(r.stdout_text);
                if (!inst.empty()) {
                    const auto devcmd = core::PlatformPath(inst) / "Common7" / "Tools" / "VsDevCmd.bat";
                    if (std::filesystem::exists(devcmd, ec)) {
                        out.available = true;
                        out.kind = "msvc_vsdevcmd";
                        out.compiler_path = "cl.exe";
                        out.env_script = devcmd.string();
                        return true;
                    }
                }
            }
        }
    }
    if (const char* install = std::getenv("VSINSTALLDIR"); install && *install) {
        const auto devcmd=core::PlatformPath(install)/"Common7"/"Tools"/"VsDevCmd.bat";
        std::error_code ec;
        if (std::filesystem::is_regular_file(devcmd,ec)) {
            out.available=true;
            out.kind="msvc_vsdevcmd";
            out.compiler_path="cl.exe";
            out.env_script=devcmd.string();
            return true;
        }
    }
    if (diag) *diag = "No MSVC C++20 compiler (cl.exe / VsDevCmd.bat) detected";
    return false;
#else
    if (const char* cxx_env = std::getenv("CXX")) {
        if (*cxx_env != '\0') {
            if (auto found = FindExecutableOnPath(cxx_env)) {
                out.available = true;
                out.kind = "posix_cxx";
                out.compiler_path = *found;
                return true;
            }
        }
    }
    for (const char* cand : {"clang++", "g++", "c++"}) {
        if (auto found = FindExecutableOnPath(cand)) {
            out.available = true;
            out.kind = "posix_cxx";
            out.compiler_path = *found;
            return true;
        }
    }
    if (diag) *diag = "No POSIX C++20 compiler (clang++/g++/c++) detected";
    return false;
#endif
}

NativeCompiledArtifact NativeExtensionCompiler::CompileSharedLibrary(
        std::string_view source_code,
        std::string_view output_dir,
        std::string_view model_id,
        uint64_t timeout_ms) {
    NativeCompiledArtifact res;
    res.format = "native_shared";
    if (source_code.empty() || !core::IsValidPathString(output_dir)) {
        res.diagnostics = "compile_error: empty source or invalid output directory";
        return res;
    }
    std::string tc_err;
    if (!DetectHostCxxToolchain(res.toolchain, &tc_err)) {
        res.diagnostics = "compile_error: " + tc_err;
        return res;
    }

    const std::filesystem::path out_root = core::PlatformPath(output_dir);
    std::error_code ec;
    std::filesystem::create_directories(out_root, ec);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path stage_dir = out_root / ("_build_shared_" + std::to_string(stamp));
    std::filesystem::create_directories(stage_dir, ec);

    std::string cpp;
    cpp += "#include <cstdint>\n";
    cpp += "#if defined(_WIN32)\n#define WORLDLOOM_EXT_API extern \"C\" __declspec(dllexport)\n";
    cpp += "#else\n#define WORLDLOOM_EXT_API extern \"C\" __attribute__((visibility(\"default\")))\n#endif\n";
    cpp += "struct WorldLoomExtPatchC { std::uint64_t entity_id; std::uint32_t field_id; std::uint8_t op; double f64_val; std::uint64_t u64_val; std::uint8_t is_real; };\n\n";
    cpp += std::string(source_code);
    cpp += "\n";
    const std::filesystem::path src_path = stage_dir / "ext_unit.cpp";
    {
        std::ofstream ofs(src_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            std::filesystem::remove_all(stage_dir, ec);
            res.diagnostics = "compile_error: failed writing staging source file";
            return res;
        }
        ofs.write(cpp.data(), static_cast<std::streamsize>(cpp.size()));
    }

#if defined(_WIN32)
    const std::filesystem::path staged_bin = stage_dir / "ext_out.dll";
    const std::filesystem::path staged_obj = stage_dir / "ext_unit.obj";
    const std::filesystem::path staged_implib = stage_dir / "ext_out.lib";
#elif defined(__APPLE__)
    const std::filesystem::path staged_bin = stage_dir / "libext_out.dylib";
#else
    const std::filesystem::path staged_bin = stage_dir / "libext_out.so";
#endif

    SubprocessRunResult run;
#if defined(_WIN32)
    if (res.toolchain.kind == "msvc_direct") {
        SubprocessRunOptions opts;
        opts.executable = res.toolchain.compiler_path;
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {
            "/nologo", "/std:c++20", "/O2", "/EHsc", "/utf-8", "/LD",
            "/Fo:" + staged_obj.string(),
            src_path.string(),
            "/Fe:" + staged_bin.string(),
            "/link", "/IMPLIB:" + staged_implib.string(),
        };
        run = RunSubprocessWithTimeout(opts);
    } else {
        const std::string inner =
            "call \"" + res.toolchain.env_script + "\" -arch=amd64 -host_arch=amd64 -no_logo >nul && "
            "cl.exe /nologo /std:c++20 /O2 /EHsc /utf-8 /LD "
            "\"/Fo:" + staged_obj.string() + "\" \"" + src_path.string() + "\" "
            "\"/Fe:" + staged_bin.string() + "\" /link \"/IMPLIB:" + staged_implib.string() + "\"";
        SubprocessRunOptions opts;
        opts.executable = "cmd.exe";
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {"/d", "/s", "/c", inner};
        run = RunSubprocessWithTimeout(opts);
    }
#else
    {
        SubprocessRunOptions opts;
        opts.executable = res.toolchain.compiler_path;
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {
            "-std=c++20", "-O2", "-shared", "-fPIC",
            src_path.string(), "-o", staged_bin.string(),
        };
        run = RunSubprocessWithTimeout(opts);
    }
#endif

    if (!run.launched || run.timed_out || run.exit_code != 0 || !std::filesystem::exists(staged_bin, ec)) {
        res.diagnostics = "compile_error: " + run.launch_error + "\n" + run.stdout_text + "\n" + run.stderr_text;
        std::filesystem::remove_all(stage_dir, ec);
        return res;
    }

    std::string bin_bytes;
    {
        std::ifstream ifs(staged_bin, std::ios::binary);
        if (!ifs) {
            std::filesystem::remove_all(stage_dir, ec);
            res.diagnostics = "compile_error: failed reading compiled shared binary";
            return res;
        }
        bin_bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    res.content_id = core::Sha256::HashPrefixedHex(bin_bytes);
    const std::string short_hash = res.content_id.size() >= 23u ? res.content_id.substr(7u, 16u) : "bin";
    const std::string safe_id = SanitizeIdent(model_id);
    const std::string ext = staged_bin.extension().string();
    const std::filesystem::path final_path = out_root / ("ext_" + safe_id + "_" + short_hash + ext);
    std::filesystem::copy_file(staged_bin, final_path, std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove_all(stage_dir, ec);
    if (ec) {
        res.diagnostics = "compile_error: failed publishing shared artifact: " + ec.message();
        return res;
    }
    res.output_path = final_path.string();
    res.ok = true;
    return res;
}

NativeCompiledArtifact NativeExtensionCompiler::CompileWorkerExecutable(
        std::string_view source_code,
        std::string_view output_dir,
        std::string_view model_id,
        uint64_t timeout_ms) {
    NativeCompiledArtifact res;
    res.format = "worker_exe";
    if (source_code.empty() || !core::IsValidPathString(output_dir)) {
        res.diagnostics = "compile_error: empty source or invalid output directory";
        return res;
    }
    std::string tc_err;
    if (!DetectHostCxxToolchain(res.toolchain, &tc_err)) {
        res.diagnostics = "compile_error: " + tc_err;
        return res;
    }

    const std::filesystem::path out_root = core::PlatformPath(output_dir);
    std::error_code ec;
    std::filesystem::create_directories(out_root, ec);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path stage_dir = out_root / ("_build_worker_" + std::to_string(stamp));
    std::filesystem::create_directories(stage_dir, ec);

    std::string cpp;
    cpp += "#include <algorithm>\n#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n#include <vector>\n";
    cpp += "#if defined(_WIN32)\n#ifndef WIN32_LEAN_AND_MEAN\n#define WIN32_LEAN_AND_MEAN\n#endif\n#ifndef NOMINMAX\n#define NOMINMAX\n#endif\n";
    cpp += "#include <windows.h>\n#include <fcntl.h>\n#include <io.h>\n";
    cpp += "#define WORLDLOOM_EXT_API extern \"C\"\n";
    cpp += "#else\n#include <errno.h>\n#include <unistd.h>\n#define WORLDLOOM_EXT_API extern \"C\"\n#endif\n\n";
    cpp += std::string(source_code);
    cpp += "\n";
    cpp += "static constexpr std::uint32_t WlMaxFrameBytes = " + std::to_string(kMaxWorkerFrameBytes) + "u;\n";
    cpp += R"WLW(
static bool WlReadExact(void* dst, std::size_t n) {
#if defined(_WIN32)
HANDLE h = ::GetStdHandle(STD_INPUT_HANDLE);
auto* p = static_cast<std::uint8_t*>(dst);
std::size_t got = 0;
while (got < n) {
    DWORD r = 0;
    if (!::ReadFile(h, p + got, static_cast<DWORD>((std::min<std::size_t>)(n - got, 65536u)), &r, nullptr) || r == 0) return false;
    got += r;
}
return true;
#else
auto* p = static_cast<std::uint8_t*>(dst);
std::size_t got = 0;
while (got < n) {
    const ssize_t r = ::read(STDIN_FILENO, p + got, n - got);
    if (r == 0) return false;
    if (r < 0) { if (errno == EINTR) continue; return false; }
    got += static_cast<std::size_t>(r);
}
return true;
#endif
}
static bool WlWriteAll(const void* src, std::size_t n) {
#if defined(_WIN32)
HANDLE h = ::GetStdHandle(STD_OUTPUT_HANDLE);
const auto* p = static_cast<const std::uint8_t*>(src);
std::size_t sent = 0;
while (sent < n) {
    DWORD w = 0;
    if (!::WriteFile(h, p + sent, static_cast<DWORD>((std::min<std::size_t>)(n - sent, 65536u)), &w, nullptr) || w == 0) return false;
    sent += w;
}
::FlushFileBuffers(h);
return true;
#else
const auto* p = static_cast<const std::uint8_t*>(src);
std::size_t sent = 0;
while (sent < n) {
    const ssize_t w = ::write(STDOUT_FILENO, p + sent, n - sent);
    if (w < 0) { if (errno == EINTR) continue; return false; }
    if (w == 0) return false;
    sent += static_cast<std::size_t>(w);
}
return true;
#endif
}
static std::int64_t WlIntegerField(const std::string& request, const char* field) {
    const std::string key = std::string("\"") + field + "\"";
    const auto name = request.find(key);
    if (name == std::string::npos) return 0;
    const auto colon = request.find(':', name + key.size());
    if (colon == std::string::npos) return 0;
    const auto first = request.find_first_not_of(" \t\r\n\"", colon + 1);
    return first == std::string::npos ? 0 : std::strtoll(request.c_str() + first, nullptr, 10);
}
int main() {
#if defined(_WIN32)
::_setmode(::_fileno(stdin), _O_BINARY);
::_setmode(::_fileno(stdout), _O_BINARY);
#endif
for (;;) {
    std::uint8_t hdr[8]{};
    if (!WlReadExact(hdr, 8u)) break;
    if (hdr[0] != 'W' || hdr[1] != 'L' || hdr[2] != 'W' || hdr[3] != '1') return 2;
    const std::uint32_t plen = static_cast<std::uint32_t>(hdr[4]) | (static_cast<std::uint32_t>(hdr[5]) << 8u) |
                               (static_cast<std::uint32_t>(hdr[6]) << 16u) | (static_cast<std::uint32_t>(hdr[7]) << 24u);
    if (plen > WlMaxFrameBytes) return 3;
    std::string req(plen, '\0');
    if (plen > 0 && !WlReadExact(req.data(), plen)) return 3;
    const bool shutdown = req.find("\"shutdown\"") != std::string::npos;
    std::string resp;
    if (shutdown) resp = "{\"ok\":true,\"op\":\"shutdown\"}";
    else if (req.find("\"query\"") != std::string::npos) {
        const auto result = worldloom_ext_query_i64(WlIntegerField(req, "x"), WlIntegerField(req, "entity_id"));
        resp = "{\"ok\":true,\"result\":" + std::to_string(result) + "}";
    } else resp = "{\"ok\":false,\"error\":\"unsupported worker operation\"}";
    const std::uint32_t rlen = static_cast<std::uint32_t>(resp.size());
    std::vector<std::uint8_t> frame{'W','L','W','1',
        static_cast<std::uint8_t>(rlen & 0xFFu), static_cast<std::uint8_t>((rlen >> 8u) & 0xFFu),
        static_cast<std::uint8_t>((rlen >> 16u) & 0xFFu), static_cast<std::uint8_t>((rlen >> 24u) & 0xFFu)};
    frame.insert(frame.end(), resp.begin(), resp.end());
    if (!WlWriteAll(frame.data(), frame.size())) return 4;
    if (shutdown) break;
}
return 0;
}
)WLW";

    const std::filesystem::path src_path = stage_dir / "ext_worker.cpp";
    {
        std::ofstream ofs(src_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            std::filesystem::remove_all(stage_dir, ec);
            res.diagnostics = "compile_error: failed writing worker source";
            return res;
        }
        ofs.write(cpp.data(), static_cast<std::streamsize>(cpp.size()));
    }

#if defined(_WIN32)
    const std::filesystem::path staged_bin = stage_dir / "ext_worker.exe";
    const std::filesystem::path staged_obj = stage_dir / "ext_worker.obj";
#else
    const std::filesystem::path staged_bin = stage_dir / "ext_worker";
#endif

    SubprocessRunResult run;
#if defined(_WIN32)
    if (res.toolchain.kind == "msvc_direct") {
        SubprocessRunOptions opts;
        opts.executable = res.toolchain.compiler_path;
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {
            "/nologo", "/std:c++20", "/O2", "/EHsc", "/utf-8",
            "/Fo:" + staged_obj.string(),
            src_path.string(),
            "/Fe:" + staged_bin.string(),
        };
        run = RunSubprocessWithTimeout(opts);
    } else {
        const std::string inner =
            "call \"" + res.toolchain.env_script + "\" -arch=amd64 -host_arch=amd64 -no_logo >nul && "
            "cl.exe /nologo /std:c++20 /O2 /EHsc /utf-8 "
            "\"/Fo:" + staged_obj.string() + "\" \"" + src_path.string() + "\" "
            "\"/Fe:" + staged_bin.string() + "\"";
        SubprocessRunOptions opts;
        opts.executable = "cmd.exe";
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {"/d", "/s", "/c", inner};
        run = RunSubprocessWithTimeout(opts);
    }
#else
    {
        SubprocessRunOptions opts;
        opts.executable = res.toolchain.compiler_path;
        opts.working_directory = stage_dir.string();
        opts.timeout_ms = timeout_ms;
        opts.args = {"-std=c++20", "-O2", src_path.string(), "-o", staged_bin.string()};
        run = RunSubprocessWithTimeout(opts);
    }
#endif

    if (!run.launched || run.timed_out || run.exit_code != 0 || !std::filesystem::exists(staged_bin, ec)) {
        res.diagnostics = "compile_error: " + run.launch_error + "\n" + run.stdout_text + "\n" + run.stderr_text;
        std::filesystem::remove_all(stage_dir, ec);
        return res;
    }

    std::string bin_bytes;
    {
        std::ifstream ifs(staged_bin, std::ios::binary);
        if (!ifs) {
            std::filesystem::remove_all(stage_dir, ec);
            res.diagnostics = "compile_error: failed reading compiled worker binary";
            return res;
        }
        bin_bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    }
    res.content_id = core::Sha256::HashPrefixedHex(bin_bytes);
    const std::string short_hash = res.content_id.size() >= 23u ? res.content_id.substr(7u, 16u) : "exe";
    const std::string safe_id = SanitizeIdent(model_id);
    const std::string ext = staged_bin.extension().string();
    const std::filesystem::path final_path = out_root / ("ext_worker_" + safe_id + "_" + short_hash + ext);
    std::filesystem::copy_file(staged_bin, final_path, std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove_all(stage_dir, ec);
    if (ec) {
        res.diagnostics = "compile_error: failed publishing worker executable: " + ec.message();
        return res;
    }
    res.output_path = final_path.string();
    res.ok = true;
    return res;
}

std::string NativeExtensionCompiler::TrimLine(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    const auto sub = s.substr(a, b - a);
    const auto nl = sub.find_first_of("\r\n");
    return std::string(nl == std::string_view::npos ? sub : sub.substr(0, nl));
}

std::string NativeExtensionCompiler::SanitizeIdent(std::string_view id) {
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') out.push_back(c);
        else out.push_back('_');
    }
    return out.empty() ? "ext" : out;
}

std::optional<std::string> NativeExtensionCompiler::ReadEnvVar(const char* name) {
#if defined(_WIN32)
    char* buf = nullptr;
    size_t len = 0;
    if (::_dupenv_s(&buf, &len, name) != 0 || buf == nullptr) return std::nullopt;
    std::string val(buf);
    std::free(buf);
    return val;
#else
    const char* v = std::getenv(name);
    return v ? std::optional<std::string>(v) : std::nullopt;
#endif
}

std::optional<std::string> NativeExtensionCompiler::FindExecutableOnPath(std::string_view exe) {
    std::error_code ec;
    const std::filesystem::path p = core::PlatformPath(exe);
    if (p.has_parent_path()) {
        if (std::filesystem::is_regular_file(p, ec)) return p.string();
        return std::nullopt;
    }
    const auto path_env_opt = ReadEnvVar("PATH");
    if (!path_env_opt) return std::nullopt;
#if defined(_WIN32)
    const char sep = ';';
#else
    const char sep = ':';
#endif
    std::string_view pv(*path_env_opt);
    size_t pos = 0;
    while (pos <= pv.size()) {
        const size_t next = pv.find(sep, pos);
        const auto dir = pv.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
        if (!dir.empty()) {
            const auto cand = core::PlatformPath(dir) / p;
            if (std::filesystem::is_regular_file(cand, ec)) return cand.string();
        }
        if (next == std::string_view::npos) break;
        pos = next + 1u;
    }
    return std::nullopt;
}

} // namespace worldloom::package
