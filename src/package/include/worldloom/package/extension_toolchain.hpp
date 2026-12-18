#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/platform_paths.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/package/native_extensions.hpp>
#include <worldloom/package/layered_vfs.hpp>
#include <worldloom/package/world_package_release.hpp>
#include <worldloom/package/native_model_definition.hpp>
#include <worldloom/package/process_worker_sandbox.hpp>
#include <worldloom/package/semver_resolver.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>
#include <worldloom/package/world_package_lock.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace worldloom::package {

// C ABI patch record for dynamically loaded native extension drivers.
struct WorldLoomExtPatchC {
    uint64_t entity_id{0};
    uint32_t field_id{0};
    uint8_t op{0};
    double f64_val{0.0};
    uint64_t u64_val{0};
    uint8_t is_real{0};
};

using ExtQueryI64Fn = int64_t (*)(int64_t, int64_t);
using ExtStepDriverFn = int32_t (*)(uint64_t, WorldLoomExtPatchC*, uint32_t, uint32_t*);

// RAII wrapper for OS shared library loading (.dll / .so / .dylib).
class DynamicLibraryHandle {
public:
    DynamicLibraryHandle() = default;
    ~DynamicLibraryHandle() { Close(); }

    DynamicLibraryHandle(const DynamicLibraryHandle&) = delete;
    DynamicLibraryHandle& operator=(const DynamicLibraryHandle&) = delete;

    DynamicLibraryHandle(DynamicLibraryHandle&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)),
          path_(std::move(other.path_)) {}

    DynamicLibraryHandle& operator=(DynamicLibraryHandle&& other) noexcept {
        if (this == &other) return *this;
        Close();
        handle_ = std::exchange(other.handle_, nullptr);
        path_ = std::move(other.path_);
        return *this;
    }

    [[nodiscard]] bool Open(std::string_view file_path, std::string* out_error = nullptr);
    void Close() noexcept;

    [[nodiscard]] bool IsLoaded() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] const std::string& Path() const noexcept { return path_; }

    [[nodiscard]] void* GetRawSymbol(const char* symbol_name) const noexcept;

    template <typename FnPtr>
    [[nodiscard]] FnPtr GetSymbol(const char* symbol_name) const noexcept {
        return reinterpret_cast<FnPtr>(GetRawSymbol(symbol_name));
    }

private:
    void* handle_{nullptr};
    std::string path_{};
};

// IWorldDriver backed by a dynamically loaded OS shared library with lifetime tied to DynamicLibraryHandle.
class NativeSharedDriver final : public driver::IWorldDriver {
public:
    NativeSharedDriver(
        std::shared_ptr<DynamicLibraryHandle> library,
        std::string driver_name = "native_shared_driver",
        std::string step_symbol = "worldloom_ext_step"
    );

    [[nodiscard]] ErrorCode Initialize(const driver::WorldDriverInitParams& params) noexcept override;

    [[nodiscard]] ErrorCode Step(
        const driver::WorldDriverContext& ctx,
        driver::WorldPatchBatch& out_patches
    ) noexcept override;

    [[nodiscard]] ErrorCode Shutdown() noexcept override;

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return driver_name_; }
    [[nodiscard]] std::shared_ptr<DynamicLibraryHandle> Library() const noexcept { return library_; }

private:
    std::shared_ptr<DynamicLibraryHandle> library_;
    std::string driver_name_;
    std::string step_symbol_;
    std::string capability_key_{};
    u32 priority_{100};
    ExtStepDriverFn step_fn_{nullptr};
    bool initialized_{false};
};

// Wraps a compiled native shared library or Wasm module as a formal kernel::DefinitionCatalog NativeModelProvider.
[[nodiscard]] inline NativeModelProvider BuildNativeModelProviderFromQuery(
    kernel::ResourceRef model_res,
    NativeModelDescriptor desc,
    std::function<int64_t(int64_t, int64_t)> query_eval,
    std::function<bool(const kernel::WorldSnapshot&,kernel::PersistentIdentity,
                       std::int64_t&,std::int64_t&,std::string&)> arguments = {}
) {
    NativeModelProvider provider;
    auto contract_copy = desc.contract;
    provider.resource = std::move(model_res);
    provider.descriptor = std::move(desc);
    provider.instantiate = [query_eval = std::move(query_eval), arguments=std::move(arguments), contract_copy = std::move(contract_copy)](
        const core::Value&,
        const std::vector<NativeFieldBinding>&,
        WorldModelDefinition& out_def,
        std::string* out_diag
    ) -> core::ErrorCode {
        if (!query_eval) {
            if (out_diag) *out_diag = "Missing native extension evaluator";
            return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        }
        if (!contract_copy.rule_sources.empty()) {
            if (out_diag) *out_diag="A native query may not claim mutation rules";
            return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        }
        out_def = WorldModelDefinition{};
        out_def.contract = contract_copy;
        out_def.bind = [](kernel::WorldRuntime&,std::string*) {return core::ErrorCode::SUCCESS;};
        out_def.validate_checkpoint = [](const kernel::WorldCheckpoint&, std::string*) -> core::ErrorCode {
            return core::ErrorCode::SUCCESS;
        };
        out_def.query = [query_eval,arguments,source=contract_copy.key.id](const kernel::WorldSnapshot& snap,
                kernel::PersistentIdentity subject,std::string_view,WorldModelQueryResult* out,std::string* error) {
            auto x=static_cast<std::int64_t>(snap.revision),y=static_cast<std::int64_t>(subject.value);
            std::string message;
            if (arguments && !arguments(snap,subject,x,y,message)) {
                if (error) *error=std::move(message);
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            out->value=kernel::PropertyValue(query_eval(x,y));
            out->knowledge = WorldModelKnowledge::KNOWN;
            out->source = source;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.next_boundary = [](const kernel::WorldRuntime&, kernel::WorldTime,
                std::optional<kernel::WorldTime>* out, std::string*) {
            *out = std::nullopt;
            return core::ErrorCode::SUCCESS;
        };
        out_def.evolution.process_due = [](kernel::WorldRuntime&, kernel::WorldTime, std::string*) { return core::ErrorCode::SUCCESS; };
        out_def.evolution.complete_actions = out_def.evolution.process_due;
        return core::ErrorCode::SUCCESS;
    };
    return provider;
}

// ============================================================================
// ExtensionWasmCompiler: C-subset -> WebAssembly 1.0 MVP binary compiler
// ============================================================================

struct WasmCompileResult {
    bool ok{false};
    std::vector<uint8_t> wasm_bytes{};
    std::string content_id{};
    std::vector<std::string> exported_functions{};
    std::string diagnostics{};
};

namespace wasm_cc_detail {

enum class TokKind {
    END, IDENT, NUMBER,
    KW_INT, KW_I64, KW_IF, KW_ELSE, KW_WHILE, KW_RETURN, KW_VOID,
    LPAREN, RPAREN, LBRACE, RBRACE, COMMA, SEMI, QUESTION, COLON,
    ASSIGN, PLUS, MINUS, STAR, SLASH, PERCENT,
    AMP, PIPE, CARET, TILDE, BANG,
    AMPAMP, PIPEPIPE, EQ, NE, LT, LE, GT, GE, SHL, SHR,
    INVALID
};

struct Token {
    TokKind kind{TokKind::END};
    std::string text{};
    int64_t num_val{0};
};

[[nodiscard]] inline bool TokenizeCSubset(std::string_view src, std::vector<Token>& out, std::string& err) {
    out.clear();
    size_t i = 0;
    const size_t n = src.size();
    while (i < n) {
        const char c = src[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            if (i + 1 >= n) { err = "compile_error: unterminated block comment"; return false; }
            i += 2;
            continue;
        }
        if (c == '#') {
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            size_t start = i;
            if (c == '0' && i + 1 < n && (src[i + 1] == 'x' || src[i + 1] == 'X')) {
                i += 2;
                while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) ++i;
            } else {
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
            }
            if (i < n && (src[i] == 'u' || src[i] == 'U' || src[i] == 'l' || src[i] == 'L')) {
                while (i < n && (src[i] == 'u' || src[i] == 'U' || src[i] == 'l' || src[i] == 'L')) ++i;
            }
            std::string sub(src.substr(start, i - start));
            try {
                const int64_t v = std::stoll(sub, nullptr, 0);
                out.push_back(Token{TokKind::NUMBER, std::move(sub), v});
            } catch (...) {
                err = "compile_error: invalid integer literal " + sub;
                return false;
            }
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            size_t start = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) ++i;
            std::string id(src.substr(start, i - start));
            TokKind k = TokKind::IDENT;
            if (id == "int" || id == "int32_t" || id == "i32") k = TokKind::KW_INT;
            else if (id == "int64_t" || id == "i64" || id == "long") k = TokKind::KW_I64;
            else if (id == "void") k = TokKind::KW_VOID;
            else if (id == "if") k = TokKind::KW_IF;
            else if (id == "else") k = TokKind::KW_ELSE;
            else if (id == "while") k = TokKind::KW_WHILE;
            else if (id == "return") k = TokKind::KW_RETURN;
            out.push_back(Token{k, std::move(id), 0});
            continue;
        }
        auto match2 = [&](char a, char b, TokKind k) -> bool {
            if (c == a && i + 1 < n && src[i + 1] == b) {
                out.push_back(Token{k, std::string(src.substr(i, 2)), 0});
                i += 2;
                return true;
            }
            return false;
        };
        if (match2('&', '&', TokKind::AMPAMP) || match2('|', '|', TokKind::PIPEPIPE) ||
            match2('=', '=', TokKind::EQ) || match2('!', '=', TokKind::NE) ||
            match2('<', '=', TokKind::LE) || match2('>', '=', TokKind::GE) ||
            match2('<', '<', TokKind::SHL) || match2('>', '>', TokKind::SHR)) {
            continue;
        }
        TokKind single = TokKind::INVALID;
        switch (c) {
            case '(': single = TokKind::LPAREN; break;
            case ')': single = TokKind::RPAREN; break;
            case '{': single = TokKind::LBRACE; break;
            case '}': single = TokKind::RBRACE; break;
            case ',': single = TokKind::COMMA; break;
            case ';': single = TokKind::SEMI; break;
            case '?': single = TokKind::QUESTION; break;
            case ':': single = TokKind::COLON; break;
            case '=': single = TokKind::ASSIGN; break;
            case '<': single = TokKind::LT; break;
            case '>': single = TokKind::GT; break;
            case '+': single = TokKind::PLUS; break;
            case '-': single = TokKind::MINUS; break;
            case '*': single = TokKind::STAR; break;
            case '/': single = TokKind::SLASH; break;
            case '%': single = TokKind::PERCENT; break;
            case '&': single = TokKind::AMP; break;
            case '|': single = TokKind::PIPE; break;
            case '^': single = TokKind::CARET; break;
            case '~': single = TokKind::TILDE; break;
            case '!': single = TokKind::BANG; break;
            default: break;
        }
        if (single == TokKind::INVALID) {
            err = std::string("compile_error: unexpected character '") + c + "'";
            return false;
        }
        out.push_back(Token{single, std::string(1, c), 0});
        ++i;
    }
    out.push_back(Token{TokKind::END, {}, 0});
    return true;
}

class CompilerParser {
public:
    explicit CompilerParser(std::vector<Token> toks) : toks_(std::move(toks)) {}

    [[nodiscard]] bool CompileAll(WasmCompileResult& res) {
        builder_.SetMemory(1u, kMaxWasmPagesAllowed, true, "memory");

        // Pre-scan for host imports needed
        for (const auto& t : toks_) {
            if (t.kind == TokKind::IDENT && t.text == "host_emit_field_patch" && !has_emit_patch_import_) {
                imp_emit_patch_ = builder_.AddImportFunc(
                    "worldloom", "host_emit_field_patch",
                    {WasmValType::I64, WasmValType::I32, WasmValType::I32, WasmValType::I64},
                    {WasmValType::I32});
                has_emit_patch_import_ = true;
            } else if (t.kind == TokKind::IDENT && t.text == "host_get_world_tick" && !has_tick_import_) {
                imp_get_tick_ = builder_.AddImportFunc(
                    "worldloom", "host_get_world_tick", {}, {WasmValType::I64});
                has_tick_import_ = true;
            }
        }

        if (Peek().kind == TokKind::END) {
            res.diagnostics = "compile_error: empty extension source";
            return false;
        }

        while (Peek().kind != TokKind::END) {
            if (!ParseFunction(res)) return false;
        }
        if (func_indices_.empty()) {
            res.diagnostics = "compile_error: no exported function found";
            return false;
        }
        res.wasm_bytes = builder_.Build();
        WasmBytecodeModule decoded;
        std::string vdiag;
        if (!WasmBytecodeModule::Decode(res.wasm_bytes, decoded, &vdiag)) {
            res.diagnostics = "compile_error: internal bytecode validation failed: " + vdiag;
            return false;
        }
        res.content_id = core::Sha256::HashPrefixedHex(
            std::string_view(reinterpret_cast<const char*>(res.wasm_bytes.data()), res.wasm_bytes.size()));
        res.ok = true;
        return true;
    }

private:
    struct CodeEmit {
        std::vector<uint8_t> code{};
        std::vector<WasmValType> locals{};
        std::map<std::string, uint32_t> var_slots{};
        std::map<std::string, WasmValType> var_types{};
    };

    const Token& Peek(size_t offset = 0) const {
        const size_t idx = (std::min)(pos_ + offset, toks_.size() - 1u);
        return toks_[idx];
    }
    const Token& Advance() {
        const Token& cur = Peek();
        if (pos_ + 1u < toks_.size()) ++pos_;
        return cur;
    }
    bool Match(TokKind k) {
        if (Peek().kind == k) { Advance(); return true; }
        return false;
    }
    bool Expect(TokKind k, std::string_view msg, WasmCompileResult& res) {
        if (Match(k)) return true;
        res.diagnostics = "compile_error: " + std::string(msg) + " near '" + Peek().text + "'";
        return false;
    }

    static WasmValType ParseTypeToken(TokKind k) {
        return k == TokKind::KW_I64 ? WasmValType::I64 : WasmValType::I32;
    }

    static bool IsTypeTok(TokKind k) {
        return k == TokKind::KW_INT || k == TokKind::KW_I64 || k == TokKind::KW_VOID;
    }

    static void EmitI32(std::vector<uint8_t>& c, int32_t v) {
        c.push_back(0x41u);
        wasm_vm_detail::AppendS32Leb(c, v);
    }

    static void EmitLocalGet(std::vector<uint8_t>& c, uint32_t idx) {
        c.push_back(0x20u);
        wasm_vm_detail::AppendU32Leb(c, idx);
    }

    static void EmitLocalSet(std::vector<uint8_t>& c, uint32_t idx) {
        c.push_back(0x21u);
        wasm_vm_detail::AppendU32Leb(c, idx);
    }

    bool ParseFunction(WasmCompileResult& res) {
        if (!IsTypeTok(Peek().kind)) {
            res.diagnostics = "compile_error: expected return type before '" + Peek().text + "'";
            return false;
        }
        const TokKind ret_tok = Advance().kind;
        const bool is_void = (ret_tok == TokKind::KW_VOID);
        const WasmValType ret_type = ParseTypeToken(ret_tok);

        if (Peek().kind != TokKind::IDENT) {
            res.diagnostics = "compile_error: expected function identifier";
            return false;
        }
        const std::string fn_name = Advance().text;
        if (!Expect(TokKind::LPAREN, "expected '('", res)) return false;

        std::vector<WasmValType> params;
        CodeEmit ce;
        if (!Match(TokKind::RPAREN)) {
            for (;;) {
                if (Peek().kind != TokKind::KW_INT && Peek().kind != TokKind::KW_I64) {
                    res.diagnostics = "compile_error: expected parameter type";
                    return false;
                }
                const WasmValType ptype = ParseTypeToken(Advance().kind);
                if (Peek().kind != TokKind::IDENT) {
                    res.diagnostics = "compile_error: expected parameter name";
                    return false;
                }
                const std::string pname = Advance().text;
                const uint32_t slot = static_cast<uint32_t>(params.size());
                params.push_back(ptype);
                ce.var_slots[pname] = slot;
                ce.var_types[pname] = ptype;
                if (Match(TokKind::COMMA)) continue;
                if (!Expect(TokKind::RPAREN, "expected ')'", res)) return false;
                break;
            }
        }
        if (!Expect(TokKind::LBRACE, "expected '{'", res)) return false;
        while (Peek().kind != TokKind::RBRACE && Peek().kind != TokKind::END) {
            if (!ParseStmt(ce, is_void, ret_type, res)) return false;
        }
        if (!Expect(TokKind::RBRACE, "expected '}'", res)) return false;
        if (!is_void) {
            EmitI32(ce.code, 0);
            if (ret_type == WasmValType::I64) ce.code.push_back(0xACu); // i64.extend_i32_s fallback return
        }
        ce.code.push_back(0x0Bu);

        std::vector<WasmValType> rets;
        if (!is_void) rets.push_back(ret_type);
        const uint32_t def_idx = builder_.AddFunction(
            std::move(params), std::move(rets), std::move(ce.locals), std::move(ce.code), fn_name);
        func_indices_[fn_name] = builder_.ImportedFuncCount() + def_idx;
        res.exported_functions.push_back(fn_name);
        return true;
    }

    bool ParseBlockOrStmt(CodeEmit& ce, bool is_void, WasmValType ret_type, WasmCompileResult& res) {
        if (Match(TokKind::LBRACE)) {
            while (Peek().kind != TokKind::RBRACE && Peek().kind != TokKind::END) {
                if (!ParseStmt(ce, is_void, ret_type, res)) return false;
            }
            return Expect(TokKind::RBRACE, "expected '}'", res);
        }
        return ParseStmt(ce, is_void, ret_type, res);
    }

    bool ParseStmt(CodeEmit& ce, bool is_void, WasmValType ret_type, WasmCompileResult& res) {
        if (Match(TokKind::KW_RETURN)) {
            if (is_void) {
                if (!Expect(TokKind::SEMI, "expected ';' after void return", res)) return false;
                ce.code.push_back(0x0Fu);
                return true;
            }
            WasmValType et{};
            if (!ParseExpr(ce, et, res)) return false;
            CoerceType(ce, et, ret_type);
            if (!Expect(TokKind::SEMI, "expected ';'", res)) return false;
            ce.code.push_back(0x0Fu);
            return true;
        }
        if (Peek().kind == TokKind::KW_INT || Peek().kind == TokKind::KW_I64) {
            const WasmValType vt = ParseTypeToken(Advance().kind);
            if (Peek().kind != TokKind::IDENT) {
                res.diagnostics = "compile_error: expected local variable name";
                return false;
            }
            const std::string vname = Advance().text;
            const uint32_t slot = static_cast<uint32_t>(ce.var_slots.size());
            ce.locals.push_back(vt);
            ce.var_slots[vname] = slot;
            ce.var_types[vname] = vt;
            if (Match(TokKind::ASSIGN)) {
                WasmValType et{};
                if (!ParseExpr(ce, et, res)) return false;
                CoerceType(ce, et, vt);
                EmitLocalSet(ce.code, slot);
            }
            return Expect(TokKind::SEMI, "expected ';' after declaration", res);
        }
        if (Match(TokKind::KW_IF)) {
            if (!Expect(TokKind::LPAREN, "expected '(' after if", res)) return false;
            WasmValType ct{};
            if (!ParseExpr(ce, ct, res)) return false;
            CoerceType(ce, ct, WasmValType::I32);
            if (!Expect(TokKind::RPAREN, "expected ')' after if condition", res)) return false;
            ce.code.push_back(0x04u);
            ce.code.push_back(0x40u); // void block
            if (!ParseBlockOrStmt(ce, is_void, ret_type, res)) return false;
            if (Match(TokKind::KW_ELSE)) {
                ce.code.push_back(0x05u);
                if (!ParseBlockOrStmt(ce, is_void, ret_type, res)) return false;
            }
            ce.code.push_back(0x0Bu);
            return true;
        }
        if (Match(TokKind::KW_WHILE)) {
            if (!Expect(TokKind::LPAREN, "expected '(' after while", res)) return false;
            ce.code.push_back(0x02u); ce.code.push_back(0x40u); // block {
            ce.code.push_back(0x03u); ce.code.push_back(0x40u); //   loop {
            WasmValType ct{};
            if (!ParseExpr(ce, ct, res)) return false;
            CoerceType(ce, ct, WasmValType::I32);
            ce.code.push_back(0x45u); // i32.eqz
            ce.code.push_back(0x0Du); wasm_vm_detail::AppendU32Leb(ce.code, 1u); // br_if block end
            if (!Expect(TokKind::RPAREN, "expected ')' after while condition", res)) return false;
            if (!ParseBlockOrStmt(ce, is_void, ret_type, res)) return false;
            ce.code.push_back(0x0Cu); wasm_vm_detail::AppendU32Leb(ce.code, 0u); // br loop start
            ce.code.push_back(0x0Bu); // end loop
            ce.code.push_back(0x0Bu); // end block
            return true;
        }
        if (Peek().kind == TokKind::IDENT && Peek(1).kind == TokKind::ASSIGN) {
            const std::string vname = Advance().text;
            Advance();
            const auto it = ce.var_slots.find(vname);
            if (it == ce.var_slots.end()) {
                res.diagnostics = "compile_error: undeclared identifier '" + vname + "'";
                return false;
            }
            WasmValType et{};
            if (!ParseExpr(ce, et, res)) return false;
            CoerceType(ce, et, ce.var_types[vname]);
            EmitLocalSet(ce.code, it->second);
            return Expect(TokKind::SEMI, "expected ';'", res);
        }
        // Expression statement (e.g. host call)
        WasmValType et{};
        if (!ParseExpr(ce, et, res)) return false;
        ce.code.push_back(0x1Au); // drop
        return Expect(TokKind::SEMI, "expected ';'", res);
    }

    static void CoerceType(CodeEmit& ce, WasmValType from, WasmValType to) {
        if (from == to) return;
        if (from == WasmValType::I32 && to == WasmValType::I64) ce.code.push_back(0xACu);
        else if (from == WasmValType::I64 && to == WasmValType::I32) ce.code.push_back(0xA7u);
    }

    bool ParseExpr(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        return ParseTernary(ce, out_t, res);
    }

    bool ParseTernary(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseLogOr(ce, out_t, res)) return false;
        if (!Match(TokKind::QUESTION)) return true;
        CoerceType(ce, out_t, WasmValType::I32);
        ce.code.push_back(0x04u); ce.code.push_back(0x7Fu); // if (result i32)
        WasmValType t1{}, t2{};
        if (!ParseExpr(ce, t1, res)) return false;
        CoerceType(ce, t1, WasmValType::I32);
        if (!Expect(TokKind::COLON, "expected ':' in ternary", res)) return false;
        ce.code.push_back(0x05u);
        if (!ParseTernary(ce, t2, res)) return false;
        CoerceType(ce, t2, WasmValType::I32);
        ce.code.push_back(0x0Bu);
        out_t = WasmValType::I32;
        return true;
    }

    bool ParseLogOr(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseLogAnd(ce, out_t, res)) return false;
        while (Match(TokKind::PIPEPIPE)) {
            CoerceType(ce, out_t, WasmValType::I32);
            ce.code.push_back(0x41u); ce.code.push_back(0x00u); ce.code.push_back(0x47u); // != 0
            WasmValType rhs{};
            if (!ParseLogAnd(ce, rhs, res)) return false;
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(0x41u); ce.code.push_back(0x00u); ce.code.push_back(0x47u); // != 0
            ce.code.push_back(0x72u); // i32.or
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseLogAnd(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseBitOr(ce, out_t, res)) return false;
        while (Match(TokKind::AMPAMP)) {
            CoerceType(ce, out_t, WasmValType::I32);
            ce.code.push_back(0x41u); ce.code.push_back(0x00u); ce.code.push_back(0x47u);
            WasmValType rhs{};
            if (!ParseBitOr(ce, rhs, res)) return false;
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(0x41u); ce.code.push_back(0x00u); ce.code.push_back(0x47u);
            ce.code.push_back(0x71u); // i32.and
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseBitOr(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseBitXor(ce, out_t, res)) return false;
        while (Match(TokKind::PIPE)) {
            WasmValType rhs{};
            if (!ParseBitXor(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(0x72u);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseBitXor(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseBitAnd(ce, out_t, res)) return false;
        while (Match(TokKind::CARET)) {
            WasmValType rhs{};
            if (!ParseBitAnd(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(0x73u);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseBitAnd(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseEquality(ce, out_t, res)) return false;
        while (Match(TokKind::AMP)) {
            WasmValType rhs{};
            if (!ParseEquality(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(0x71u);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseEquality(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseRelational(ce, out_t, res)) return false;
        while (Peek().kind == TokKind::EQ || Peek().kind == TokKind::NE) {
            const TokKind op = Advance().kind;
            WasmValType rhs{};
            if (!ParseRelational(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(op == TokKind::EQ ? 0x46u : 0x47u);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseRelational(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseShift(ce, out_t, res)) return false;
        while (Peek().kind == TokKind::LT || Peek().kind == TokKind::LE ||
               Peek().kind == TokKind::GT || Peek().kind == TokKind::GE) {
            const TokKind op = Advance().kind;
            WasmValType rhs{};
            if (!ParseShift(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(op == TokKind::LT ? 0x48u :
                              op == TokKind::GT ? 0x4Au :
                              op == TokKind::LE ? 0x4Cu : 0x4Eu);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseShift(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseAdditive(ce, out_t, res)) return false;
        while (Peek().kind == TokKind::SHL || Peek().kind == TokKind::SHR) {
            const TokKind op = Advance().kind;
            WasmValType rhs{};
            if (!ParseAdditive(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(op == TokKind::SHL ? 0x74u : 0x75u);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseAdditive(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseMultiplicative(ce, out_t, res)) return false;
        while (Peek().kind == TokKind::PLUS || Peek().kind == TokKind::MINUS) {
            const TokKind op = Advance().kind;
            WasmValType rhs{};
            if (!ParseMultiplicative(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(op == TokKind::PLUS ? 0x6Au : 0x6Bu);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseMultiplicative(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (!ParseUnary(ce, out_t, res)) return false;
        while (Peek().kind == TokKind::STAR || Peek().kind == TokKind::SLASH || Peek().kind == TokKind::PERCENT) {
            const TokKind op = Advance().kind;
            WasmValType rhs{};
            if (!ParseUnary(ce, rhs, res)) return false;
            CoerceType(ce, out_t, WasmValType::I32);
            CoerceType(ce, rhs, WasmValType::I32);
            ce.code.push_back(op == TokKind::STAR ? 0x6Cu : op == TokKind::SLASH ? 0x6Du : 0x6Fu);
            out_t = WasmValType::I32;
        }
        return true;
    }

    bool ParseUnary(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (Match(TokKind::PLUS)) return ParseUnary(ce, out_t, res);
        if (Match(TokKind::MINUS)) {
            EmitI32(ce.code, 0);
            WasmValType inner{};
            if (!ParseUnary(ce, inner, res)) return false;
            CoerceType(ce, inner, WasmValType::I32);
            ce.code.push_back(0x6Bu); // 0 - x
            out_t = WasmValType::I32;
            return true;
        }
        if (Match(TokKind::BANG)) {
            WasmValType inner{};
            if (!ParseUnary(ce, inner, res)) return false;
            CoerceType(ce, inner, WasmValType::I32);
            ce.code.push_back(0x45u); // i32.eqz
            out_t = WasmValType::I32;
            return true;
        }
        if (Match(TokKind::TILDE)) {
            WasmValType inner{};
            if (!ParseUnary(ce, inner, res)) return false;
            CoerceType(ce, inner, WasmValType::I32);
            EmitI32(ce.code, -1);
            ce.code.push_back(0x73u); // x ^ -1
            out_t = WasmValType::I32;
            return true;
        }
        return ParsePrimary(ce, out_t, res);
    }

    bool ParsePrimary(CodeEmit& ce, WasmValType& out_t, WasmCompileResult& res) {
        if (Peek().kind == TokKind::NUMBER) {
            const int64_t val = Advance().num_val;
            EmitI32(ce.code, static_cast<int32_t>(val));
            out_t = WasmValType::I32;
            return true;
        }
        if (Match(TokKind::LPAREN)) {
            if (!ParseExpr(ce, out_t, res)) return false;
            return Expect(TokKind::RPAREN, "expected ')'", res);
        }
        if (Peek().kind == TokKind::IDENT) {
            const std::string name = Advance().text;
            if (Match(TokKind::LPAREN)) {
                const bool is_emit_patch = (name == "host_emit_field_patch");
                std::vector<WasmValType> arg_types;
                if (!Match(TokKind::RPAREN)) {
                    for (;;) {
                        WasmValType at{};
                        if (!ParseExpr(ce, at, res)) return false;
                        if (is_emit_patch) {
                            const size_t idx = arg_types.size();
                            const WasmValType want = (idx == 0u || idx == 3u) ? WasmValType::I64 : WasmValType::I32;
                            CoerceType(ce, at, want);
                            at = want;
                        }
                        arg_types.push_back(at);
                        if (Match(TokKind::COMMA)) continue;
                        if (!Expect(TokKind::RPAREN, "expected ')' in call", res)) return false;
                        break;
                    }
                }
                if (is_emit_patch) {
                    if (arg_types.size() != 4u) {
                        res.diagnostics = "compile_error: host_emit_field_patch expects 4 arguments";
                        return false;
                    }
                    ce.code.push_back(0x10u);
                    wasm_vm_detail::AppendU32Leb(ce.code, imp_emit_patch_);
                    out_t = WasmValType::I32;
                    return true;
                }
                if (name == "host_get_world_tick") {
                    ce.code.push_back(0x10u);
                    wasm_vm_detail::AppendU32Leb(ce.code, imp_get_tick_);
                    out_t = WasmValType::I64;
                    return true;
                }
                const auto fit = func_indices_.find(name);
                if (fit == func_indices_.end()) {
                    res.diagnostics = "compile_error: unknown function '" + name + "'";
                    return false;
                }
                ce.code.push_back(0x10u);
                wasm_vm_detail::AppendU32Leb(ce.code, fit->second);
                out_t = WasmValType::I32;
                return true;
            }
            const auto vit = ce.var_slots.find(name);
            if (vit == ce.var_slots.end()) {
                res.diagnostics = "compile_error: undeclared identifier '" + name + "'";
                return false;
            }
            EmitLocalGet(ce.code, vit->second);
            out_t = ce.var_types[name];
            return true;
        }
        res.diagnostics = "compile_error: unexpected token '" + Peek().text + "'";
        return false;
    }

    std::vector<Token> toks_;
    size_t pos_{0};
    WasmBinaryBuilder builder_{};
    std::map<std::string, uint32_t> func_indices_{};
    bool has_emit_patch_import_{false};
    uint32_t imp_emit_patch_{0};
    bool has_tick_import_{false};
    uint32_t imp_get_tick_{0};
};

} // namespace wasm_cc_detail

class ExtensionWasmCompiler {
public:
    [[nodiscard]] static WasmCompileResult CompileToWasm(std::string_view source_code);
};

// ============================================================================
// NativeExtensionCompiler: Host C++20 Compiler Toolchain (.dll/.so & worker .exe)
// ============================================================================

struct HostCxxToolchainInfo {
    bool available{false};
    std::string kind{};          // "msvc_direct", "msvc_vsdevcmd", "posix_cxx"
    std::string compiler_path{}; // cl.exe or clang++/g++
    std::string env_script{};    // VsDevCmd.bat path on Windows if needed
};

struct NativeCompiledArtifact {
    bool ok{false};
    std::string format{};       // "native_shared" | "worker_exe"
    std::string output_path{};
    std::string content_id{};   // "sha256:..."
    std::string diagnostics{};
    HostCxxToolchainInfo toolchain{};
};

class NativeExtensionCompiler {
public:
    [[nodiscard]] static bool DetectHostCxxToolchain(
        HostCxxToolchainInfo& out,
        std::string* diag = nullptr
    );

    [[nodiscard]] static NativeCompiledArtifact CompileSharedLibrary(
        std::string_view source_code,
        std::string_view output_dir,
        std::string_view model_id,
        uint64_t timeout_ms = 60000ULL
    );

    [[nodiscard]] static NativeCompiledArtifact CompileWorkerExecutable(
        std::string_view source_code,
        std::string_view output_dir,
        std::string_view model_id,
        uint64_t timeout_ms = 60000ULL
    );

private:
    [[nodiscard]] static std::string TrimLine(std::string_view s);

    [[nodiscard]] static std::string SanitizeIdent(std::string_view id);

    [[nodiscard]] static std::optional<std::string> ReadEnvVar(const char* name);

    [[nodiscard]] static std::optional<std::string> FindExecutableOnPath(std::string_view exe);
};

// ============================================================================
// WorldPackageLoader: Unified Pure-Data Bundle, Lock, VFS & L3 Extension Loader
// ============================================================================

// C ABI entry point for optional L3 native shared library package providers.
struct WorldLoomPackageProviderRegistryC {
    std::uint32_t abi_version{1};
    void* host_context{nullptr};
    std::int32_t (*register_query_provider)(
        void* host_context,
        const char* capability_id,
        const char* model_id,
        std::uint64_t version,
        ExtQueryI64Fn query_fn
    ){nullptr};
};

using WorldLoomRegisterPackageProvidersV1Fn = std::int32_t (*)(WorldLoomPackageProviderRegistryC*);

struct PackageDependencySpec {
    std::string package_id{};
    std::string version_constraint{"^1.0.0"};
    std::string content_digest{};
    ConstraintOp op{ConstraintOp::OP_CARET};
    SemVerVersionPOD version{1, 0, 0};
};

[[nodiscard]] inline std::string PackageExecutionPlatform() {
#if defined(_WIN32)
    std::string system_name="windows";
#elif defined(__linux__)
    std::string system_name="linux";
#elif defined(__APPLE__)
    std::string system_name="darwin";
#else
    std::string system_name="other";
#endif
#if defined(_M_ARM64) || defined(__aarch64__)
    return system_name+"-arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    return system_name+"-x64";
#elif defined(_M_IX86) || defined(__i386__)
    return system_name+"-x86";
#else
    return system_name+"-other";
#endif
}

struct ModelFrame;

struct PackageExternalModelSpec {
    std::string capability_id{};
    std::string model_id{};
    std::string kind{}; // "wasm" | "worker" | "native_shared"
    std::string relative_path{};
    std::string export_symbol{"worldloom_ext_query_i64"};
    std::uint64_t fuel_budget{kDefaultFuelBudgetPerTick};
    std::string platform{};
    std::uint64_t rule_id{};
    std::uint64_t every{},offset{};
    std::shared_ptr<const ModelFrame> frame;
    core::Value action;
};

struct PackageLockFileEntry {
    std::string relative_path{};
    std::uint64_t byte_length{0};
    std::string sha256_hex{};
    std::string verified_bytes{};
};

struct LoadedWorldPackage;
class PackageContent {
public:
    virtual ~PackageContent()=default;
    virtual bool Instantiate(const LoadedWorldPackage&,const core::Value& parameters,
        PackageAssembly&,std::string& error) const=0;
};

struct PackageExtension {
    std::string_view id;
    bool (*load)(LoadedWorldPackage&,std::string& error);
};

struct LoadedWorldPackage {
    std::string package_id{};
    std::string display_name{};
    std::string version_text{"1.0.0"};
    SemVerVersionPOD version{1, 0, 0};
    std::uint16_t overlay_priority{100};
    std::string schema{}; // "worldloom.package-bundle/1"
    std::filesystem::path root_dir{};
    std::vector<PackageDependencySpec> dependencies{};
    std::vector<std::string> capability_bindings{};
    std::vector<std::string> driver_capabilities{};
    std::vector<PackageExternalModelSpec> external_models{};
    [[nodiscard]] bool HostBound() const noexcept {
        for (const auto& model:external_models) if (model.kind!="wasm") return true;
        return false;
    }
    [[nodiscard]] bool AvailableOn(const std::string& target) const noexcept {
        for (const auto& model:external_models)
            if (model.kind!="wasm" && !model.platform.empty() && model.platform!=target) return false;
        return true;
    }
    std::vector<PackageLockFileEntry> lock_entries{};
    core::Value manifest_json{};
    core::Value definition_catalog_json{};
    core::Value content_catalog_json{};
    core::Value renderer_binding_json{};
    core::Value instantiation_params_schema{core::Value::Object{}};
    core::Value initial_adoption_policy_json{};
    std::string extension{};
    native::Dependencies native_extensions{};
    std::shared_ptr<const PackageContent> content{};
    bool lock_verified{false};
    bool is_spatial{false};
    std::int32_t dimensions{0};
    std::string content_digest{};
};

struct WorldPackageInstantiationResult {
    native::Dependencies native_extensions{};
    bool ok{false};
    core::ErrorCode error_code{core::ErrorCode::SUCCESS};
    std::string error_message{};
    std::unique_ptr<DefinitionRuntimeSession> session{};
    std::shared_ptr<PackageContext> shared_state{};
    std::map<std::string, std::string> dependency_lock{};
    std::shared_ptr<IWorldSpatialProjectionAdapter> projection{};
    std::vector<std::shared_ptr<DynamicLibraryHandle>> loaded_native_libs{};
    std::vector<std::shared_ptr<WasmBytecodeModule>> loaded_wasm_modules{};
    std::vector<std::shared_ptr<ProcessWorkerSandboxHost>> loaded_workers{};
};

class WorldPackageLoader {
public:
    WorldPackageLoader() = default;
    void UseExtensions(std::shared_ptr<native::Catalog> catalog) { catalog_=std::move(catalog); }
    [[nodiscard]] std::shared_ptr<native::Catalog> Extensions() const { return catalog_?catalog_:native::Local(); }
    [[nodiscard]] std::vector<std::string> Discover(const std::filesystem::path& root);
    [[nodiscard]] std::vector<std::string> DiscoveryIssues() const;


    // Scans a directory for sub-packages containing package.manifest.json and verifies SHA-256 locks.
    [[nodiscard]] core::ErrorCode ScanPackagesDirectory(
        const std::filesystem::path& packages_dir,
        std::string* out_error = nullptr
    );

    // Loads and lock-verifies a single package directory (worldloom.package-bundle/1).
    [[nodiscard]] core::ErrorCode LoadPackageDirectory(
        const std::filesystem::path& package_dir,
        LoadedWorldPackage* out_pkg = nullptr,
        std::string* out_error = nullptr
    );

    // Resolves SemVer dependency order across loaded packages and mounts their files into LayeredVFSManager.
    [[nodiscard]] core::ErrorCode ResolveDependenciesAndMountVfs(
        std::vector<std::string>* out_load_order = nullptr,
        std::string* out_error = nullptr
    );

    // Reads a virtual path through the mounted LayeredVFSManager (higher-priority overlays shadow base).
    [[nodiscard]] bool ReadLayeredAsset(
        std::string_view virtual_path,
        std::string& out_bytes,
        core::ErrorCode* out_error = nullptr
    ) const;

    // Instantiates a loaded pure-data (or L3-extended) world package into an authoritative session.
    [[nodiscard]] WorldPackageInstantiationResult InstantiatePackage(
        std::string_view package_id,
        kernel::WorldAddress address,
        const core::Value& instantiation_params = core::Value{core::Value::Object{}},
        std::span<const std::shared_ptr<const NativeModelProvider>> extra_providers = {},
        std::string_view content_digest = {}, const std::map<std::string, std::string>* saved_dependencies = nullptr
    ) const;

    [[nodiscard]] const LoadedWorldPackage* FindPackage(std::string_view package_id, std::string_view content_digest = {}) const noexcept;
    [[nodiscard]] std::vector<const LoadedWorldPackage*> ListPackages() const;
    [[nodiscard]] const LayeredVFSManager& Vfs() const noexcept { return vfs_; }
    [[nodiscard]] static bool ParseSemVer(std::string_view text, SemVerVersionPOD& out) noexcept;
    [[nodiscard]] static bool ParseConstraint(std::string_view text, ConstraintOp& out_op, SemVerVersionPOD& out_ver) noexcept;
    [[nodiscard]] static core::ErrorCode VerifyPackageLock(
        const std::filesystem::path& package_dir,
        const core::Value& lock_json,
        std::vector<PackageLockFileEntry>* out_entries = nullptr,
        std::string* out_error = nullptr
    );

private:
    [[nodiscard]] const LoadedWorldPackage* ResolveDependency(const PackageDependencySpec& dep, std::string_view pin = {}) const;
    [[nodiscard]] core::ErrorCode RegisterPackage(LoadedWorldPackage pkg, LoadedWorldPackage* out, std::string* error);
    using PackageMap=std::map<std::string,std::shared_ptr<const LoadedWorldPackage>,std::less<>>;
    PackageMap archived_packages_,packages_;
    std::vector<std::string> discovery_issues_;
    std::map<std::filesystem::path,std::filesystem::file_time_type> installed_;
    mutable std::recursive_mutex mutex_;
    std::shared_ptr<native::Catalog> catalog_;
    LayeredVFSManager vfs_{};
    std::vector<std::string> resolved_order_{};
};

} // namespace worldloom::package
