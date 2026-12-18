#include <worldloom/package/wasm_bytecode_vm.hpp>

namespace worldloom::package {

bool WasmBytecodeModule::Decode(
        std::span<const uint8_t> bytes,
        WasmBytecodeModule& out,
        std::string* diag) {
    using namespace wasm_vm_detail;
    if (bytes.size() < 8u ||
        bytes[0] != 0x00u || bytes[1] != 0x61u || bytes[2] != 0x73u || bytes[3] != 0x6Du ||
        bytes[4] != 0x01u || bytes[5] != 0x00u || bytes[6] != 0x00u || bytes[7] != 0x00u) {
        return FailDiag(diag, "Invalid WebAssembly binary magic or version header");
    }

    WasmBytecodeModule mod;
    mod.raw_bytes_.assign(bytes.begin(), bytes.end());

    ByteReader reader(bytes.subspan(8));
    uint8_t last_known_section = 0;

    while (!reader.AtEnd()) {
        uint8_t sec_id = 0;
        uint32_t sec_size = 0;
        if (!reader.ReadByte(sec_id) || !reader.ReadU32(sec_size)) {
            return FailDiag(diag, "Truncated WebAssembly section header");
        }
        std::span<const uint8_t> sec_bytes;
        if (!reader.ReadBytes(sec_size, sec_bytes)) {
            return FailDiag(diag, "Truncated WebAssembly section payload");
        }
        if (sec_id == 0u) {
            continue; // Custom section
        }
        if (sec_id > 11u || sec_id <= last_known_section) {
            return FailDiag(diag, "Invalid or out-of-order WebAssembly section ID");
        }
        last_known_section = sec_id;
        ByteReader sr(sec_bytes);

        switch (sec_id) {
            case 1u: { // Type
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmTypes) {
                    return FailDiag(diag, "Invalid or oversized Type section");
                }
                mod.types_.resize(count);
                for (uint32_t i = 0; i < count; ++i) {
                    uint8_t form = 0;
                    if (!sr.ReadByte(form) || form != 0x60u) {
                        return FailDiag(diag, "Expected functype form 0x60");
                    }
                    uint32_t pc = 0;
                    if (!sr.ReadU32(pc) || pc > 64u) return FailDiag(diag, "Invalid parameter count");
                    mod.types_[i].params.resize(pc);
                    for (uint32_t p = 0; p < pc; ++p) {
                        if (!sr.ReadValType(mod.types_[i].params[p])) return FailDiag(diag, "Invalid param valtype");
                    }
                    uint32_t rc = 0;
                    if (!sr.ReadU32(rc) || rc > 64u) return FailDiag(diag, "Invalid result count");
                    mod.types_[i].results.resize(rc);
                    for (uint32_t r = 0; r < rc; ++r) {
                        if (!sr.ReadValType(mod.types_[i].results[r])) return FailDiag(diag, "Invalid result valtype");
                    }
                }
                break;
            }
            case 2u: { // Import
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmFunctions) {
                    return FailDiag(diag, "Invalid Import count");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    WasmImportEntry imp;
                    uint8_t kind_b = 0;
                    if (!sr.ReadString(imp.module) || !sr.ReadString(imp.name) || !sr.ReadByte(kind_b)) {
                        return FailDiag(diag, "Malformed import entry");
                    }
                    switch (kind_b) {
                        case 0x00u: {
                            imp.kind = WasmImportKind::FUNC;
                            if (!sr.ReadU32(imp.type_index) || imp.type_index >= mod.types_.size()) {
                                return FailDiag(diag, "Import function type index out of range");
                            }
                            mod.imported_func_types_.push_back(imp.type_index);
                            break;
                        }
                        case 0x01u: {
                            imp.kind = WasmImportKind::TABLE;
                            uint8_t elem_t = 0;
                            if (!sr.ReadByte(elem_t) || elem_t != 0x70u ||
                                !sr.ReadLimits(imp.min_limits, imp.max_limits, imp.has_max_limit)) {
                                return FailDiag(diag, "Invalid imported table");
                            }
                            mod.imported_table_count_++;
                            break;
                        }
                        case 0x02u: {
                            imp.kind = WasmImportKind::MEMORY;
                            if (!sr.ReadLimits(imp.min_limits, imp.max_limits, imp.has_max_limit) ||
                                imp.min_limits > kMaxWasmPagesAllowed) {
                                return FailDiag(diag, "Invalid imported memory limits");
                            }
                            mod.has_memory_ = true;
                            mod.mem_initial_pages_ = static_cast<uint16_t>(imp.min_limits);
                            mod.mem_max_pages_ = imp.has_max_limit
                                ? static_cast<uint16_t>((std::min<uint32_t>)(imp.max_limits, kMaxWasmPagesAllowed))
                                : kMaxWasmPagesAllowed;
                            break;
                        }
                        case 0x03u: {
                            imp.kind = WasmImportKind::GLOBAL;
                            uint8_t mut_b = 0;
                            if (!sr.ReadValType(imp.global_type) || !sr.ReadByte(mut_b) || mut_b > 1u) {
                                return FailDiag(diag, "Invalid imported global");
                            }
                            imp.global_mutable = (mut_b == 1u);
                            mod.imported_global_count_++;
                            break;
                        }
                        default:
                            return FailDiag(diag, "Unsupported import kind");
                    }
                    mod.imports_.push_back(std::move(imp));
                }
                break;
            }
            case 3u: { // Function
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmFunctions) {
                    return FailDiag(diag, "Invalid Function count");
                }
                mod.func_type_indices_.resize(count);
                for (uint32_t i = 0; i < count; ++i) {
                    if (!sr.ReadU32(mod.func_type_indices_[i]) ||
                        mod.func_type_indices_[i] >= mod.types_.size()) {
                        return FailDiag(diag, "Function type index out of range");
                    }
                }
                break;
            }
            case 4u: { // Table
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count + mod.imported_table_count_ > 1u) {
                    return FailDiag(diag, "MVP supports at most 1 table");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    uint8_t elem_type = 0;
                    uint32_t min_l = 0, max_l = 0;
                    bool has_max = false;
                    if (!sr.ReadByte(elem_type) || elem_type != 0x70u ||
                        !sr.ReadLimits(min_l, max_l, has_max) || min_l > kMaxWasmTableElems) {
                        return FailDiag(diag, "Invalid Table definition");
                    }
                    mod.has_table_ = true;
                    mod.table_initial_size_ = min_l;
                    mod.table_max_size_ = has_max ? (std::min<uint32_t>)(max_l, kMaxWasmTableElems) : kMaxWasmTableElems;
                }
                break;
            }
            case 5u: { // Memory
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count + (mod.has_memory_ ? 1u : 0u) > 1u) {
                    return FailDiag(diag, "MVP supports at most 1 linear memory");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t min_p = 0, max_p = 0;
                    bool has_max = false;
                    if (!sr.ReadLimits(min_p, max_p, has_max) || min_p > kMaxWasmPagesAllowed) {
                        return FailDiag(diag, "Memory initial pages exceed limit");
                    }
                    mod.has_memory_ = true;
                    mod.mem_initial_pages_ = static_cast<uint16_t>(min_p);
                    mod.mem_max_pages_ = has_max
                        ? static_cast<uint16_t>((std::min<uint32_t>)(max_p, kMaxWasmPagesAllowed))
                        : kMaxWasmPagesAllowed;
                }
                break;
            }
            case 6u: { // Global
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmFunctions) {
                    return FailDiag(diag, "Invalid Global count");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    WasmGlobalDef g;
                    uint8_t mut_b = 0;
                    if (!sr.ReadValType(g.type) || !sr.ReadByte(mut_b) || mut_b > 1u ||
                        !sr.ReadConstExpr(g.init_value, g.init_from_global, g.init_global_index)) {
                        return FailDiag(diag, "Invalid Global definition");
                    }
                    g.is_mutable = (mut_b == 1u);
                    mod.globals_.push_back(g);
                }
                break;
            }
            case 7u: { // Export
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmFunctions) {
                    return FailDiag(diag, "Invalid Export count");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    WasmExportEntry exp;
                    uint8_t k = 0;
                    if (!sr.ReadString(exp.name) || !sr.ReadByte(k) || k > 3u || !sr.ReadU32(exp.index)) {
                        return FailDiag(diag, "Invalid Export entry");
                    }
                    exp.kind = static_cast<WasmExportKind>(k);
                    mod.exports_.push_back(std::move(exp));
                }
                break;
            }
            case 8u: { // Start
                uint32_t start_idx = 0;
                if (!sr.ReadU32(start_idx)) return FailDiag(diag, "Invalid Start index");
                mod.start_func_ = start_idx;
                break;
            }
            case 9u: { // Element
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmTableElems) {
                    return FailDiag(diag, "Invalid Element count");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    WasmElemSegment seg;
                    WasmValue offset_val;
                    if (!sr.ReadU32(seg.table_index) || seg.table_index != 0u ||
                        !sr.ReadConstExpr(offset_val, seg.offset_from_global, seg.offset_global_index)) {
                        return FailDiag(diag, "Invalid Element segment offset");
                    }
                    seg.offset = offset_val.AsU32();
                    uint32_t num_funcs = 0;
                    if (!sr.ReadU32(num_funcs) || num_funcs > kMaxWasmTableElems) {
                        return FailDiag(diag, "Element segment function count exceeds limit");
                    }
                    seg.func_indices.resize(num_funcs);
                    for (uint32_t f = 0; f < num_funcs; ++f) {
                        if (!sr.ReadU32(seg.func_indices[f])) {
                            return FailDiag(diag, "Invalid Element function index");
                        }
                    }
                    mod.elements_.push_back(std::move(seg));
                }
                break;
            }
            case 10u: { // Code
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count != mod.func_type_indices_.size()) {
                    return FailDiag(diag, "Code section count does not match Function section");
                }
                mod.defined_funcs_.resize(count);
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t body_size = 0;
                    std::span<const uint8_t> body;
                    if (!sr.ReadU32(body_size) || !sr.ReadBytes(body_size, body)) {
                        return FailDiag(diag, "Truncated function code body");
                    }
                    if (!DecodeFunctionBody(mod, i, body, mod.defined_funcs_[i], diag)) {
                        return false;
                    }
                }
                break;
            }
            case 11u: { // Data
                uint32_t count = 0;
                if (!sr.ReadU32(count) || count > kMaxWasmFunctions) {
                    return FailDiag(diag, "Invalid Data segment count");
                }
                for (uint32_t i = 0; i < count; ++i) {
                    WasmDataSegment seg;
                    WasmValue offset_val;
                    if (!sr.ReadU32(seg.mem_index) || seg.mem_index != 0u ||
                        !sr.ReadConstExpr(offset_val, seg.offset_from_global, seg.offset_global_index)) {
                        return FailDiag(diag, "Invalid Data segment header");
                    }
                    seg.offset = offset_val.AsU32();
                    uint32_t sz = 0;
                    std::span<const uint8_t> seg_data;
                    if (!sr.ReadU32(sz) || !sr.ReadBytes(sz, seg_data)) {
                        return FailDiag(diag, "Truncated Data segment payload");
                    }
                    seg.bytes.assign(seg_data.begin(), seg_data.end());
                    mod.data_segments_.push_back(std::move(seg));
                }
                break;
            }
            default:
                return FailDiag(diag, "Unsupported section");
        }
        if (!sr.AtEnd()) {
            return FailDiag(diag, "Trailing bytes in WebAssembly section");
        }
    }

    if (mod.defined_funcs_.size() != mod.func_type_indices_.size()) {
        return FailDiag(diag, "Missing Code section for declared functions");
    }
    const uint32_t total_funcs = mod.TotalFuncCount();
    for (const auto& exp : mod.exports_) {
        if (exp.kind == WasmExportKind::FUNC && exp.index >= total_funcs) {
            return FailDiag(diag, "Exported function index out of bounds");
        }
    }
    if (mod.start_func_.has_value()) {
        if (*mod.start_func_ >= total_funcs) return FailDiag(diag, "Start function index out of bounds");
        const auto& ft = mod.GetFuncTypeByIndex(*mod.start_func_);
        if (!ft.params.empty() || !ft.results.empty()) {
            return FailDiag(diag, "Start function must have signature () -> ()");
        }
    }
    for (const auto& el : mod.elements_) {
        for (uint32_t fi : el.func_indices) {
            if (fi >= total_funcs) return FailDiag(diag, "Element segment references unknown function");
        }
    }

    out = std::move(mod);
    return true;
}

const WasmFuncType& WasmBytecodeModule::GetFuncTypeByIndex(uint32_t func_idx) const {
    if (func_idx < imported_func_types_.size()) {
        return types_.at(imported_func_types_[func_idx]);
    }
    return types_.at(func_type_indices_.at(func_idx - imported_func_types_.size()));
}

std::optional<uint32_t> WasmBytecodeModule::FindExportedFunc(std::string_view name) const noexcept {
    for (const auto& exp : exports_) {
        if (exp.kind == WasmExportKind::FUNC && exp.name == name) return exp.index;
    }
    return std::nullopt;
}

bool WasmBytecodeModule::DecodeBlockType(
        const WasmBytecodeModule& mod,
        wasm_vm_detail::ByteReader& br,
        uint32_t& out_params,
        uint32_t& out_results
    ) noexcept {
    int64_t bt = 0;
    if (!br.ReadS64(bt)) return false;
    if (bt == -64) { // 0x40 empty block type
        out_params = 0;
        out_results = 0;
        return true;
    }
    if (bt == -1 || bt == -2 || bt == -3 || bt == -4) { // 0x7F..0x7C single result
        out_params = 0;
        out_results = 1;
        return true;
    }
    if (bt >= 0 && static_cast<uint64_t>(bt) < mod.types_.size()) {
        const auto& ft = mod.types_[static_cast<size_t>(bt)];
        out_params = static_cast<uint32_t>(ft.params.size());
        out_results = static_cast<uint32_t>(ft.results.size());
        return true;
    }
    return false;
}

bool WasmBytecodeModule::DecodeFunctionBody(
        const WasmBytecodeModule& mod,
        uint32_t defined_idx,
        std::span<const uint8_t> body,
        WasmDefinedFunc& out_fn,
        std::string* diag
    ) {
    using namespace wasm_vm_detail;
    ByteReader br(body);
    out_fn.type_index = mod.func_type_indices_[defined_idx];

    uint32_t local_groups = 0;
    if (!br.ReadU32(local_groups)) return FailDiag(diag, "Malformed locals header");
    for (uint32_t g = 0; g < local_groups; ++g) {
        uint32_t cnt = 0;
        WasmValType vt{};
        if (!br.ReadU32(cnt) || !br.ReadValType(vt)) return FailDiag(diag, "Malformed local decl");
        if (out_fn.locals.size() + cnt > kMaxWasmLocalsPerFunc) {
            return FailDiag(diag, "Function local variable count exceeds limit");
        }
        out_fn.locals.insert(out_fn.locals.end(), cnt, vt);
    }

    const auto& ftype = mod.types_[out_fn.type_index];
    std::vector<CtrlParseFrame> ctrl_stack;
    ctrl_stack.push_back(CtrlParseFrame{0xFFu, 0u, 0u});

    while (!br.AtEnd()) {
        if (out_fn.code.size() >= kMaxWasmInstrsPerFunc) {
            return FailDiag(diag, "Function instruction count exceeds limit");
        }
        uint8_t op = 0;
        if (!br.ReadByte(op)) break;
        const uint32_t pc = static_cast<uint32_t>(out_fn.code.size());
        WasmDecodedInstr instr;
        instr.opcode = op;

        switch (op) {
            case 0x00u: // unreachable
            case 0x01u: // nop
            case 0x0Fu: // return
            case 0x1Au: // drop
            case 0x1Bu: // select
                break;
            case 0x02u: // block
            case 0x03u: // loop
            case 0x04u: { // if
                if (!DecodeBlockType(mod, br, instr.param_arity, instr.result_arity)) {
                    return FailDiag(diag, "Invalid block type");
                }
                ctrl_stack.push_back(CtrlParseFrame{op, pc, 0u});
                break;
            }
            case 0x05u: { // else
                if (ctrl_stack.empty() || ctrl_stack.back().kind != 0x04u || ctrl_stack.back().else_pc != 0u) {
                    return FailDiag(diag, "Unexpected 'else' without matching 'if'");
                }
                ctrl_stack.back().else_pc = pc;
                break;
            }
            case 0x0Bu: { // end
                if (ctrl_stack.empty()) return FailDiag(diag, "Unmatched 'end'");
                const auto frame = ctrl_stack.back();
                ctrl_stack.pop_back();
                if (frame.kind == 0xFFu) {
                    instr.param_arity = 0;
                    instr.result_arity = static_cast<uint32_t>(ftype.results.size());
                    instr.end_pc = pc;
                    out_fn.code.push_back(instr);
                    if (!br.AtEnd()) return FailDiag(diag, "Trailing bytes after function end");
                    return true;
                }
                out_fn.code[frame.start_pc].end_pc = pc;
                out_fn.code[frame.start_pc].else_pc = frame.else_pc;
                if (frame.else_pc != 0u) {
                    out_fn.code[frame.else_pc].end_pc = pc;
                }
                break;
            }
            case 0x0Cu: // br
            case 0x0Du: // br_if
            case 0x10u: // call
            case 0x20u: // local.get
            case 0x21u: // local.set
            case 0x22u: // local.tee
            case 0x23u: // global.get
            case 0x24u: { // global.set
                if (!br.ReadU32(instr.imm0)) return FailDiag(diag, "Truncated u32 immediate");
                break;
            }
            case 0x0Eu: { // br_table
                uint32_t tcount = 0;
                if (!br.ReadU32(tcount) || tcount > 4096u) return FailDiag(diag, "Invalid br_table count");
                std::vector<uint32_t> targets(static_cast<size_t>(tcount) + 1u);
                for (uint32_t t = 0; t <= tcount; ++t) {
                    if (!br.ReadU32(targets[t])) return FailDiag(diag, "Truncated br_table target");
                }
                instr.imm0 = static_cast<uint32_t>(out_fn.br_tables.size());
                out_fn.br_tables.push_back(std::move(targets));
                break;
            }
            case 0x11u: { // call_indirect
                uint32_t tidx = 0, tbl = 0;
                if (!br.ReadU32(tidx) || !br.ReadU32(tbl) || tbl != 0u || tidx >= mod.types_.size()) {
                    return FailDiag(diag, "Invalid call_indirect immediate");
                }
                instr.imm0 = tidx;
                break;
            }
            case 0x28u: case 0x29u: case 0x2Au: case 0x2Bu:
            case 0x2Cu: case 0x2Du: case 0x2Eu: case 0x2Fu:
            case 0x30u: case 0x31u: case 0x32u: case 0x33u:
            case 0x34u: case 0x35u: case 0x36u: case 0x37u:
            case 0x38u: case 0x39u: case 0x3Au: case 0x3Bu:
            case 0x3Cu: case 0x3Du: case 0x3Eu: { // memory loads & stores
                if (!br.ReadU32(instr.imm0) || !br.ReadU32(instr.imm1)) {
                    return FailDiag(diag, "Truncated memarg immediate");
                }
                break;
            }
            case 0x3Fu: // memory.size
            case 0x40u: { // memory.grow
                uint8_t mem_idx = 0;
                if (!br.ReadByte(mem_idx) || mem_idx != 0u) return FailDiag(diag, "Invalid memory index");
                break;
            }
            case 0x41u: { // i32.const
                int32_t v = 0;
                if (!br.ReadS32(v)) return FailDiag(diag, "Truncated i32.const");
                instr.raw_const = static_cast<uint64_t>(static_cast<uint32_t>(v));
                break;
            }
            case 0x42u: { // i64.const
                int64_t v = 0;
                if (!br.ReadS64(v)) return FailDiag(diag, "Truncated i64.const");
                instr.raw_const = static_cast<uint64_t>(v);
                break;
            }
            case 0x43u: { // f32.const
                uint32_t v = 0;
                if (!br.ReadF32Raw(v)) return FailDiag(diag, "Truncated f32.const");
                instr.raw_const = static_cast<uint64_t>(v);
                break;
            }
            case 0x44u: { // f64.const
                if (!br.ReadF64Raw(instr.raw_const)) return FailDiag(diag, "Truncated f64.const");
                break;
            }
            default: {
                if ((op >= 0x45u && op <= 0xBFu)) {
                    break; // single-byte numeric/comparison/conversion opcode
                }
                return FailDiag(diag, "Unsupported WebAssembly opcode");
            }
        }
        out_fn.code.push_back(instr);
    }

    return FailDiag(diag, "Function body missing closing 'end' opcode");
}

uint32_t WasmBinaryBuilder::AddType(std::vector<WasmValType> params, std::vector<WasmValType> results) {
    WasmFuncType ft{std::move(params), std::move(results)};
    for (uint32_t i = 0; i < types_.size(); ++i) {
        if (types_[i] == ft) return i;
    }
    types_.push_back(std::move(ft));
    return static_cast<uint32_t>(types_.size() - 1u);
}

uint32_t WasmBinaryBuilder::AddImportFunc(
        std::string module,
        std::string name,
        std::vector<WasmValType> params,
        std::vector<WasmValType> results
    ) {
    const uint32_t tidx = AddType(std::move(params), std::move(results));
    imports_.push_back(ImportFunc{std::move(module), std::move(name), tidx});
    return static_cast<uint32_t>(imports_.size() - 1u);
}

void WasmBinaryBuilder::SetMemory(uint16_t min_pages, uint16_t max_pages, bool export_memory, std::string export_name) {
    has_memory_ = true;
    mem_min_ = min_pages;
    mem_max_ = (std::max)(min_pages, max_pages);
    export_memory_ = export_memory;
    memory_export_name_ = std::move(export_name);
}

uint32_t WasmBinaryBuilder::AddGlobal(WasmValType type, bool is_mutable, WasmValue init_val) {
    globals_.push_back(GlobalSpec{type, is_mutable, init_val});
    return static_cast<uint32_t>(globals_.size() - 1u);
}

void WasmBinaryBuilder::AddDataSegment(uint32_t offset, std::vector<uint8_t> bytes) {
    if (!has_memory_) SetMemory(1u, kMaxWasmPagesAllowed, true, "memory");
    data_.push_back(DataSpec{offset, std::move(bytes)});
}

uint32_t WasmBinaryBuilder::AddFunction(
        std::vector<WasmValType> params,
        std::vector<WasmValType> results,
        std::vector<WasmValType> locals,
        std::vector<uint8_t> body_without_end_or_with_end,
        std::string export_name) {
    const uint32_t tidx = AddType(std::move(params), std::move(results));
    if (body_without_end_or_with_end.empty() || body_without_end_or_with_end.back() != 0x0Bu) {
        body_without_end_or_with_end.push_back(0x0Bu);
    }
    const uint32_t func_idx = static_cast<uint32_t>(funcs_.size());
    funcs_.push_back(FuncSpec{tidx, std::move(locals), std::move(body_without_end_or_with_end), std::move(export_name)});
    return func_idx;
}

std::vector<uint8_t> WasmBinaryBuilder::Build() const {
    using namespace wasm_vm_detail;
    std::vector<uint8_t> out{0x00u, 0x61u, 0x73u, 0x6Du, 0x01u, 0x00u, 0x00u, 0x00u};

    // Section 1: Type
    if (!types_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(types_.size()));
        for (const auto& t : types_) {
            sec.push_back(0x60u);
            AppendU32Leb(sec, static_cast<uint32_t>(t.params.size()));
            for (auto p : t.params) sec.push_back(static_cast<uint8_t>(p));
            AppendU32Leb(sec, static_cast<uint32_t>(t.results.size()));
            for (auto r : t.results) sec.push_back(static_cast<uint8_t>(r));
        }
        AppendSection(out, 1u, sec);
    }

    // Section 2: Import
    if (!imports_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(imports_.size()));
        for (const auto& imp : imports_) {
            AppendName(sec, imp.module);
            AppendName(sec, imp.name);
            sec.push_back(0x00u);
            AppendU32Leb(sec, imp.type_index);
        }
        AppendSection(out, 2u, sec);
    }

    // Section 3: Function
    if (!funcs_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(funcs_.size()));
        for (const auto& f : funcs_) AppendU32Leb(sec, f.type_index);
        AppendSection(out, 3u, sec);
    }

    // Section 5: Memory
    if (has_memory_) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, 1u);
        sec.push_back(0x01u); // has max
        AppendU32Leb(sec, mem_min_);
        AppendU32Leb(sec, mem_max_);
        AppendSection(out, 5u, sec);
    }

    // Section 6: Global
    if (!globals_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(globals_.size()));
        for (const auto& g : globals_) {
            sec.push_back(static_cast<uint8_t>(g.type));
            sec.push_back(g.is_mutable ? 0x01u : 0x00u);
            switch (g.type) {
                case WasmValType::I32:
                    sec.push_back(0x41u);
                    AppendS32Leb(sec, g.init_val.AsI32());
                    break;
                case WasmValType::I64:
                    sec.push_back(0x42u);
                    AppendS64Leb(sec, g.init_val.AsI64());
                    break;
                case WasmValType::F32: {
                    sec.push_back(0x43u);
                    const uint32_t bits = g.init_val.AsU32();
                    for (int b = 0; b < 4; ++b) sec.push_back(static_cast<uint8_t>((bits >> (b * 8)) & 0xFFu));
                    break;
                }
                case WasmValType::F64: {
                    sec.push_back(0x44u);
                    const uint64_t bits = g.init_val.AsU64();
                    for (int b = 0; b < 8; ++b) sec.push_back(static_cast<uint8_t>((bits >> (b * 8)) & 0xFFULL));
                    break;
                }
            }
            sec.push_back(0x0Bu);
        }
        AppendSection(out, 6u, sec);
    }

    // Section 7: Export
    {
        std::vector<std::pair<std::string, std::pair<uint8_t, uint32_t>>> exps;
        const uint32_t imp_cnt = static_cast<uint32_t>(imports_.size());
        for (uint32_t i = 0; i < funcs_.size(); ++i) {
            if (!funcs_[i].export_name.empty()) {
                exps.push_back({funcs_[i].export_name, {0x00u, imp_cnt + i}});
            }
        }
        if (has_memory_ && export_memory_) {
            exps.push_back({memory_export_name_, {0x02u, 0u}});
        }
        if (!exps.empty()) {
            std::vector<uint8_t> sec;
            AppendU32Leb(sec, static_cast<uint32_t>(exps.size()));
            for (const auto& [name, kv] : exps) {
                AppendName(sec, name);
                sec.push_back(kv.first);
                AppendU32Leb(sec, kv.second);
            }
            AppendSection(out, 7u, sec);
        }
    }

    // Section 10: Code
    if (!funcs_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(funcs_.size()));
        for (const auto& f : funcs_) {
            std::vector<uint8_t> body;
            AppendU32Leb(body, static_cast<uint32_t>(f.locals.size()));
            for (auto lt : f.locals) {
                AppendU32Leb(body, 1u);
                body.push_back(static_cast<uint8_t>(lt));
            }
            body.insert(body.end(), f.code.begin(), f.code.end());
            AppendU32Leb(sec, static_cast<uint32_t>(body.size()));
            sec.insert(sec.end(), body.begin(), body.end());
        }
        AppendSection(out, 10u, sec);
    }

    // Section 11: Data
    if (!data_.empty()) {
        std::vector<uint8_t> sec;
        AppendU32Leb(sec, static_cast<uint32_t>(data_.size()));
        for (const auto& d : data_) {
            AppendU32Leb(sec, 0u);
            sec.push_back(0x41u);
            AppendS32Leb(sec, static_cast<int32_t>(d.offset));
            sec.push_back(0x0Bu);
            AppendU32Leb(sec, static_cast<uint32_t>(d.bytes.size()));
            sec.insert(sec.end(), d.bytes.begin(), d.bytes.end());
        }
        AppendSection(out, 11u, sec);
    }

    return out;
}

void WasmSandboxHost::ClearHostImports() {
    host_imports_.clear();
}

void WasmSandboxHost::RegisterHostImport(std::string module, std::string name, WasmSandboxHost::HostImportCallback cb) {
    for (auto& entry : host_imports_) {
        if (entry.module == module && entry.name == name) {
            entry.callback = std::move(cb);
            return;
        }
    }
    host_imports_.push_back(HostImportBinding{std::move(module), std::move(name), std::move(cb)});
}

void WasmSandboxHost::BindWorldLoomHostImports(
        WasmFFIBindingManager* ffi,
        WasmSandboxHost::HostCallPolicyFn policy_fn,
        std::optional<core::Value>* staged_candidate,
        uint64_t world_tick) {
    for (std::string mod_name : {"worldloom", "env"}) {
        if (ffi != nullptr) {
            RegisterHostImport(mod_name, "host_get_transform",
                [ffi](WasmSandboxInstance&, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string*) -> ErrorCode {
                    if (args.size() != 2u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    const int32_t rc = ffi->HostGetTransform(args[0].AsU64(), args[1].AsU32());
                    res.push_back(WasmValue::MakeI32(rc));
                    return rc == -1 ? ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION : ErrorCode::SUCCESS;
                });
            RegisterHostImport(mod_name, "host_query_spatial",
                [ffi](WasmSandboxInstance&, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string*) -> ErrorCode {
                    if (args.size() != 5u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    const int32_t rc = ffi->HostQuerySpatialEntities(
                        args[0].AsF64(), args[1].AsF64(), args[2].AsF64(), args[3].AsU32(), args[4].AsU32());
                    res.push_back(WasmValue::MakeI32(rc));
                    return rc == -1 ? ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION : ErrorCode::SUCCESS;
                });
            RegisterHostImport(mod_name, "host_emit_field_patch",
                [ffi](WasmSandboxInstance&, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string*) -> ErrorCode {
                    if (args.size() != 4u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    const int32_t rc = ffi->HostEmitFieldPatch(
                        args[0].AsU64(), args[1].AsU32(), static_cast<uint8_t>(args[2].AsU32()), args[3].AsU64());
                    res.push_back(WasmValue::MakeI32(rc));
                    return ErrorCode::SUCCESS;
                });
            RegisterHostImport(mod_name, "host_emit_real_patch",
                [ffi](WasmSandboxInstance&, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string*) -> ErrorCode {
                    if (args.size() != 4u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    const int32_t rc = ffi->HostEmitRealPatch(
                        args[0].AsU64(), args[1].AsU32(), static_cast<uint8_t>(args[2].AsU32()), args[3].AsF64());
                    res.push_back(WasmValue::MakeI32(rc));
                    return ErrorCode::SUCCESS;
                });
        }
        RegisterHostImport(mod_name, "host_get_world_tick",
            [ffi, world_tick](WasmSandboxInstance& sb, std::span<const WasmValue>, std::vector<WasmValue>& res, std::string*) -> ErrorCode {
                if (ffi != nullptr) {
                    const int64_t t = ffi->HostGetWorldTick(world_tick);
                    res.push_back(WasmValue::MakeI64(t));
                    return sb.State() == ModRuntimeState::STATE_ACTIVE_RUNNING
                        ? ErrorCode::SUCCESS
                        : sb.LastTrapCode();
                }
                if (!sb.ConsumeFuel(FuelCost::kHostCall)) return sb.LastTrapCode();
                res.push_back(WasmValue::MakeI64(std::bit_cast<int64_t>(world_tick)));
                return ErrorCode::SUCCESS;
            });
        if (policy_fn) {
            RegisterHostImport(mod_name, "host_check_call",
                [policy_fn](WasmSandboxInstance& sb, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string* diag) -> ErrorCode {
                    if (!sb.ConsumeFuel(FuelCost::kHostCall)) return sb.LastTrapCode();
                    if (args.size() != 4u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    std::string kind, target;
                    const uint32_t kp = args[0].AsU32(), kl = args[1].AsU32();
                    const uint32_t tp = args[2].AsU32(), tl = args[3].AsU32();
                    if (kl > 4096u || tl > 16384u ||
                        !sb.GetMemory().IsRangeValid(kp, kl) ||
                        !sb.GetMemory().IsRangeValid(tp, tl)) {
                        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    }
                    kind.resize(kl);
                    target.resize(tl);
                    if (kl) static_cast<void>(sb.GetMemory().ReadBytes(kp, kind.data(), kl));
                    if (tl) static_cast<void>(sb.GetMemory().ReadBytes(tp, target.data(), tl));
                    core::CommonServiceError herr;
                    if (!policy_fn(kind, target, &herr)) {
                        if (diag) *diag = herr.reason;
                        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    }
                    res.push_back(WasmValue::MakeI32(0));
                    return ErrorCode::SUCCESS;
                });
        }
        if (staged_candidate != nullptr) {
            RegisterHostImport(mod_name, "host_emit_candidate_json",
                [staged_candidate](WasmSandboxInstance& sb, std::span<const WasmValue> args, std::vector<WasmValue>& res, std::string* diag) -> ErrorCode {
                    if (!sb.ConsumeFuel(FuelCost::kHostCall)) return sb.LastTrapCode();
                    if (args.size() != 2u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    const uint32_t ptr = args[0].AsU32(), len = args[1].AsU32();
                    if (len > 1024u * 1024u || !sb.GetMemory().IsRangeValid(ptr, len)) {
                        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    }
                    std::string raw(len, '\0');
                    if (len) static_cast<void>(sb.GetMemory().ReadBytes(ptr, raw.data(), len));
                    core::Value parsed;
                    core::JsonDiagnostic jdiag;
                    if (core::ParseJson(raw, parsed, &jdiag) != core::JsonError::NONE) {
                        if (diag) *diag = jdiag.message;
                        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                    }
                    *staged_candidate = std::move(parsed);
                    res.push_back(WasmValue::MakeI32(0));
                    return ErrorCode::SUCCESS;
                });
        }
    }
}

ErrorCode WasmSandboxHost::Instantiate(
        const WasmBytecodeModule& module,
        WasmSandboxInstance& sandbox,
        uint16_t max_pages_cap,
        std::string* diag) {
    module_ = &module;
    sandbox_ = &sandbox;
    instantiated_ = false;
    instructions_executed_ = 0;

    // Enforce module memory sizing within host limit.
    const uint16_t cap = (std::min)(max_pages_cap, kMaxWasmPagesAllowed);
    const uint16_t needed_init = module.HasMemory() ? module.InitialMemoryPages() : 1u;
    const uint16_t mod_max = module.HasMemory() ? (std::min)(module.MaxMemoryPages(), cap) : cap;
    if (needed_init > cap) {
        if (diag) *diag = "Module initial linear memory exceeds host max_memory_bytes cap";
        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
    sandbox.GetMemory().SetMaxAllowedPages(mod_max);
    if (sandbox.GetMemory().AllocatedPages() < needed_init) {
        const uint16_t delta = static_cast<uint16_t>(needed_init - sandbox.GetMemory().AllocatedPages());
        if (sandbox.GetMemory().GrowPages(delta) < 0) {
            if (diag) *diag = "Failed to allocate initial module memory pages";
            return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
        }
    }

    // Resolve imported functions.
    resolved_imports_.clear();
    for (const auto& imp : module.Imports()) {
        if (imp.kind == WasmImportKind::FUNC) {
            const HostImportCallback* found = nullptr;
            for (const auto& reg : host_imports_) {
                if (reg.module == imp.module && reg.name == imp.name) {
                    found = &reg.callback;
                    break;
                }
            }
            if (found == nullptr) {
                if (diag) *diag = "Missing host import: " + imp.module + "." + imp.name;
                return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            }
            resolved_imports_.push_back(*found);
        }
    }

    // Initialize globals.
    globals_.clear();
    for (uint32_t ig = 0; ig < module.ImportedGlobalCount(); ++ig) {
        globals_.push_back(WasmValue::MakeI32(0));
    }
    for (const auto& g : module.Globals()) {
        WasmValue v = g.init_value;
        if (g.init_from_global) {
            if (g.init_global_index >= globals_.size()) {
                if (diag) *diag = "Global initializer out of range";
                return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            }
            v = globals_[g.init_global_index];
        }
        globals_.push_back(v);
    }

    // Initialize table elements.
    table_funcs_.assign(module.TableInitialSize(), std::nullopt);
    for (const auto& el : module.Elements()) {
        const uint32_t off = el.offset_from_global
            ? (el.offset_global_index < globals_.size() ? globals_[el.offset_global_index].AsU32() : 0u)
            : el.offset;
        if (static_cast<uint64_t>(off) + el.func_indices.size() > table_funcs_.size()) {
            table_funcs_.resize(static_cast<size_t>(off) + el.func_indices.size(), std::nullopt);
        }
        for (size_t k = 0; k < el.func_indices.size(); ++k) {
            table_funcs_[static_cast<size_t>(off) + k] = el.func_indices[k];
        }
    }

    // Load active Data segments into WasmLinearMemory with strict bounds checking.
    for (const auto& seg : module.DataSegments()) {
        const uint32_t off = seg.offset_from_global
            ? (seg.offset_global_index < globals_.size() ? globals_[seg.offset_global_index].AsU32() : 0u)
            : seg.offset;
        if (!sandbox.GetMemory().IsRangeValid(off, static_cast<uint32_t>(seg.bytes.size()))) {
            if (diag) *diag = "Active data segment writes outside allocated linear memory";
            return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
        }
        if (!seg.bytes.empty()) {
            static_cast<void>(sandbox.GetMemory().WriteBytes(
                off, seg.bytes.data(), static_cast<uint32_t>(seg.bytes.size())));
        }
    }

    sandbox.SyncPOD();
    instantiated_ = true;

    if (module.StartFunc().has_value()) {
        std::vector<WasmValue> empty_res;
        const ErrorCode start_rc = CallFunctionIndex(*module.StartFunc(), {}, empty_res, diag, 256u);
        if (start_rc != ErrorCode::SUCCESS) {
            instantiated_ = false;
            return start_rc;
        }
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WasmSandboxHost::CallExport(
        std::string_view export_name,
        std::span<const WasmValue> args,
        std::vector<WasmValue>& out_results,
        std::string* diag,
        uint32_t max_call_depth) {
    if (!instantiated_ || module_ == nullptr || sandbox_ == nullptr) {
        if (diag) *diag = "WasmSandboxHost not instantiated";
        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
    const auto exp_idx = module_->FindExportedFunc(export_name);
    if (!exp_idx.has_value()) {
        if (diag) *diag = "Exported Wasm function not found: " + std::string(export_name);
        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
    return CallFunctionIndex(*exp_idx, args, out_results, diag, max_call_depth);
}

ErrorCode WasmSandboxHost::CallFunctionIndex(
        uint32_t func_idx,
        std::span<const WasmValue> args,
        std::vector<WasmValue>& out_results,
        std::string* diag,
        uint32_t max_call_depth
    ) {
    out_results.clear();
    if (sandbox_->State() != ModRuntimeState::STATE_ACTIVE_RUNNING) {
        if (diag) *diag = "Sandbox instance is not active";
        return sandbox_->LastTrapCode() != ErrorCode::SUCCESS
            ? sandbox_->LastTrapCode()
            : ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
    const auto& ftype = module_->GetFuncTypeByIndex(func_idx);
    if (args.size() != ftype.params.size()) {
        if (diag) *diag = "Argument count mismatch for Wasm function call";
        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
    if (max_call_depth == 0u) {
        sandbox_->OnTrapTriggered(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
        if (diag) *diag = "Wasm call stack depth limit exceeded";
        return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }

    const uint32_t imp_cnt = static_cast<uint32_t>(module_->ImportedFuncTypes().size());
    if (func_idx < imp_cnt) {
        return resolved_imports_[func_idx](*sandbox_, args, out_results, diag);
    }

    const WasmDefinedFunc& fn = module_->DefinedFuncs()[func_idx - imp_cnt];
    std::vector<WasmValue> locals;
    locals.reserve(ftype.params.size() + fn.locals.size());
    locals.insert(locals.end(), args.begin(), args.end());
    for (const auto lt : fn.locals) {
        locals.push_back(WasmValue{lt, 0ULL});
    }

    std::vector<WasmValue> vstack;
    std::vector<CtrlLabel> lstack;
    const uint32_t fn_end_pc = static_cast<uint32_t>(fn.code.size() - 1u);
    lstack.push_back(CtrlLabel{
        0xFFu, 0u, fn_end_pc, static_cast<uint32_t>(ftype.results.size()), 0u});

    auto trap_fail = [&](ErrorCode code, std::string_view msg) -> ErrorCode {
        if (sandbox_->State() == ModRuntimeState::STATE_ACTIVE_RUNNING) {
            sandbox_->OnTrapTriggered(code);
        }
        if (diag) *diag = std::string(msg);
        return code;
    };

    auto charge = [&](uint64_t cost) -> bool {
        ++instructions_executed_;
        return sandbox_->ConsumeFuel(cost);
    };

    auto pop_val = [&](WasmValue& out) -> bool {
        if (vstack.empty()) return false;
        out = vstack.back();
        vstack.pop_back();
        return true;
    };

    auto do_branch = [&](uint32_t depth, uint32_t& io_pc, bool& out_return_fn) -> bool {
        if (depth >= lstack.size()) return false;
        const size_t target_idx = lstack.size() - 1u - depth;
        const CtrlLabel target = lstack[target_idx];
        std::vector<WasmValue> carried;
        if (target.br_arity > 0u) {
            if (vstack.size() < target.stack_height + target.br_arity) return false;
            carried.assign(vstack.end() - static_cast<ptrdiff_t>(target.br_arity), vstack.end());
        }
        vstack.resize(target.stack_height);
        vstack.insert(vstack.end(), carried.begin(), carried.end());

        if (target.kind == 0x03u) { // loop: re-enter right after 'loop' instruction
            lstack.resize(target_idx + 1u);
            io_pc = target.start_pc + 1u;
            return true;
        }
        lstack.resize(target_idx);
        if (target.kind == 0xFFu) {
            out_return_fn = true;
            return true;
        }
        io_pc = target.end_pc + 1u;
        return true;
    };

    auto read_mem = [&](uint32_t ea, uint32_t width, void* dst) -> bool {
        if (!charge(FuelCost::kMemoryAccess)) return false;
        if (!sandbox_->GetMemory().ReadBytes(ea, dst, width)) {
            static_cast<void>(trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Out-of-bounds Wasm linear memory load"));
            return false;
        }
        return true;
    };

    auto write_mem = [&](uint32_t ea, uint32_t width, const void* src) -> bool {
        if (!charge(FuelCost::kMemoryAccess)) return false;
        if (!sandbox_->GetMemory().WriteBytes(ea, src, width)) {
            static_cast<void>(trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Out-of-bounds Wasm linear memory store"));
            return false;
        }
        return true;
    };

    uint32_t pc = 0;
    while (pc < fn.code.size()) {
        const auto& ins = fn.code[pc];
        const uint8_t op = ins.opcode;
        switch (op) {
            case 0x00u: { // unreachable
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Executed Wasm unreachable instruction");
            }
            case 0x01u: { // nop
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                ++pc;
                break;
            }
            case 0x02u: { // block
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                const size_t base = vstack.size() >= ins.param_arity ? vstack.size() - ins.param_arity : 0u;
                lstack.push_back(CtrlLabel{0x02u, pc, ins.end_pc, ins.result_arity, base});
                ++pc;
                break;
            }
            case 0x03u: { // loop
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                const size_t base = vstack.size() >= ins.param_arity ? vstack.size() - ins.param_arity : 0u;
                lstack.push_back(CtrlLabel{0x03u, pc, ins.end_pc, ins.param_arity, base});
                ++pc;
                break;
            }
            case 0x04u: { // if
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                WasmValue cond;
                if (!pop_val(cond)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on 'if'");
                if (cond.AsI32() != 0) {
                    const size_t base = vstack.size() >= ins.param_arity ? vstack.size() - ins.param_arity : 0u;
                    lstack.push_back(CtrlLabel{0x04u, pc, ins.end_pc, ins.result_arity, base});
                    ++pc;
                } else if (ins.else_pc != 0u) {
                    const size_t base = vstack.size() >= ins.param_arity ? vstack.size() - ins.param_arity : 0u;
                    lstack.push_back(CtrlLabel{0x04u, pc, ins.end_pc, ins.result_arity, base});
                    pc = ins.else_pc + 1u;
                } else {
                    pc = ins.end_pc + 1u;
                }
                break;
            }
            case 0x05u: { // else (reached at end of true branch)
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                if (lstack.size() <= 1u) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Control stack underflow at else");
                lstack.pop_back();
                pc = ins.end_pc + 1u;
                break;
            }
            case 0x0Bu: { // end
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                if (lstack.empty()) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Control stack underflow at end");
                const auto top = lstack.back();
                lstack.pop_back();
                if (top.kind == 0xFFu) {
                    if (vstack.size() < ftype.results.size()) {
                        return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Missing return value on stack");
                    }
                    out_results.assign(vstack.end() - static_cast<ptrdiff_t>(ftype.results.size()), vstack.end());
                    return ErrorCode::SUCCESS;
                }
                ++pc;
                break;
            }
            case 0x0Cu: { // br
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                bool ret = false;
                if (!do_branch(ins.imm0, pc, ret)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid branch target");
                }
                if (ret) {
                    out_results.assign(vstack.end() - static_cast<ptrdiff_t>(ftype.results.size()), vstack.end());
                    return ErrorCode::SUCCESS;
                }
                break;
            }
            case 0x0Du: { // br_if
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                WasmValue cond;
                if (!pop_val(cond)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on br_if");
                if (cond.AsI32() != 0) {
                    bool ret = false;
                    if (!do_branch(ins.imm0, pc, ret)) {
                        return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid br_if target");
                    }
                    if (ret) {
                        out_results.assign(vstack.end() - static_cast<ptrdiff_t>(ftype.results.size()), vstack.end());
                        return ErrorCode::SUCCESS;
                    }
                } else {
                    ++pc;
                }
                break;
            }
            case 0x0Eu: { // br_table
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                WasmValue idx_v;
                if (!pop_val(idx_v)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on br_table");
                const auto& tbl = fn.br_tables[ins.imm0];
                const uint32_t u = idx_v.AsU32();
                const uint32_t depth = (u < tbl.size() - 1u) ? tbl[u] : tbl.back();
                bool ret = false;
                if (!do_branch(depth, pc, ret)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid br_table target");
                }
                if (ret) {
                    out_results.assign(vstack.end() - static_cast<ptrdiff_t>(ftype.results.size()), vstack.end());
                    return ErrorCode::SUCCESS;
                }
                break;
            }
            case 0x0Fu: { // return
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                if (vstack.size() < ftype.results.size()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Missing return value on stack");
                }
                out_results.assign(vstack.end() - static_cast<ptrdiff_t>(ftype.results.size()), vstack.end());
                return ErrorCode::SUCCESS;
            }
            case 0x10u: { // call
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                if (ins.imm0 >= module_->TotalFuncCount()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid call function index");
                }
                const auto& callee_t = module_->GetFuncTypeByIndex(ins.imm0);
                if (vstack.size() < callee_t.params.size()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on call");
                }
                std::vector<WasmValue> cargs(
                    vstack.end() - static_cast<ptrdiff_t>(callee_t.params.size()), vstack.end());
                vstack.resize(vstack.size() - callee_t.params.size());
                std::vector<WasmValue> cres;
                const ErrorCode rc = CallFunctionIndex(ins.imm0, cargs, cres, diag, max_call_depth - 1u);
                if (rc != ErrorCode::SUCCESS) {
                    if (sandbox_->State() == ModRuntimeState::STATE_ACTIVE_RUNNING) {
                        sandbox_->OnTrapTriggered(rc);
                    }
                    return rc;
                }
                vstack.insert(vstack.end(), cres.begin(), cres.end());
                ++pc;
                break;
            }
            case 0x11u: { // call_indirect
                if (!charge(FuelCost::kControlFlow)) return sandbox_->LastTrapCode();
                WasmValue tidx_v;
                if (!pop_val(tidx_v)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on call_indirect");
                const uint32_t elem = tidx_v.AsU32();
                if (elem >= table_funcs_.size() || !table_funcs_[elem].has_value()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Uninitialized indirect call table slot");
                }
                const uint32_t fidx = *table_funcs_[elem];
                const auto& expected_t = module_->Types()[ins.imm0];
                const auto& actual_t = module_->GetFuncTypeByIndex(fidx);
                if (!(expected_t == actual_t)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Indirect call signature mismatch");
                }
                if (vstack.size() < actual_t.params.size()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on call_indirect args");
                }
                std::vector<WasmValue> cargs(
                    vstack.end() - static_cast<ptrdiff_t>(actual_t.params.size()), vstack.end());
                vstack.resize(vstack.size() - actual_t.params.size());
                std::vector<WasmValue> cres;
                const ErrorCode rc = CallFunctionIndex(fidx, cargs, cres, diag, max_call_depth - 1u);
                if (rc != ErrorCode::SUCCESS) {
                    if (sandbox_->State() == ModRuntimeState::STATE_ACTIVE_RUNNING) {
                        sandbox_->OnTrapTriggered(rc);
                    }
                    return rc;
                }
                vstack.insert(vstack.end(), cres.begin(), cres.end());
                ++pc;
                break;
            }
            case 0x1Au: { // drop
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                WasmValue unused;
                if (!pop_val(unused)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on drop");
                ++pc;
                break;
            }
            case 0x1Bu: { // select
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                WasmValue c, v2, v1;
                if (!pop_val(c) || !pop_val(v2) || !pop_val(v1)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on select");
                }
                vstack.push_back(c.AsI32() != 0 ? v1 : v2);
                ++pc;
                break;
            }
            case 0x20u: { // local.get
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                if (ins.imm0 >= locals.size()) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Local index out of range");
                vstack.push_back(locals[ins.imm0]);
                ++pc;
                break;
            }
            case 0x21u: { // local.set
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                WasmValue v;
                if (ins.imm0 >= locals.size() || !pop_val(v)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid local.set");
                }
                locals[ins.imm0] = v;
                ++pc;
                break;
            }
            case 0x22u: { // local.tee
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                if (ins.imm0 >= locals.size() || vstack.empty()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid local.tee");
                }
                locals[ins.imm0] = vstack.back();
                ++pc;
                break;
            }
            case 0x23u: { // global.get
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                if (ins.imm0 >= globals_.size()) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Global index out of range");
                vstack.push_back(globals_[ins.imm0]);
                ++pc;
                break;
            }
            case 0x24u: { // global.set
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                WasmValue v;
                if (ins.imm0 >= globals_.size() || !pop_val(v)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Invalid global.set");
                }
                globals_[ins.imm0] = v;
                ++pc;
                break;
            }
            // Memory loads
            case 0x28u: case 0x29u: case 0x2Au: case 0x2Bu:
            case 0x2Cu: case 0x2Du: case 0x2Eu: case 0x2Fu:
            case 0x30u: case 0x31u: case 0x32u: case 0x33u:
            case 0x34u: case 0x35u: {
                WasmValue base;
                if (!pop_val(base)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on load");
                const uint64_t ea64 = static_cast<uint64_t>(base.AsU32()) + static_cast<uint64_t>(ins.imm1);
                if (ea64 > std::numeric_limits<uint32_t>::max()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Effective address overflow");
                }
                const uint32_t ea = static_cast<uint32_t>(ea64);
                if (op == 0x28u) { uint32_t d = 0; if (!read_mem(ea, 4, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeU32(d)); }
                else if (op == 0x29u) { uint64_t d = 0; if (!read_mem(ea, 8, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeU64(d)); }
                else if (op == 0x2Au) { uint32_t d = 0; if (!read_mem(ea, 4, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue{WasmValType::F32, d}); }
                else if (op == 0x2Bu) { uint64_t d = 0; if (!read_mem(ea, 8, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue{WasmValType::F64, d}); }
                else if (op == 0x2Cu) { int8_t d = 0; if (!read_mem(ea, 1, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI32(d)); }
                else if (op == 0x2Du) { uint8_t d = 0; if (!read_mem(ea, 1, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI32(d)); }
                else if (op == 0x2Eu) { int16_t d = 0; if (!read_mem(ea, 2, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI32(d)); }
                else if (op == 0x2Fu) { uint16_t d = 0; if (!read_mem(ea, 2, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI32(d)); }
                else if (op == 0x30u) { int8_t d = 0; if (!read_mem(ea, 1, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI64(d)); }
                else if (op == 0x31u) { uint8_t d = 0; if (!read_mem(ea, 1, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI64(d)); }
                else if (op == 0x32u) { int16_t d = 0; if (!read_mem(ea, 2, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI64(d)); }
                else if (op == 0x33u) { uint16_t d = 0; if (!read_mem(ea, 2, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI64(d)); }
                else if (op == 0x34u) { int32_t d = 0; if (!read_mem(ea, 4, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeI64(d)); }
                else if (op == 0x35u) { uint32_t d = 0; if (!read_mem(ea, 4, &d)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; vstack.push_back(WasmValue::MakeU64(d)); }
                ++pc;
                break;
            }
            // Memory stores
            case 0x36u: case 0x37u: case 0x38u: case 0x39u:
            case 0x3Au: case 0x3Bu: case 0x3Cu: case 0x3Du: case 0x3Eu: {
                WasmValue val, base;
                if (!pop_val(val) || !pop_val(base)) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on store");
                }
                const uint64_t ea64 = static_cast<uint64_t>(base.AsU32()) + static_cast<uint64_t>(ins.imm1);
                if (ea64 > std::numeric_limits<uint32_t>::max()) {
                    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Effective store address overflow");
                }
                const uint32_t ea = static_cast<uint32_t>(ea64);
                if (op == 0x36u || op == 0x38u) {
                    const uint32_t v = val.AsU32();
                    if (!write_mem(ea, 4, &v)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                } else if (op == 0x37u || op == 0x39u) {
                    const uint64_t v = val.AsU64();
                    if (!write_mem(ea, 8, &v)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                } else if (op == 0x3Au || op == 0x3Cu) {
                    const uint8_t v = static_cast<uint8_t>(val.AsU64() & 0xFFULL);
                    if (!write_mem(ea, 1, &v)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                } else if (op == 0x3Bu || op == 0x3Du) {
                    const uint16_t v = static_cast<uint16_t>(val.AsU64() & 0xFFFFULL);
                    if (!write_mem(ea, 2, &v)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                } else { // 0x3Eu i64.store32
                    const uint32_t v = static_cast<uint32_t>(val.AsU64() & 0xFFFFFFFFULL);
                    if (!write_mem(ea, 4, &v)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
                }
                ++pc;
                break;
            }
            case 0x3Fu: { // memory.size
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                vstack.push_back(WasmValue::MakeI32(static_cast<int32_t>(sandbox_->GetMemory().AllocatedPages())));
                ++pc;
                break;
            }
            case 0x40u: { // memory.grow
                if (!charge(FuelCost::kMemoryAccess)) return sandbox_->LastTrapCode();
                WasmValue delta;
                if (!pop_val(delta)) return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Stack underflow on memory.grow");
                const uint32_t d = delta.AsU32();
                const int32_t prev = (d > 65535u) ? -1 : sandbox_->GetMemory().GrowPages(static_cast<uint16_t>(d));
                sandbox_->SyncPOD();
                vstack.push_back(WasmValue::MakeI32(prev));
                ++pc;
                break;
            }
            case 0x41u: {
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                vstack.push_back(WasmValue{WasmValType::I32, ins.raw_const});
                ++pc;
                break;
            }
            case 0x42u: {
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                vstack.push_back(WasmValue{WasmValType::I64, ins.raw_const});
                ++pc;
                break;
            }
            case 0x43u: {
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                vstack.push_back(WasmValue{WasmValType::F32, ins.raw_const});
                ++pc;
                break;
            }
            case 0x44u: {
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                vstack.push_back(WasmValue{WasmValType::F64, ins.raw_const});
                ++pc;
                break;
            }
            default: {
                if (!charge(FuelCost::kScalarMathOp)) return sandbox_->LastTrapCode();
                ErrorCode math_rc = ExecuteNumericOp(op, vstack);
                if (math_rc != ErrorCode::SUCCESS) {
                    return trap_fail(math_rc, "Wasm numeric instruction trapped");
                }
                ++pc;
                break;
            }
        }
    }

    return trap_fail(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION, "Wasm instruction pointer fell off function body");
}

ErrorCode WasmSandboxHost::ExecuteNumericOp(uint8_t op, std::vector<WasmValue>& st) noexcept {
    using namespace wasm_vm_detail;
    auto pop1 = [&](WasmValue& a) -> bool {
        if (st.empty()) return false;
        a = st.back();
        st.pop_back();
        return true;
    };
    auto pop2 = [&](WasmValue& a, WasmValue& b) -> bool {
        if (st.size() < 2u) return false;
        b = st.back();
        st.pop_back();
        a = st.back();
        st.pop_back();
        return true;
    };

    switch (op) {
        // i32 / i64 comparisons
        case 0x45u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() == 0 ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x46u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() == b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x47u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() != b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x48u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() < b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x49u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU32() < b.AsU32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Au: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() > b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Bu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU32() > b.AsU32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Cu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() <= b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Du: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU32() <= b.AsU32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Eu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() >= b.AsI32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x4Fu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU32() >= b.AsU32() ? 1 : 0)); return ErrorCode::SUCCESS; }

        case 0x50u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() == 0 ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x51u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() == b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x52u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() != b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x53u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() < b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x54u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU64() < b.AsU64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x55u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() > b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x56u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU64() > b.AsU64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x57u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() <= b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x58u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU64() <= b.AsU64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x59u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI64() >= b.AsI64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x5Au: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsU64() >= b.AsU64() ? 1 : 0)); return ErrorCode::SUCCESS; }

        // f32 / f64 comparisons
        case 0x5Bu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() == b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x5Cu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() != b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x5Du: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() < b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x5Eu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() > b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x5Fu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() <= b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x60u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF32() >= b.AsF32() ? 1 : 0)); return ErrorCode::SUCCESS; }

        case 0x61u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() == b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x62u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() != b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x63u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() < b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x64u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() > b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x65u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() <= b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }
        case 0x66u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsF64() >= b.AsF64() ? 1 : 0)); return ErrorCode::SUCCESS; }

        // i32 arithmetic & bitwise
        case 0x67u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(std::countl_zero(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0x68u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(std::countr_zero(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0x69u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(std::popcount(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0x6Au: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() + b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x6Bu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() - b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x6Cu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() * b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x6Du: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            const int32_t x = a.AsI32(), y = b.AsI32();
            if (y == 0 || (x == (std::numeric_limits<int32_t>::min)() && y == -1)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeI32(x / y));
            return ErrorCode::SUCCESS;
        }
        case 0x6Eu: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            if (b.AsU32() == 0u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeU32(a.AsU32() / b.AsU32()));
            return ErrorCode::SUCCESS;
        }
        case 0x6Fu: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            const int32_t x = a.AsI32(), y = b.AsI32();
            if (y == 0) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeI32((x == (std::numeric_limits<int32_t>::min)() && y == -1) ? 0 : (x % y)));
            return ErrorCode::SUCCESS;
        }
        case 0x70u: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            if (b.AsU32() == 0u) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeU32(a.AsU32() % b.AsU32()));
            return ErrorCode::SUCCESS;
        }
        case 0x71u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() & b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x72u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() | b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x73u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() ^ b.AsU32())); return ErrorCode::SUCCESS; }
        case 0x74u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() << (b.AsU32() & 31u))); return ErrorCode::SUCCESS; }
        case 0x75u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(a.AsI32() >> (b.AsU32() & 31u))); return ErrorCode::SUCCESS; }
        case 0x76u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(a.AsU32() >> (b.AsU32() & 31u))); return ErrorCode::SUCCESS; }
        case 0x77u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(std::rotl(a.AsU32(), static_cast<int>(b.AsU32() & 31u)))); return ErrorCode::SUCCESS; }
        case 0x78u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(std::rotr(a.AsU32(), static_cast<int>(b.AsU32() & 31u)))); return ErrorCode::SUCCESS; }

        // i64 arithmetic & bitwise
        case 0x79u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(std::countl_zero(a.AsU64()))); return ErrorCode::SUCCESS; }
        case 0x7Au: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(std::countr_zero(a.AsU64()))); return ErrorCode::SUCCESS; }
        case 0x7Bu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(std::popcount(a.AsU64()))); return ErrorCode::SUCCESS; }
        case 0x7Cu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() + b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x7Du: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() - b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x7Eu: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() * b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x7Fu: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            const int64_t x = a.AsI64(), y = b.AsI64();
            if (y == 0 || (x == (std::numeric_limits<int64_t>::min)() && y == -1)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeI64(x / y));
            return ErrorCode::SUCCESS;
        }
        case 0x80u: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            if (b.AsU64() == 0ULL) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeU64(a.AsU64() / b.AsU64()));
            return ErrorCode::SUCCESS;
        }
        case 0x81u: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            const int64_t x = a.AsI64(), y = b.AsI64();
            if (y == 0) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeI64((x == (std::numeric_limits<int64_t>::min)() && y == -1) ? 0 : (x % y)));
            return ErrorCode::SUCCESS;
        }
        case 0x82u: {
            WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            if (b.AsU64() == 0ULL) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
            st.push_back(WasmValue::MakeU64(a.AsU64() % b.AsU64()));
            return ErrorCode::SUCCESS;
        }
        case 0x83u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() & b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x84u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() | b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x85u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() ^ b.AsU64())); return ErrorCode::SUCCESS; }
        case 0x86u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() << (b.AsU64() & 63ULL))); return ErrorCode::SUCCESS; }
        case 0x87u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(a.AsI64() >> (b.AsU64() & 63ULL))); return ErrorCode::SUCCESS; }
        case 0x88u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(a.AsU64() >> (b.AsU64() & 63ULL))); return ErrorCode::SUCCESS; }
        case 0x89u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(std::rotl(a.AsU64(), static_cast<int>(b.AsU64() & 63ULL)))); return ErrorCode::SUCCESS; }
        case 0x8Au: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(std::rotr(a.AsU64(), static_cast<int>(b.AsU64() & 63ULL)))); return ErrorCode::SUCCESS; }

        // f32 ops
        case 0x8Bu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F32, a.raw & 0x7FFFFFFFULL}); return ErrorCode::SUCCESS; }
        case 0x8Cu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F32, a.raw ^ 0x80000000ULL}); return ErrorCode::SUCCESS; }
        case 0x8Du: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(std::ceil(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x8Eu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(std::floor(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x8Fu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(std::trunc(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x90u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(WasmNearest(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x91u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(std::sqrt(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x92u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(a.AsF32() + b.AsF32())); return ErrorCode::SUCCESS; }
        case 0x93u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(a.AsF32() - b.AsF32())); return ErrorCode::SUCCESS; }
        case 0x94u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(a.AsF32() * b.AsF32())); return ErrorCode::SUCCESS; }
        case 0x95u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(a.AsF32() / b.AsF32())); return ErrorCode::SUCCESS; }
        case 0x96u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(WasmMin(a.AsF32(), b.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x97u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(WasmMax(a.AsF32(), b.AsF32()))); return ErrorCode::SUCCESS; }
        case 0x98u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F32, (a.raw & 0x7FFFFFFFULL) | (b.raw & 0x80000000ULL)}); return ErrorCode::SUCCESS; }

        // f64 ops
        case 0x99u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F64, a.raw & 0x7FFFFFFFFFFFFFFFULL}); return ErrorCode::SUCCESS; }
        case 0x9Au: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F64, a.raw ^ 0x8000000000000000ULL}); return ErrorCode::SUCCESS; }
        case 0x9Bu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(std::ceil(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0x9Cu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(std::floor(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0x9Du: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(std::trunc(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0x9Eu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(WasmNearest(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0x9Fu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(std::sqrt(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0xA0u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(a.AsF64() + b.AsF64())); return ErrorCode::SUCCESS; }
        case 0xA1u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(a.AsF64() - b.AsF64())); return ErrorCode::SUCCESS; }
        case 0xA2u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(a.AsF64() * b.AsF64())); return ErrorCode::SUCCESS; }
        case 0xA3u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(a.AsF64() / b.AsF64())); return ErrorCode::SUCCESS; }
        case 0xA4u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(WasmMin(a.AsF64(), b.AsF64()))); return ErrorCode::SUCCESS; }
        case 0xA5u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(WasmMax(a.AsF64(), b.AsF64()))); return ErrorCode::SUCCESS; }
        case 0xA6u: { WasmValue a, b; if (!pop2(a, b)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F64, (a.raw & 0x7FFFFFFFFFFFFFFFULL) | (b.raw & 0x8000000000000000ULL)}); return ErrorCode::SUCCESS; }

        // Conversions & reinterpretations
        case 0xA7u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(static_cast<int32_t>(a.AsI64()))); return ErrorCode::SUCCESS; }
        case 0xA8u: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const int32_t r = TruncF32ToInt<int32_t>(a.AsF32(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(r)); return ErrorCode::SUCCESS; }
        case 0xA9u: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const uint32_t r = TruncF32ToInt<uint32_t>(a.AsF32(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(r)); return ErrorCode::SUCCESS; }
        case 0xAAu: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const int32_t r = TruncF64ToInt<int32_t>(a.AsF64(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI32(r)); return ErrorCode::SUCCESS; }
        case 0xABu: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const uint32_t r = TruncF64ToInt<uint32_t>(a.AsF64(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU32(r)); return ErrorCode::SUCCESS; }
        case 0xACu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(static_cast<int64_t>(a.AsI32()))); return ErrorCode::SUCCESS; }
        case 0xADu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(static_cast<uint64_t>(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0xAEu: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const int64_t r = TruncF32ToInt<int64_t>(a.AsF32(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(r)); return ErrorCode::SUCCESS; }
        case 0xAFu: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const uint64_t r = TruncF32ToInt<uint64_t>(a.AsF32(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(r)); return ErrorCode::SUCCESS; }
        case 0xB0u: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const int64_t r = TruncF64ToInt<int64_t>(a.AsF64(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeI64(r)); return ErrorCode::SUCCESS; }
        case 0xB1u: { WasmValue a; bool ok = false; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; const uint64_t r = TruncF64ToInt<uint64_t>(a.AsF64(), ok); if (!ok) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeU64(r)); return ErrorCode::SUCCESS; }
        case 0xB2u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(static_cast<float>(a.AsI32()))); return ErrorCode::SUCCESS; }
        case 0xB3u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(static_cast<float>(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0xB4u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(static_cast<float>(a.AsI64()))); return ErrorCode::SUCCESS; }
        case 0xB5u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(static_cast<float>(a.AsU64()))); return ErrorCode::SUCCESS; }
        case 0xB6u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF32(static_cast<float>(a.AsF64()))); return ErrorCode::SUCCESS; }
        case 0xB7u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(static_cast<double>(a.AsI32()))); return ErrorCode::SUCCESS; }
        case 0xB8u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(static_cast<double>(a.AsU32()))); return ErrorCode::SUCCESS; }
        case 0xB9u: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(static_cast<double>(a.AsI64()))); return ErrorCode::SUCCESS; }
        case 0xBAu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(static_cast<double>(a.AsU64()))); return ErrorCode::SUCCESS; }
        case 0xBBu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue::MakeF64(static_cast<double>(a.AsF32()))); return ErrorCode::SUCCESS; }
        case 0xBCu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::I32, a.raw & 0xFFFFFFFFULL}); return ErrorCode::SUCCESS; }
        case 0xBDu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::I64, a.raw}); return ErrorCode::SUCCESS; }
        case 0xBEu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F32, a.raw & 0xFFFFFFFFULL}); return ErrorCode::SUCCESS; }
        case 0xBFu: { WasmValue a; if (!pop1(a)) return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION; st.push_back(WasmValue{WasmValType::F64, a.raw}); return ErrorCode::SUCCESS; }
        default:
            return ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
    }
}

WasmDriverAdapter::WasmDriverAdapter(
        std::shared_ptr<const WasmBytecodeModule> module,
        uint32_t mod_id,
        uint64_t fuel_budget,
        const IEntityStateSnapshotProvider* state_provider,
        std::string entry_export): module_(std::move(module)),
          mod_id_(mod_id),
          fuel_budget_(fuel_budget),
          state_provider_(state_provider),
          entry_export_(std::move(entry_export)) {}

ErrorCode WasmDriverAdapter::Initialize(const driver::WorldDriverInitParams& params) noexcept {
    try {
        capability_key_ = params.capability_key;
        priority_ = params.priority;
        if (!module_) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        const uint16_t init_pages = module_->HasMemory()
            ? (std::max<uint16_t>)(1u, module_->InitialMemoryPages())
            : 1u;
        sandbox_ = std::make_unique<WasmSandboxInstance>(mod_id_, 0u, init_pages, fuel_budget_);
        host_ = std::make_unique<WasmSandboxHost>();
        initialized_ = true;
        return ErrorCode::SUCCESS;
    } catch (...) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
}

ErrorCode WasmDriverAdapter::Step(
        const driver::WorldDriverContext& ctx,
        driver::WorldPatchBatch& out_patches
    ) noexcept {
    if (!initialized_ || !module_ || !sandbox_ || !host_) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
    try {
        sandbox_->BeginTick();
        driver::WorldPatchBatch staged;
        WasmFFIBindingManager ffi(*sandbox_, staged, state_provider_);
        host_->ClearHostImports();
        host_->BindWorldLoomHostImports(&ffi, {}, nullptr, ctx.execution_tick);
        if (host_->Instantiate(*module_, *sandbox_) != ErrorCode::SUCCESS) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
        std::vector<WasmValue> results;
        const std::array<WasmValue, 1> args{WasmValue::MakeI64(static_cast<int64_t>(ctx.execution_tick))};
        const ErrorCode rc = host_->CallExport(entry_export_, args, results);
        if (rc != ErrorCode::SUCCESS) {
            return rc;
        }
        if (!results.empty() && results[0].AsI32() < 0) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
        for (const auto& p : staged.Patches()) {
            if (!out_patches.Push(p)) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
        }
        sandbox_->EndTickSuccess();
        return ErrorCode::SUCCESS;
    } catch (...) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
}

ErrorCode WasmDriverAdapter::Shutdown() noexcept {
    initialized_ = false;
    host_.reset();
    sandbox_.reset();
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::package
