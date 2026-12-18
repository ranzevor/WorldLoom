#pragma once

#include "types.hpp"
#include <string_view>

namespace worldloom::core {

enum class ErrorCode : u32 {
    SUCCESS = 0x00000000,

    // ==========================================
    // 0x1000 ~ 0x1FFF: Layer-K 内核代数与存储错误
    // ==========================================
    ERR_HANDLE_INVALID_INDEX           = 0x00001001,
    ERR_HANDLE_GENERATION_MISMATCH     = 0x00001002,
    ERR_HANDLE_POOL_EXHAUSTED          = 0x00001003,
    ERR_SPARSE_SET_OUT_OF_BOUNDS       = 0x00001010,
    ERR_SPARSE_SET_COMPONENT_NOT_FOUND = 0x00001011,
    ERR_CSR_NODE_NOT_FOUND             = 0x00001020,
    ERR_CSR_EDGE_CAPACITY_EXCEEDED     = 0x00001021,
    ERR_MRO_CYCLIC_INHERITANCE         = 0x00001030,
    ERR_MRO_INCONSISTENT_HIERARCHY     = 0x00001031,
    ERR_CLASS_REVISION_CONTENT_CONFLICT = 0x00001032,
    ERR_STATE_DERIVATION_BIT_MISMATCH  = 0x00001040,
    ERR_OCC_CONFLICT                   = 0x00001050,
    ERR_OCC_VALIDATION_FAILED          = 0x00001051,
    ERR_ODE_SOLVER_DIVERGENCE          = 0x00001060,
    ERR_WAL_CRC_MISMATCH               = 0x00001070,
    ERR_WAL_WRITE_FAILED               = 0x00001071,
    ERR_WAL_REPLAY_CORRUPTED           = 0x00001072,
    ERR_WAL_ALLOCATION_FAILED         = 0x00001073,
    ERR_WAL_CAPACITY_EXCEEDED          = 0x00001074,
    ERR_WAL_CLOSE_FAILED              = 0x00001075,
    ERR_WAL_SEQUENCE_INVALID          = 0x00001076,
    // DS3 世界运行时基础契约错误
    ERR_WORLD_INVALID_ID               = 0x00001080,
    ERR_WORLD_ENTITY_NOT_FOUND         = 0x00001081,
    ERR_WORLD_RULE_NOT_FOUND           = 0x00001082,
    ERR_WORLD_STALE_REVISION           = 0x00001083,
    ERR_WORLD_TIME_REGRESSION          = 0x00001084,
    ERR_WORLD_ACTION_INVALID           = 0x00001085,
    ERR_WORLD_MUTATION_CONFLICT        = 0x00001086,
    ERR_WORLD_UNSUPPORTED_VALUE        = 0x00001087,
    ERR_WORLD_REVISION_EXHAUSTED        = 0x00001088,
    ERR_WORLD_REACTION_BUDGET_EXCEEDED = 0x00001089,
    ERR_WORLD_RULE_CONFLICT             = 0x0000108A,
    ERR_WORLD_ACTION_STATE_CONFLICT     = 0x0000108B,
    ERR_WORLD_RESERVATION_CONFLICT      = 0x0000108C,
    ERR_WORLD_ACTION_NOT_FOUND          = 0x0000108D,
    ERR_WORLD_REQUEST_CONFLICT          = 0x0000108E,
    ERR_WORLD_SEQUENCE_EXHAUSTED        = 0x0000108F,
    ERR_WORLD_CHECKPOINT_INVALID        = 0x00001090,
    ERR_WORLD_CHECKPOINT_VERSION        = 0x00001091,
    ERR_WORLD_CHECKPOINT_WRITE_FAILED   = 0x00001092,
    ERR_WORLD_EVENT_LOG_INVALID         = 0x00001093,
    ERR_WORLD_EVENT_LOG_TRUNCATED       = 0x00001094,
    ERR_WORLD_DEFINITION_INVALID        = 0x00001095,
    ERR_WORLD_PACKAGE_LOCK_CONFLICT     = 0x00001096,
    ERR_WORLD_PACKAGE_LOCK_INVALID      = 0x00001097,
    ERR_WORLD_PACKAGE_LOCK_VERSION      = 0x00001098,
    ERR_WORLD_PACKAGE_LOCK_READ_FAILED  = 0x00001099,
    ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED = 0x0000109A,
    ERR_WORLD_PACKAGE_PREVIEW_INVALID      = 0x0000109B,
    ERR_WORLD_PACKAGE_PREVIEW_VERSION      = 0x0000109C,
    ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED  = 0x0000109D,
    ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED = 0x0000109E,
    ERR_WORLD_PACKAGE_DRAFT_INVALID        = 0x0000109F,
    ERR_WORLD_PACKAGE_DRAFT_VERSION        = 0x000010A0,
    ERR_WORLD_PACKAGE_DRAFT_READ_FAILED    = 0x000010A1,
    ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED   = 0x000010A2,
    ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID = 0x000010A3,
    ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH = 0x000010A4,
    ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED = 0x000010A5,
    ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID = 0x000010A6,
    ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED = 0x000010A7,
    ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY = 0x000010A8,
    ERR_WORLD_PACKAGE_RELEASE_INVALID     = 0x000010A9,
    ERR_WORLD_PACKAGE_RELEASE_VERSION     = 0x000010AA,
    ERR_WORLD_PACKAGE_RELEASE_READ_FAILED = 0x000010AB,
    ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED = 0x000010AC,
    ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING = 0x000010AD,
    ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE = 0x000010AE,
    ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH = 0x000010AF,
    ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID = 0x000010B0,
    ERR_WORLD_OBSERVATION_INVALID       = 0x000010B1,
    ERR_WORLD_OBSERVATION_POLICY_REJECTED = 0x000010B2,
    ERR_WORLD_OBSERVATION_ADDRESS_MISMATCH = 0x000010B3,
    ERR_WORLD_PRESENTATION_INVALID       = 0x000010B4,
    ERR_WORLD_PRESENTATION_POLICY_REJECTED = 0x000010B5,
    ERR_WORLD_PRESENTATION_ADDRESS_MISMATCH = 0x000010B6,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID           = 0x000010B7,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION           = 0x000010B8,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED       = 0x000010B9,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED      = 0x000010BA,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT = 0x000010BB,
    ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED = 0x000010BC,
    ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_NOT_PENDING       = 0x000010BD,
    ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH  = 0x000010BE,
    ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE  = 0x000010BF,
    ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_MERGE_CONFLICT    = 0x000010C0,
    ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED  = 0x000010C1,
    ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID     = 0x000010C2,
    ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED   = 0x000010C3,
    ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED    = 0x000010C4,
    ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED       = 0x000010C5,
    ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID   = 0x000010C6,
    ERR_WORLD_PACKAGE_RESOURCE_MOUNT_NOT_FOUND     = 0x000010C7,
    ERR_WORLD_PACKAGE_INSTALLABLE_INVALID          = 0x000010C8,
    ERR_WORLD_PACKAGE_INSTALLABLE_VERSION          = 0x000010C9,
    ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED      = 0x000010CA,
    ERR_WORLD_PACKAGE_INSTALLABLE_WRITE_FAILED     = 0x000010CB,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID   = 0x000010CC,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE      = 0x000010CD,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED  = 0x000010CE,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID  = 0x000010CF,
    ERR_WORLD_PERSISTENCE_SYNC_FAILED                = 0x000010D0,
    ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED    = 0x000010D1,
    ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED    = 0x000010D2,
    ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED        = 0x000010D3,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED  = 0x000010D4,
    ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE           = 0x000010D5,
    ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT             = 0x000010D6,
    ERR_WORLD_PACKAGE_DRAFT_MERGE_BASE_MISMATCH        = 0x000010D7,
    ERR_WORLD_PACKAGE_DRAFT_MERGE_VERSION_INVALID      = 0x000010D8,
    ERR_WORLD_PACKAGE_DRAFT_MERGE_REJECTED             = 0x000010D9,
    ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID            = 0x000010DA,
    ERR_WORLD_PACKAGE_CONTENT_INDEX_MISSING_RELEASE    = 0x000010DB,
    ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED  = 0x000010DC,
    ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID              = 0x000010DD,
    ERR_WORLD_PACKAGE_RULE_SOURCE_DUPLICATE            = 0x000010DE,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID            = 0x000010DF,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC              = 0x000010E0,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_VERSION            = 0x000010E1,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_HEADER_FINGERPRINT = 0x000010E2,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED  = 0x000010E3,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED          = 0x000010E4,
    ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD    = 0x000010E5,
    ERR_WORLD_PACKAGE_SCENE_ENTITY_CAPACITY_EXCEEDED   = 0x000010E6,
    ERR_WORLD_PACKAGE_SCENE_ENTITY_DUPLICATE           = 0x000010E7,
    ERR_WORLD_PACKAGE_SCENE_FIELD_CAPACITY_EXCEEDED    = 0x000010E8,
    ERR_WORLD_PACKAGE_SCENE_FIELD_MISSING              = 0x000010E9,
    ERR_WORLD_PACKAGE_SCENE_FIELD_TYPE_UNSUPPORTED     = 0x000010EA,
    ERR_WORLD_PACKAGE_SCENE_FIELD_ID_OUT_OF_RANGE      = 0x000010EB,
    ERR_WORLD_PACKAGE_SCENE_ENTITY_CREATE_FAILED       = 0x000010EC,
    ERR_WORLD_ALLOCATION_FAILED                        = 0x000010ED,
    ERR_WORLD_MIGRATION_INVALID                         = 0x000010EE,
    ERR_WORLD_MIGRATION_VERSION                         = 0x000010EF,
    ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED                = 0x000010F0,
    ERR_WORLD_MIGRATION_BINDING_MISMATCH                 = 0x000010F1,
    ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND              = 0x000010F2,
    ERR_WORLD_MIGRATION_EXECUTION_FAILED                 = 0x000010F3,
    ERR_WORLD_MIGRATION_DECISION_UNRESOLVED               = 0x000010F4,

    // ==========================================
    // 0x2000 ~ 0x2FFF: Layer-D 驱动物理与元胞算法错误
    // ==========================================
    ERR_DRIVER_SANDBOX_VIOLATION       = 0x00002001,
    ERR_DRIVER_HOT_SWAP_FAILED         = 0x00002002,
    ERR_DRIVER_INVALID_CONTEXT         = 0x00002003,
    ERR_DRIVER_OUTPUT_CAPACITY         = 0x00002004,
    ERR_ROUTER_CAPABILITY_NOT_FOUND    = 0x00002010,
    ERR_ROUTER_PRIORITY_CONFLICT       = 0x00002011,
    ERR_CAPABILITY_CANDIDATES_OVERFLOW = 0x00002012,
    ERR_CAPABILITY_ROUTER_SLOT_FULL    = 0x00002013,
    ERR_CAPABILITY_FALLBACK_FAILED     = 0x00002014,
    ERR_CELL_TEMP_NAN_INF              = 0x00002020,
    ERR_CELL_GRID_OUT_OF_BOUNDS        = 0x00002021,
    ERR_SWE_WATER_HEIGHT_NEGATIVE      = 0x00002030,
    ERR_SWE_CFL_STABILITY_VIOLATED     = 0x00002031,
    ERR_CCD_GJK_MAX_ITERATIONS_REACHED = 0x00002040,
    ERR_CCD_DEGENERATE_SIMPLEX         = 0x00002041,
    ERR_CCD_PENETRATION_TOO_DEEP       = 0x00002042,
    ERR_NAVMESH_PATH_NOT_FOUND         = 0x00002050,
    ERR_NAVMESH_START_OUT_OF_BOUNDS    = 0x00002051,
    ERR_NAVMESH_FUNNEL_DEGENERATE      = 0x00002052,
    ERR_BOIDS_VELOCITY_NAN_INF         = 0x00002060,
    ERR_BOIDS_SPATIAL_GRID_OVERFLOW    = 0x00002061,
    ERR_BOIDS_DENSITY_SINGULARITY      = 0x00002062,
    ERR_PATCH_BUFFER_OVERFLOW          = 0x00002070,
    ERR_PATCH_ENTITY_HANDLE_EXPIRED    = 0x00002071,
    ERR_PATCH_INVALID_OPCODE           = 0x00002072,
    ERR_PATCH_INVALID_DATA_TYPE        = 0x00002073,
    ERR_PATCH_NONFINITE_VALUE          = 0x00002074,
    ERR_PATCH_FIELD_RANGE_INVALID      = 0x00002075,

    // ==========================================
    // 0x3000 ~ 0x3FFF: Layer-S 空间感知与多模态错误
    // ==========================================
    ERR_SENSORY_FRUSTUM_DEGENERATE     = 0x00003001,
    ERR_SENSORY_CLIPPING_OVERFLOW      = 0x00003002,
    ERR_SENSORY_INVALID_FOV_ANGLE      = 0x00003003,
    ERR_LOS_RAY_ORIGIN_TARGET_COINCIDENT=0x00003010,
    ERR_LOS_DDA_STEP_OVERFLOW          = 0x00003011,
    ERR_LOS_TRANSMITTANCE_NAN_INF      = 0x00003012,
    ERR_ACOUSTIC_SPL_NAN_INF           = 0x00003020,
    ERR_ACOUSTIC_DISTANCE_ZERO         = 0x00003021,
    ERR_ACOUSTIC_BUFFER_OVERFLOW       = 0x00003022,
    ERR_SENSORY_SPSC_QUEUE_FULL        = 0x00003030,
    ERR_SENSORY_MODALITY_MASK_INVALID  = 0x00003031,
    ERR_SENSORY_SALIENCE_NAN_INF       = 0x00003032,

    // ==========================================
    // 0x4000 ~ 0x4FFF: Layer-N 叙事智能与认知图谱错误
    // ==========================================
    ERR_EPISTEMIC_BELIEF_NODE_OVERFLOW = 0x00004001,
    ERR_EPISTEMIC_FACT_DESYNC          = 0x00004002,
    ERR_EPISODIC_MEMORY_FULL           = 0x00004010,
    ERR_EPISODIC_SEARCH_HEAP_OVERFLOW  = 0x00004011,
    ERR_DRIVES_HOMEOSTASIS_SATURATION  = 0x00004020,
    ERR_GOAP_NO_VALID_PLAN             = 0x00004030,
    ERR_GOAP_NODE_POOL_EXHAUSTED       = 0x00004031,
    ERR_MSNT_BRANCH_PRUNED             = 0x00004040,
    ERR_MSNT_ROOT_FACT_MUTATION_DENIED = 0x00004041,
    ERR_MSNT_FACT_CONTRADICTION        = 0x00004042,
    ERR_MSNT_TREE_DEPTH_EXCEEDED       = 0x00004043,
    ERR_MSNT_NODE_CAPACITY_EXCEEDED    = 0x00004044,
    ERR_MSNT_INVALID_NODE              = 0x00004045,
    ERR_CONTEXT_TOKEN_BUDGET_EXCEEDED  = 0x00004050,
    ERR_CONTEXT_FIREWALL_HALLUCINATION = 0x00004051,
    ERR_COMPILER_PROPOSITION_INVALID   = 0x00004052,
    ERR_COMPILER_SCHEMA_VALIDATION_FAIL= 0x00004060,
    ERR_COMPILER_TRAIT_MUTATION_DENIED = 0x00004061,

    // ==========================================
    // 0x5000 ~ 0x5FFF: Layer-X 外部服务与网络同步错误
    // ==========================================
    ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL=0x00005001,
    ERR_SCHEDULER_CLOCK_JUMP_DETECTED  = 0x00005002,
    ERR_SCHEDULER_DAG_CYCLE_DETECTED   = 0x00005003,
    ERR_AOI_QUADTREE_OUT_OF_BOUNDS     = 0x00005010,
    ERR_AOI_CELL_ENTITY_OVERFLOW       = 0x00005011,
    ERR_AOI_DIFF_SET_CORRUPTED         = 0x00005012,
    ERR_DELTA_PACKET_MTU_OVERFLOW      = 0x00005020,
    ERR_DELTA_CLIENT_ACK_DESYNC        = 0x00005021,
    ERR_DELTA_VARINT_DECODE_FAILED     = 0x00005022,
    ERR_CSP_INPUT_RING_OVERFLOW        = 0x00005030,
    ERR_CSP_AUTHORITATIVE_DESYNC_FATAL = 0x00005031,
    ERR_CSP_REPLAY_FRAME_COUNT_EXCEEDED= 0x00005032,
    ERR_2PC_TIMEOUT_ABORT_ROLLBACK     = 0x00005040,
    ERR_2PC_DUPLICATE_ENTITY_REJECTED  = 0x00005041,
    ERR_2PC_PAYLOAD_CRC_FAILED         = 0x00005042,
    ERR_CMD_MAGIC_MISMATCH             = 0x00005050,
    ERR_CMD_PAYLOAD_TOO_LARGE          = 0x00005051,
    ERR_CMD_VALUE_NAN_INF              = 0x00005052,
    ERR_CMD_DUPLICATE_REPLAY           = 0x00005053,
    ERR_MCP_TRANSPORT_CLOSED           = 0x00005060,
    ERR_MCP_JSONRPC_PARSE_ERROR        = 0x00005061,

    // Spec 26 协议核心错误
    ERR_PROTOCOL_MALFORMED_PDU         = 0x00005070,
    ERR_PROTOCOL_VERSION_MISMATCH      = 0x00005071,
    ERR_PROTOCOL_CHECKSUM_FAILED       = 0x00005072,
    ERR_PROTOCOL_PAYLOAD_EXCEEDED      = 0x00005073,
    ERR_PROTOCOL_BUFFER_TOO_SMALL      = 0x00005074,

    // ==========================================
    // 0x6000 ~ 0x6FFF: Layer-M 模块沙箱与持久化运维错误
    // ==========================================
    ERR_WASM_FUEL_EXHAUSTED            = 0x00006001,
    ERR_WASM_MEMORY_ACCESS_VIOLATION   = 0x00006002,
    ERR_SEMVER_CYCLIC_DEPENDENCY       = 0x00006010,
    ERR_MOD_CYCLIC_DEPENDENCY          = 0x00006010,
    ERR_SEMVER_UNRESOLVABLE_CONSTRAINT = 0x00006011,
    ERR_MOD_VERSION_CONFLICT_UNSAT     = 0x00006011,
    ERR_MOD_DEPENDENCY_MISSING         = 0x00006012,
    ERR_VFS_FILE_NOT_FOUND             = 0x00006020,
    ERR_VFS_COW_STORAGE_FULL           = 0x00006021,
    ERR_VFS_MOUNT_STACK_OVERFLOW       = 0x00006022,
    ERR_VFS_PATH_ESCAPE_ATTEMPT        = 0x00006023,
    ERR_VFS_CRC_CORRUPTED              = 0x00006024,
    ERR_VFS_INVALID_ENTRY              = 0x00006025,
    ERR_PACKAGE_LOCK_MISMATCH          = 0x00006026,
    ERR_AUDIT_HASH_CHAIN_MISMATCH      = 0x00006030,
    ERR_TIME_TRAVEL_BRANCH_INVALID     = 0x00006040,
    ERR_FORK_MAX_BRANCHES_EXCEEDED     = 0x00006040,
    ERR_FORK_PARENT_BRANCH_NOT_FOUND   = 0x00006041,
    ERR_FORK_SNAPSHOT_PAGE_FAULT       = 0x00006042,
    ERR_TIME_TRAVEL_MERGE_CONFLICT     = 0x00006050,
    ERR_MERGE_HARD_CONFLICT_DETECTED   = 0x00006050,
    ERR_MERGE_BASE_ANCESTOR_MISMATCH   = 0x00006051,
    ERR_MERGE_DELETE_MODIFY_CONFLICT   = 0x00006052,
    ERR_MERGE_INPUT_INVALID            = 0x00006053,
    ERR_MERGE_CAPACITY_EXCEEDED        = 0x00006054,
    ERR_MERGE_ALLOCATION_FAILED        = 0x00006055,

    // ==========================================
    // 0x7000 ~ 0x7FFF: QA 质量工程与回归门禁错误
    // ==========================================
    ERR_REPLAY_BITWISE_MISMATCH        = 0x00007001,
    ERR_REPLAY_SEED_DESYNC             = 0x00007002,
    ERR_REPLAY_INPUT_STREAM_CORRUPTED  = 0x00007003
};

[[nodiscard]] constexpr std::string_view GetErrorMessage(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::SUCCESS: return "Success";
        case ErrorCode::ERR_HANDLE_INVALID_INDEX: return "Invalid EntityHandle slot index";
        case ErrorCode::ERR_HANDLE_GENERATION_MISMATCH: return "EntityHandle generation mismatch (Use-After-Free guarded)";
        case ErrorCode::ERR_HANDLE_POOL_EXHAUSTED: return "EntityHandle pool free slots exhausted";
        case ErrorCode::ERR_SPARSE_SET_OUT_OF_BOUNDS: return "Sparse-Set index out of bounds";
        case ErrorCode::ERR_SPARSE_SET_COMPONENT_NOT_FOUND: return "Component not present in Sparse-Set";
        case ErrorCode::ERR_CSR_NODE_NOT_FOUND: return "Node not found in CSR graph";
        case ErrorCode::ERR_CSR_EDGE_CAPACITY_EXCEEDED: return "CSR graph edge capacity exceeded";
        case ErrorCode::ERR_MRO_CYCLIC_INHERITANCE: return "Cyclic inheritance detected in ClassRevision hierarchy";
        case ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY: return "Inconsistent C3 MRO linearization hierarchy";
        case ErrorCode::ERR_CLASS_REVISION_CONTENT_CONFLICT: return "Class revision hash matches different revision metadata";
        case ErrorCode::ERR_STATE_DERIVATION_BIT_MISMATCH: return "Three-Tier state derivation dirty bit mismatch";
        case ErrorCode::ERR_OCC_CONFLICT: return "OCC transaction conflict detected during commit";
        case ErrorCode::ERR_OCC_VALIDATION_FAILED: return "OCC read-write set validation failed";
        case ErrorCode::ERR_ODE_SOLVER_DIVERGENCE: return "M1 ODE Runge-Kutta numerical solver diverged";
        case ErrorCode::ERR_WAL_CRC_MISMATCH: return "WAL log record CRC32 checksum mismatch";
        case ErrorCode::ERR_WAL_WRITE_FAILED: return "WAL write or synchronization failed";
        case ErrorCode::ERR_WAL_REPLAY_CORRUPTED: return "WAL replay log stream corrupted";
        case ErrorCode::ERR_WAL_ALLOCATION_FAILED: return "WAL candidate allocation failed";
        case ErrorCode::ERR_WAL_CAPACITY_EXCEEDED: return "WAL record or recovery capacity exceeded";
        case ErrorCode::ERR_WAL_CLOSE_FAILED: return "WAL descriptor close failed";
        case ErrorCode::ERR_WAL_SEQUENCE_INVALID: return "WAL transaction, revision, or checkpoint boundary invalid";
        case ErrorCode::ERR_WORLD_INVALID_ID: return "World or branch identity is invalid";
        case ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND: return "Persistent world entity was not found";
        case ErrorCode::ERR_WORLD_RULE_NOT_FOUND: return "World rule evaluator was not registered";
        case ErrorCode::ERR_WORLD_STALE_REVISION: return "World revision changed while the action was evaluated";
        case ErrorCode::ERR_WORLD_TIME_REGRESSION: return "World time cannot move backwards in the active branch";
        case ErrorCode::ERR_WORLD_ACTION_INVALID: return "World action request or evaluation is invalid";
        case ErrorCode::ERR_WORLD_MUTATION_CONFLICT: return "World state mutation conflicts with the current state";
        case ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE: return "World state value kind is unsupported by this operation";
        case ErrorCode::ERR_WORLD_REVISION_EXHAUSTED: return "World revision sequence is exhausted";
        case ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED: return "World rule reaction budget was exhausted before reaching a stable point";
        case ErrorCode::ERR_WORLD_RULE_CONFLICT: return "World rule effects conflict without an explicit composition policy";
        case ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT: return "World action state transition is not allowed";
        case ErrorCode::ERR_WORLD_RESERVATION_CONFLICT: return "World action resource reservation cannot be applied or released";
        case ErrorCode::ERR_WORLD_ACTION_NOT_FOUND: return "World long action was not found or is no longer active";
        case ErrorCode::ERR_WORLD_REQUEST_CONFLICT: return "World request identifier was reused with different content";
        case ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED: return "World action or event identifier sequence is exhausted";
        case ErrorCode::ERR_WORLD_CHECKPOINT_INVALID: return "World checkpoint contents are inconsistent or incomplete";
        case ErrorCode::ERR_WORLD_CHECKPOINT_VERSION: return "World checkpoint schema version is unsupported";
        case ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED: return "World checkpoint persistence writer did not confirm the write";
        case ErrorCode::ERR_WORLD_EVENT_LOG_INVALID: return "World checkpoint event log is invalid or out of order";
        case ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED: return "World checkpoint event log has no complete record";
        case ErrorCode::ERR_WORLD_DEFINITION_INVALID: return "World definition or package manifest is invalid";
        case ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT: return "World package lock contains a duplicate or conflicting package";
        case ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID: return "World package lock document is malformed or has a mismatched fingerprint";
        case ErrorCode::ERR_WORLD_PACKAGE_LOCK_VERSION: return "World package lock document schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED: return "World package lock document could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED: return "World package lock document could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID: return "World package preview checkpoint is malformed or unbound";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_VERSION: return "World package preview checkpoint schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED: return "World package preview checkpoint could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED: return "World package preview checkpoint could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID: return "World package author draft is malformed or inconsistent";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_VERSION: return "World package author draft schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED: return "World package author draft could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED: return "World package author draft could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID: return "World package preview runtime request is malformed";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH: return "World package preview runtime metadata does not match the formal runtime";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED: return "World package preview runtime could not be created";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID: return "World package preview runtime binding is missing or malformed";
        case ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED: return "World package preview runtime binding failed before delivery";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY: return "World package author draft undo or redo history is empty";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID: return "World package release descriptor is malformed or inconsistent";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_VERSION: return "World package release descriptor schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED: return "World package release descriptor could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED: return "World package release descriptor could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING: return "World package release descriptor is missing locked content metadata";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE: return "World package release content could not be provided by the host";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH: return "World package release content size or fingerprint does not match its descriptor";
        case ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID: return "World package release content input is duplicated or unexpected";
        case ErrorCode::ERR_WORLD_OBSERVATION_INVALID: return "World observation request or view is malformed";
        case ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED: return "World observation policy did not allow or resolve the requested field";
        case ErrorCode::ERR_WORLD_OBSERVATION_ADDRESS_MISMATCH: return "World observation request belongs to a different world branch";
        case ErrorCode::ERR_WORLD_PRESENTATION_INVALID: return "World presentation feedback request or action record is malformed";
        case ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED: return "World presentation policy did not allow the requested action feedback";
        case ErrorCode::ERR_WORLD_PRESENTATION_ADDRESS_MISMATCH: return "World presentation feedback request belongs to a different world branch";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID: return "World package author evidence document is malformed or inconsistent";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION: return "World package author evidence document schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED: return "World package author evidence document could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED: return "World package author evidence document could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT: return "World package author evidence decision conflicts with current phase or migration plan";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED: return "World package author evidence exceeds capacity limit";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_NOT_PENDING: return "World package author adoption requires ADOPT_PENDING decision";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH: return "World package author adoption source version does not match runtime";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE: return "World package author scalar diagnostic diff cannot map to atomic component patch";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_MERGE_CONFLICT: return "World package author adoption three-way merge scope conflict";
        case ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED: return "World package author action candidate, migration, or acceptance was rejected";
        case ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID: return "World package general runtime address is invalid or zero";
        case ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED: return "World package general runtime release document rejected";
        case ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED: return "World package general runtime content load or verification failed";
        case ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED: return "World package general runtime binder callback failed";
        case ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID: return "World package resource mount key is invalid, duplicate, or exceeds capacity";
        case ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_NOT_FOUND: return "World package resource mount lookup key is not mounted";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID: return "World package installable bundle container is malformed or inconsistent";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_VERSION: return "World package installable bundle schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED: return "World package installable bundle could not be read";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_WRITE_FAILED: return "World package installable bundle could not be written or replaced";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID: return "World package install session root path is invalid, cannot be created, or is not a directory";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE: return "World package install session already has this package and version installed";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED: return "World package install session does not have this package and version installed";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID: return "World package install session index file is malformed, inconsistent, or fails its own fingerprint check";
        case ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED: return "World persistence could not flush the temporary file or its parent directory to disk";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED: return "World package install lock could not be acquired because another process holds it";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED: return "World package install lock could not be released after the save operation";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED: return "World package install could not recover a corrupted index file or its temporary sibling";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED: return "World package install session could not roll back staged package subdirectories or memory index entries after a failure";
        case ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE: return "Installed world package is referenced and cannot be uninstalled or released";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT: return "Author draft merge encountered a conflicting field change";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_BASE_MISMATCH: return "Author draft merge base revision does not match local or remote draft";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_VERSION_INVALID: return "Author draft merge result exceeds capacity or contains invalid fields";
        case ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_REJECTED: return "Author draft merge was explicitly rejected by policy";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID: return "World package field content index input is invalid";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_MISSING_RELEASE: return "World package field content index cannot find a matching release entry";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED: return "World package field content index exceeds local capacity";
        case ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID: return "World package rule source index input is invalid";
        case ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_DUPLICATE: return "World package rule source index contains duplicate rule_id";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID: return "World package content parser input is invalid";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC: return "World package content parser magic mismatch";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_VERSION: return "World package content parser schema version is unsupported";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_HEADER_FINGERPRINT: return "World package content parser header fingerprint mismatch";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED: return "World package content parser exceeds local capacity";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED: return "World package content parser encountered truncated payload";
        case ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD: return "World package content parser contains duplicate field_id";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CAPACITY_EXCEEDED: return "World package scene recipe exceeds entity capacity";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_DUPLICATE: return "World package scene recipe contains duplicate entity_id";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_CAPACITY_EXCEEDED: return "World package scene recipe exceeds field capacity per entity";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_MISSING: return "World package scene recipe references missing field_id";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_TYPE_UNSUPPORTED: return "World package scene recipe references unsupported field type";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_ID_OUT_OF_RANGE: return "World package scene recipe references out-of-range field_id";
        case ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CREATE_FAILED: return "World package scene recipe failed to create initial entity";
        case ErrorCode::ERR_WORLD_ALLOCATION_FAILED: return "World operation could not allocate its candidate state";
        case ErrorCode::ERR_WORLD_MIGRATION_INVALID: return "World migration document is invalid";
        case ErrorCode::ERR_WORLD_MIGRATION_VERSION: return "World migration document version or policy is unsupported";
        case ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED: return "World migration document exceeds its codec budget";
        case ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH: return "World migration document does not match its actual source and target";
        case ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND: return "World migration requires an exact executable or rule definition";
        case ErrorCode::ERR_WORLD_MIGRATION_EXECUTION_FAILED: return "World migration preparation or execution raised an exception";
        case ErrorCode::ERR_WORLD_MIGRATION_DECISION_UNRESOLVED: return "World migration requires an applicable explicit decision";
        case ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION: return "Driver executed illegal operation outside DriverABI sandbox";
        case ErrorCode::ERR_DRIVER_HOT_SWAP_FAILED: return "Driver module hot-swap transition failed";
        case ErrorCode::ERR_DRIVER_INVALID_CONTEXT: return "Driver input context is invalid";
        case ErrorCode::ERR_DRIVER_OUTPUT_CAPACITY: return "Driver output capacity is insufficient";
        case ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND: return "Capability hash not found in ServiceRouter";
        case ErrorCode::ERR_ROUTER_PRIORITY_CONFLICT: return "Driver priority resolution conflict in ServiceRouter";
        case ErrorCode::ERR_CAPABILITY_CANDIDATES_OVERFLOW: return "Single capability candidate driver pool overflow";
        case ErrorCode::ERR_CAPABILITY_ROUTER_SLOT_FULL: return "ServiceCapabilityRouter slot capacity exceeded";
        case ErrorCode::ERR_CAPABILITY_FALLBACK_FAILED: return "Service capability fallback failed with no available candidates";
        case ErrorCode::ERR_CELL_TEMP_NAN_INF: return "Cellular microclimate solver encountered NaN/Inf temperature";
        case ErrorCode::ERR_CELL_GRID_OUT_OF_BOUNDS: return "Cellular grid coordinates out of bounds";
        case ErrorCode::ERR_SWE_WATER_HEIGHT_NEGATIVE: return "SWE hydrology height solver produced negative water depth";
        case ErrorCode::ERR_SWE_CFL_STABILITY_VIOLATED: return "SWE hydrology CFL numerical stability condition violated";
        case ErrorCode::ERR_CCD_GJK_MAX_ITERATIONS_REACHED: return "GJK simplex solver reached maximum iteration limit";
        case ErrorCode::ERR_CCD_DEGENERATE_SIMPLEX: return "GJK/EPA encountered degenerate simplex geometry";
        case ErrorCode::ERR_CCD_PENETRATION_TOO_DEEP: return "CCD solver encountered excessive penetration depth";
        case ErrorCode::ERR_NAVMESH_PATH_NOT_FOUND: return "NavMesh HPA* path search unreachable or disjoint";
        case ErrorCode::ERR_NAVMESH_START_OUT_OF_BOUNDS: return "NavMesh start coordinates outside valid polygon mesh";
        case ErrorCode::ERR_NAVMESH_FUNNEL_DEGENERATE: return "NavMesh SSFA string pulling encountered degenerate portal";
        case ErrorCode::ERR_BOIDS_VELOCITY_NAN_INF: return "Boids flocking solver generated NaN/Inf velocity vector";
        case ErrorCode::ERR_BOIDS_SPATIAL_GRID_OVERFLOW: return "Boids spatial hash grid bucket capacity exceeded";
        case ErrorCode::ERR_BOIDS_DENSITY_SINGULARITY: return "Boids density singularity detected (coincident positions)";
        case ErrorCode::ERR_PATCH_BUFFER_OVERFLOW: return "BufferedPatchSet capacity exceeded";
        case ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED: return "Target entity handle expired in BufferedPatchSet";
        case ErrorCode::ERR_PATCH_INVALID_OPCODE: return "Undefined opcode in AtomicComponentPatch";
        case ErrorCode::ERR_PATCH_INVALID_DATA_TYPE: return "Undefined scalar type in AtomicComponentPatch";
        case ErrorCode::ERR_PATCH_NONFINITE_VALUE: return "Nonfinite scalar operand in AtomicComponentPatch";
        case ErrorCode::ERR_PATCH_FIELD_RANGE_INVALID: return "Scalar field extends beyond patch address range";
        case ErrorCode::ERR_SENSORY_FRUSTUM_DEGENERATE: return "Vision frustum geometry degenerate (FOV or Range <= 0)";
        case ErrorCode::ERR_SENSORY_CLIPPING_OVERFLOW: return "Vision frustum clipping output exceeded polygon vertex limit";
        case ErrorCode::ERR_SENSORY_INVALID_FOV_ANGLE: return "Vision frustum FOV angle outside valid [0, 2pi] range";
        case ErrorCode::ERR_LOS_RAY_ORIGIN_TARGET_COINCIDENT: return "LOS raycast origin and target are coincident";
        case ErrorCode::ERR_LOS_DDA_STEP_OVERFLOW: return "Amanatides-Woo DDA ray marcher exceeded step limit";
        case ErrorCode::ERR_LOS_TRANSMITTANCE_NAN_INF: return "Optical transmittance calculation produced NaN/Inf";
        case ErrorCode::ERR_ACOUSTIC_SPL_NAN_INF: return "Acoustic SPL calculation produced NaN/Inf";
        case ErrorCode::ERR_ACOUSTIC_DISTANCE_ZERO: return "Acoustic distance is zero (divide by zero avoided)";
        case ErrorCode::ERR_ACOUSTIC_BUFFER_OVERFLOW: return "Acoustic stimulus event buffer capacity exceeded";
        case ErrorCode::ERR_SENSORY_SPSC_QUEUE_FULL: return "Sensory-to-Narrative SPSC queue buffer full";
        case ErrorCode::ERR_SENSORY_MODALITY_MASK_INVALID: return "Invalid sensory modality bitmask";
        case ErrorCode::ERR_SENSORY_SALIENCE_NAN_INF: return "Sensory salience scoring calculation produced NaN/Inf";
        case ErrorCode::ERR_EPISTEMIC_BELIEF_NODE_OVERFLOW: return "Epistemic belief graph capacity exceeded";
        case ErrorCode::ERR_EPISTEMIC_FACT_DESYNC: return "Epistemic belief collapsed due to objective fact mismatch";
        case ErrorCode::ERR_EPISODIC_MEMORY_FULL: return "Episodic memory store capacity exceeded";
        case ErrorCode::ERR_EPISODIC_SEARCH_HEAP_OVERFLOW: return "Episodic memory search heap index overflow";
        case ErrorCode::ERR_DRIVES_HOMEOSTASIS_SATURATION: return "Agent physiological drives reached saturation threshold";
        case ErrorCode::ERR_GOAP_NO_VALID_PLAN: return "GOAP backward A* search found no satisfying action sequence";
        case ErrorCode::ERR_GOAP_NODE_POOL_EXHAUSTED: return "GOAP A* search node pool memory exhausted";
        case ErrorCode::ERR_MSNT_BRANCH_PRUNED: return "MSNT narrative tree branch pruned due to physical conflict";
        case ErrorCode::ERR_MSNT_ROOT_FACT_MUTATION_DENIED: return "Illegal mutation attempt on MSNT root physical fact";
        case ErrorCode::ERR_MSNT_FACT_CONTRADICTION: return "LLM generated content contradicts MSNT root physical facts";
        case ErrorCode::ERR_MSNT_TREE_DEPTH_EXCEEDED: return "MSNT narrative tree depth exceeded maximum depth limit";
        case ErrorCode::ERR_MSNT_NODE_CAPACITY_EXCEEDED: return "MSNT narrative tree node capacity exceeded";
        case ErrorCode::ERR_MSNT_INVALID_NODE: return "Invalid node identifier or node type specified for MSNT operation";
        case ErrorCode::ERR_CONTEXT_TOKEN_BUDGET_EXCEEDED: return "Context compiler prompt exceeded allocated token budget";
        case ErrorCode::ERR_CONTEXT_FIREWALL_HALLUCINATION: return "Context compiler firewall detected hallucinated attribute";
        case ErrorCode::ERR_COMPILER_PROPOSITION_INVALID: return "Proposition contradicts objective physical facts or MSNT committed roots";
        case ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL: return "Natural language class compiler schema validation failed";
        case ErrorCode::ERR_COMPILER_TRAIT_MUTATION_DENIED: return "Class compiler attempted to violate subtype tightening laws";
        case ErrorCode::ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL: return "Master tick loop execution exceeded critical frame budget";
        case ErrorCode::ERR_SCHEDULER_CLOCK_JUMP_DETECTED: return "Monotonic time source jump or step detected";
        case ErrorCode::ERR_SCHEDULER_DAG_CYCLE_DETECTED: return "Circular dependency detected in Kahn DAG scheduler";
        case ErrorCode::ERR_AOI_QUADTREE_OUT_OF_BOUNDS: return "Entity position out of QuadTree bounds";
        case ErrorCode::ERR_AOI_CELL_ENTITY_OVERFLOW: return "QuadTree leaf cell entity capacity exceeded";
        case ErrorCode::ERR_AOI_DIFF_SET_CORRUPTED: return "AOI diff calculation produced inconsistent set states";
        case ErrorCode::ERR_DELTA_PACKET_MTU_OVERFLOW: return "DeltaBlock packet serialization exceeded 1400B MTU";
        case ErrorCode::ERR_DELTA_CLIENT_ACK_DESYNC: return "Client acknowledged tick severely out of sync";
        case ErrorCode::ERR_DELTA_VARINT_DECODE_FAILED: return "Varint stream decode failed (corrupted bytes)";
        case ErrorCode::ERR_CSP_INPUT_RING_OVERFLOW: return "Client-side prediction input buffer ring overflow";
        case ErrorCode::ERR_CSP_AUTHORITATIVE_DESYNC_FATAL: return "CSP prediction drift exceeded fatal threshold";
        case ErrorCode::ERR_CSP_REPLAY_FRAME_COUNT_EXCEEDED: return "CSP reconciliation replay frames exceeded limit";
        case ErrorCode::ERR_2PC_TIMEOUT_ABORT_ROLLBACK: return "Distributed sharding 2PC handoff timed out and aborted";
        case ErrorCode::ERR_2PC_DUPLICATE_ENTITY_REJECTED: return "Target shard rejected duplicate entity handoff";
        case ErrorCode::ERR_2PC_PAYLOAD_CRC_FAILED: return "Distributed 2PC payload CRC checksum failed";
        case ErrorCode::ERR_CMD_MAGIC_MISMATCH: return "Spec 26 command frame magic mismatch";
        case ErrorCode::ERR_CMD_PAYLOAD_TOO_LARGE: return "Spec 26 command payload exceeds maximum allowed size";
        case ErrorCode::ERR_CMD_VALUE_NAN_INF: return "Spec 26 command parameters contain NaN/Inf floating values";
        case ErrorCode::ERR_CMD_DUPLICATE_REPLAY: return "Duplicate command SeqID rejected by deduplication window";
        case ErrorCode::ERR_MCP_TRANSPORT_CLOSED: return "MCP creator bridge transport connection closed";
        case ErrorCode::ERR_MCP_JSONRPC_PARSE_ERROR: return "MCP JSON-RPC 2.0 message parsing failed";
        case ErrorCode::ERR_PROTOCOL_MALFORMED_PDU: return "Spec 26 binary PDU frame malformed or buffer underflow";
        case ErrorCode::ERR_PROTOCOL_VERSION_MISMATCH: return "Spec 26 binary protocol version mismatch";
        case ErrorCode::ERR_PROTOCOL_CHECKSUM_FAILED: return "Spec 26 binary frame IEEE 802.3 CRC32 checksum mismatch";
        case ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED: return "Spec 26 PDU payload length exceeds 64KB maximum limit";
        case ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL: return "Output buffer capacity insufficient to encode Spec 26 frame";
        case ErrorCode::ERR_WASM_FUEL_EXHAUSTED: return "Wasm module execution exceeded instruction fuel budget";
        case ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION: return "Wasm sandbox memory boundary access violation";
        case ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY: return "Cyclic dependency detected in Mod SemVer dependency graph";
        case ErrorCode::ERR_SEMVER_UNRESOLVABLE_CONSTRAINT: return "SemVer constraint solver found no compatible versions";
        case ErrorCode::ERR_MOD_DEPENDENCY_MISSING: return "Required Mod dependency is not installed in registry";
        case ErrorCode::ERR_VFS_INVALID_ENTRY: return "VFS input is invalid or has no bounded backing memory";
        case ErrorCode::ERR_VFS_FILE_NOT_FOUND: return "Layered VFS requested resource file not found";
        case ErrorCode::ERR_VFS_COW_STORAGE_FULL: return "Layered VFS Copy-on-Write storage capacity exceeded";
        case ErrorCode::ERR_VFS_MOUNT_STACK_OVERFLOW: return "Layered VFS mount stack exceeded 64 layers maximum limit";
        case ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT: return "Layered VFS detected path escape traversal attempt";
        case ErrorCode::ERR_VFS_CRC_CORRUPTED: return "Layered VFS file content CRC32 checksum mismatch";
        case ErrorCode::ERR_PACKAGE_LOCK_MISMATCH: return "World package lockfile byte length or SHA-256 mismatch";
        case ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH: return "Audit log Merkle hash chain validation failed";
        case ErrorCode::ERR_TIME_TRAVEL_BRANCH_INVALID: return "Persistence time travel requested invalid branch ID";
        case ErrorCode::ERR_FORK_PARENT_BRANCH_NOT_FOUND: return "Parent branch ID not found in Fork Tree";
        case ErrorCode::ERR_FORK_SNAPSHOT_PAGE_FAULT: return "Fork snapshot page fault during state dereference";
        case ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT: return "3-Way semantic patch merge encountered fatal algebraic conflict";
        case ErrorCode::ERR_MERGE_BASE_ANCESTOR_MISMATCH: return "Common base ancestor snapshot mismatch in 3-Way merge";
        case ErrorCode::ERR_MERGE_DELETE_MODIFY_CONFLICT: return "Delete-Modify structural conflict encountered in 3-Way merge";
        case ErrorCode::ERR_MERGE_INPUT_INVALID: return "Semantic merge input is not a valid normalized patch stream";
        case ErrorCode::ERR_MERGE_CAPACITY_EXCEEDED: return "Semantic merge output capacity exceeded";
        case ErrorCode::ERR_MERGE_ALLOCATION_FAILED: return "Semantic merge candidate allocation failed";
        case ErrorCode::ERR_REPLAY_BITWISE_MISMATCH: return "Deterministic replay state bitwise Merkle root mismatch";
        case ErrorCode::ERR_REPLAY_SEED_DESYNC: return "Deterministic replay PRNG seed sequence desynchronized";
        case ErrorCode::ERR_REPLAY_INPUT_STREAM_CORRUPTED: return "Deterministic replay input frame stream corrupted";
        default: return "Unknown WorldLoom error code";
    }
}

} // namespace worldloom::core
