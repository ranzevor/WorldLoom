#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/package/semver_resolver.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace worldloom::package {

using worldloom::core::ErrorCode;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u16;
using worldloom::core::u32;
using worldloom::core::u64;

// 发布描述条目位于 world_package_release.hpp（后者 include 本文件）。
// 此处只做前向声明，避免循环 include；`BuildFieldContentIndex` 与
// `FindReleaseEntry` 在调用方 include 了 world_package_release.hpp 后展开。
struct WorldPackageReleaseEntry;

inline constexpr std::size_t kWorldPackageMaxDependencies = 8;
inline constexpr std::size_t kWorldPackageMaxManifests = 64;
inline constexpr std::size_t kWorldPackageMaxSourceDescriptors = 16;
inline constexpr std::size_t kWorldPackageMaxFieldSourceBindings = 64;
// 字段内容索引与规则实现来源的容量上限。
// 与 kWorldPackageMaxFieldSourceBindings 保持语义一致——都承载单个包内的作者元数据。
inline constexpr std::size_t kWorldPackageMaxFieldContentIndexEntries = 64;
inline constexpr std::size_t kWorldPackageMaxRuleSourceEntries = 64;

// 世界包在定义组合中的职责。
enum class WorldPackageRole : u8 {
    FOUNDATION = 1,
    RULE = 2,
    MODEL = 3,
    WORLD_TEMPLATE = 4,
    CONTENT = 5,
    PRESENTATION = 6
};

struct WorldPackageDependency {
    u32 package_id = 0;
    ConstraintOp constraint = ConstraintOp::OP_EXACT;
    SemVerVersionPOD version{};
};

// 来源描述标识语义来源及声明版本。
// provider_package_id 为零表示由当前包提供；非零时应在作者依赖图中可追溯。
enum class WorldPackageSourceKind : u8 {
    CONCEPT = 1,
    RULE = 2,
    MODEL = 3,
    INITIAL_STATE = 4,
    PRESENTATION = 5
};

struct WorldPackageSourceDescriptor {
    u32 source_id = 0;
    u32 provider_package_id = 0;
    WorldPackageSourceKind kind = WorldPackageSourceKind::CONCEPT;
    u64 source_version = 1;
    // 作者工具提供的声明指纹；完整包内容指纹仍由发布流程负责。
    u64 declaration_fingerprint = 1;
};

// 字段绑定关联稳定字段与来源声明，指纹覆盖该字段声明的值及规则配置。
struct WorldPackageFieldSourceBinding {
    u64 field_id = 0;
    u32 source_id = 0;
    u64 field_declaration_fingerprint = 1;
};

// 字段值快照采用统一小端编码，供进程内字段解释使用。
enum class WorldPackageFieldValueKind : u8 {
    NONE = 0,      // 字段无作者值（例如模型/表现来源）
    INTEGER = 1,   // 有符号整数，位表示保存在 value_i64
    REAL = 2,      // 双精度浮点，位表示保存在 value_f64_bits
    ENUM = 3,      // 枚举数值，保存在 value_i64
    BOOLEAN = 4,   // 布尔，true 时 value_i64 == 1
    STRING = 5,    // 字符串，保存在 bytes（无 NUL 终止，用 size 界定）
    BYTES = 6      // 不透明字节序列，保存在 bytes
};

// 字段值快照载荷字节上限；超出拒绝。与 kWorldPackageMaxFieldSourceBindings
// 保持一致的容量语义：快照只承载作者元数据，不做字段级随机访问。
inline constexpr std::size_t kWorldPackageMaxFieldValueBytes = 128;

struct WorldPackageFieldValueSnapshot {
    u64 field_id = 0;
    WorldPackageFieldValueKind kind = WorldPackageFieldValueKind::NONE;
    // INTEGER / ENUM / BOOLEAN 使用 value_i64；REAL 使用 value_f64_bits 的位表示。
    i64 value_i64 = 0;
    u64 value_f64_bits = 0;
    // STRING / BYTES 使用 bytes；kind == NONE 时 bytes 为空。
    std::vector<u8> bytes = std::vector<u8>(0);
    // 作者声明的字段值指纹；与 field_declaration_fingerprint 独立。
    u64 value_fingerprint = 0;
};

// 快照集合把字段值按 field_id 索引；一个 field_id 只对应一个快照。
// 它作为 ExplainField 的可选输入，不影响既有元数据解释。
struct WorldPackageFieldValueSet {
    std::vector<WorldPackageFieldValueSnapshot> snapshots = std::vector<WorldPackageFieldValueSnapshot>(0);
};

// 快照集合指纹：FNV-1a 64 位，喂入数量、每个快照的 kind/value/bytes 内容。
// 与 ComputeWorldPackageFieldSourceFingerprint 独立，不合并到锁指纹。
[[nodiscard]] inline u64 ComputeWorldPackageFieldValueFingerprint(
    std::span<const WorldPackageFieldValueSnapshot> snapshots
) noexcept {
    u64 hash = 0xCBF29CE484222325ull;
    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u64 = [&feed](u64 value) {
        for (unsigned int shift = 0; shift < 64; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFull));
        }
    };

    feed_u64(static_cast<u64>(snapshots.size()));
    for (const WorldPackageFieldValueSnapshot& snapshot : snapshots) {
        feed_u64(snapshot.field_id);
        feed(static_cast<u8>(snapshot.kind));
        feed_u64(static_cast<u64>(snapshot.value_i64));
        feed_u64(snapshot.value_f64_bits);
        feed_u64(static_cast<u64>(snapshot.bytes.size()));
        for (u8 byte : snapshot.bytes) feed(byte);
        feed_u64(snapshot.value_fingerprint);
    }
    return hash;
}

// 字段内容索引条目：把字段绑定（field_id、source_id、指纹）
// 与"字段实际来自哪个包内容"（package_id、version、content_fingerprint）以及
// 可选的作者字段值快照放在一起。只保留 u32/u64 句柄和值副本，不持有 kernel 层
// RuleDefinition 或发布描述指针。
// 进程内作者元数据，不写入 WPR1/WLD1/WLR1 字节布局。
struct WorldPackageFieldContentIndexEntry {
    u64 field_id = 0;
    // 声明此字段来源绑定的包；package_id 则是实际内容提供包。
    u32 declaring_package_id = 0;
    u32 package_id = 0;
    SemVerVersionPOD package_version{};
    u32 source_id = 0;
    // 发布描述 WPR1 中声明的包内容指纹；本条字段值属于该内容版本。
    u64 content_fingerprint = 0;
    // 作者声明的字段绑定指纹；与发布描述内容指纹独立。
    u64 field_declaration_fingerprint = 0;
    // 字段值快照指纹；has_value == false 时为 0。
    u64 value_fingerprint = 0;
    // 字段值副本（复用 DS3-PACK-16 快照结构）；has_value == false 时为默认。
    bool has_value = false;
    WorldPackageFieldValueSnapshot value;
};

// 字段内容索引：按 field_id 索引的作者元数据集合。
// 不写入持久化格式；每次调用 BuildFieldContentIndex 生成一份。
struct WorldPackageFieldContentIndex {
    std::vector<WorldPackageFieldContentIndexEntry> entries = std::vector<WorldPackageFieldContentIndexEntry>(0);
};

// 规则实现来源条目：把 rule_id 与所属包/版本关联起来。
// 本索引只保留 u32 编号，不持有 RuleDefinition 指针；内核 RuleId 为 u64，
// 宿主登记前须校验编号可表示。进程内模块通过公开类型接口交互。
// 进程内作者元数据，不写入 WPR1/WLD1/WLR1 字节布局。
struct WorldPackageRuleSourceEntry {
    u32 rule_id = 0;
    u32 package_id = 0;
    SemVerVersionPOD package_version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    // 规则所属的包内容指纹（与 WPR1 发布描述一致），供作者回溯。
    u64 content_fingerprint = 0;
};

// 规则实现来源索引：按 rule_id 索引的作者元数据集合。
// 与 kernel 层 RuleDefinition 完全解耦——只存句柄值和来源包元数据。
struct WorldPackageRuleSourceIndex {
    std::vector<WorldPackageRuleSourceEntry> entries = std::vector<WorldPackageRuleSourceEntry>(0);
};

// 宿主通过 binder 回调内部调用 RegisterRuleSet 后，把已注册的 rule_id 与
// 所属包元数据通过本结构批量登记到 WorldPackageRuleSourceIndex。
// 本引擎只负责容量校验、去重和按 rule_id 索引；宿主负责保证 (package_id, version)
// 与实际调 RegisterRuleSet 时使用的元数据一致。
struct WorldPackageRuleSourceBinding {
    u32 rule_id = 0;
    u32 package_id = 0;
    SemVerVersionPOD package_version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    u64 content_fingerprint = 0;
};

// 这是进程内作者/检查入口，不是已发布的文件或线缆格式。
struct WorldPackageManifest {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    WorldPackageRole role = WorldPackageRole::FOUNDATION;
    // 包声明其所依赖的世界定义和时间语义版本；零值不允许进入锁定集。
    u64 definition_version = 1;
    u64 time_domain_version = 1;
    u8 dependency_count = 0;
    std::array<WorldPackageDependency, kWorldPackageMaxDependencies> dependencies{};
    u8 source_count = 0;
    std::array<WorldPackageSourceDescriptor, kWorldPackageMaxSourceDescriptors>
        source_descriptors{};
    u8 field_source_count = 0;
    std::array<WorldPackageFieldSourceBinding, kWorldPackageMaxFieldSourceBindings>
        field_sources{};
};

struct WorldPackageLockEntry {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    WorldPackageRole role = WorldPackageRole::FOUNDATION;
    u64 definition_version = 1;
    u64 time_domain_version = 1;
    // 来源描述和字段级来源绑定的组合元数据指纹。
    u64 source_descriptor_fingerprint = 0;
};

enum class WorldPackageDiagnosticKind : u8 {
    NONE = 0,
    INVALID_MANIFEST = 1,
    DUPLICATE_PACKAGE = 2,
    CAPACITY_EXCEEDED = 3,
    SOURCE_PROVIDER_MISSING = 4,
    DEPENDENCY_MISSING = 5,
    VERSION_CONFLICT = 6,
    CYCLIC_DEPENDENCY = 7,
    INTERNAL_REFERENCE = 8
};

// 作者检查结果保留稳定标识和局部索引，供编辑器定位到清单中的具体声明。
// message/remediation 是当前进程内中文提示，后续文件格式可另行映射多语言文本。
struct WorldPackageDiagnostic {
    WorldPackageDiagnosticKind kind = WorldPackageDiagnosticKind::NONE;
    ErrorCode code = ErrorCode::SUCCESS;
    u32 package_id = 0;
    u32 related_package_id = 0;
    u8 dependency_index = 0xFF;
    u8 source_index = 0xFF;
    std::string message = std::string(0, '\0');
    std::string remediation = std::string(0, '\0');
};

// 对来源描述按 source_id 规范化后计算元数据指纹；不读取路径、资产或规则实现内容。
[[nodiscard]] inline u64 ComputeWorldPackageSourceDescriptorFingerprint(
    std::span<const WorldPackageSourceDescriptor> descriptors
) noexcept {
    u64 hash = 0xCBF29CE484222325ull;
    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u32 = [&feed](u32 value) {
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    const auto feed_u64 = [&feed](u64 value) {
        for (unsigned int shift = 0; shift < 64; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFull));
        }
    };

    feed_u64(static_cast<u64>(descriptors.size()));
    if (descriptors.size() <= kWorldPackageMaxSourceDescriptors) {
        std::array<std::size_t, kWorldPackageMaxSourceDescriptors> indices{};
        for (std::size_t index = 0; index < descriptors.size(); ++index) {
            indices[index] = index;
        }
        std::sort(
            indices.begin(),
            indices.begin() + static_cast<std::ptrdiff_t>(descriptors.size()),
            [&descriptors](std::size_t left, std::size_t right) {
                return descriptors[left].source_id < descriptors[right].source_id;
            }
        );
        for (std::size_t index = 0; index < descriptors.size(); ++index) {
            const WorldPackageSourceDescriptor& descriptor = descriptors[indices[index]];
            feed_u32(descriptor.source_id);
            feed_u32(descriptor.provider_package_id);
            feed(static_cast<u8>(descriptor.kind));
            feed_u64(descriptor.source_version);
            feed_u64(descriptor.declaration_fingerprint);
        }
    } else {
        for (const WorldPackageSourceDescriptor& descriptor : descriptors) {
            feed_u32(descriptor.source_id);
            feed_u32(descriptor.provider_package_id);
            feed(static_cast<u8>(descriptor.kind));
            feed_u64(descriptor.source_version);
            feed_u64(descriptor.declaration_fingerprint);
        }
    }
    return hash;
}

// 在来源描述指纹上追加字段级绑定元数据。没有字段绑定时保持原有
// `ComputeWorldPackageSourceDescriptorFingerprint` 的结果，以便不改变既有
// 清单的锁定值；一旦作者声明字段来源，绑定会进入锁定指纹边界。
[[nodiscard]] inline u64 ComputeWorldPackageSourceMetadataFingerprint(
    std::span<const WorldPackageSourceDescriptor> descriptors,
    std::span<const WorldPackageFieldSourceBinding> field_sources
) noexcept {
    u64 hash = ComputeWorldPackageSourceDescriptorFingerprint(descriptors);
    if (field_sources.empty()) return hash;

    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u64 = [&feed](u64 value) {
        for (unsigned int shift = 0; shift < 64; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFull));
        }
    };
    feed_u64(static_cast<u64>(field_sources.size()));
    if (field_sources.size() <= kWorldPackageMaxFieldSourceBindings) {
        std::array<std::size_t, kWorldPackageMaxFieldSourceBindings> indices{};
        for (std::size_t index = 0; index < field_sources.size(); ++index) {
            indices[index] = index;
        }
        std::sort(
            indices.begin(),
            indices.begin() + static_cast<std::ptrdiff_t>(field_sources.size()),
            [&field_sources](std::size_t left, std::size_t right) {
                if (field_sources[left].field_id != field_sources[right].field_id) {
                    return field_sources[left].field_id < field_sources[right].field_id;
                }
                return field_sources[left].source_id < field_sources[right].source_id;
            }
        );
        for (std::size_t index = 0; index < field_sources.size(); ++index) {
            const WorldPackageFieldSourceBinding& binding = field_sources[indices[index]];
            feed_u64(binding.field_id);
            feed_u64(binding.source_id);
            feed_u64(binding.field_declaration_fingerprint);
        }
    } else {
        for (const WorldPackageFieldSourceBinding& binding : field_sources) {
            feed_u64(binding.field_id);
            feed_u64(binding.source_id);
            feed_u64(binding.field_declaration_fingerprint);
        }
    }
    return hash;
}

// 依赖锁指纹只覆盖锁定条目的语义元数据，不覆盖包内资产或规则实现。
// 所有字段按显式小端字节馈入，避免宿主架构字节序改变作者预览结果。
[[nodiscard]] inline u64 ComputeWorldPackageLockFingerprint(
    std::span<const WorldPackageLockEntry> entries
) noexcept {
    u64 hash = 0xCBF29CE484222325ull;
    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u32 = [&feed](u32 value) {
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    const auto feed_u64 = [&feed](u64 value) {
        for (unsigned int shift = 0; shift < 64; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFull));
        }
    };

    feed_u64(static_cast<u64>(entries.size()));
    for (const WorldPackageLockEntry& entry : entries) {
        feed_u32(entry.package_id);
        feed_u32(entry.version.major);
        feed_u32(entry.version.minor);
        feed_u32(entry.version.patch);
        feed(static_cast<u8>(entry.role));
        feed_u64(entry.definition_version);
        feed_u64(entry.time_domain_version);
        feed_u64(entry.source_descriptor_fingerprint);
    }
    return hash;
}

// P4 的最小作者检查闭环：验证清单、解析依赖、生成确定顺序的锁定集。
// 它不加载资产、不执行规则，也不自动迁移旧世界。
class WorldPackageLockResolver {
public:
    [[nodiscard]] ErrorCode AddManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    void Clear() noexcept { manifests_.clear(); }

    [[nodiscard]] std::size_t Count() const noexcept { return manifests_.size(); }

    [[nodiscard]] ErrorCode Resolve(
        std::vector<WorldPackageLockEntry>* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    ) const;

private:
    static void ResetDiagnostic(WorldPackageDiagnostic* diagnostic);

    static void FillDiagnostic(
        WorldPackageDiagnostic* diagnostic,
        WorldPackageDiagnosticKind kind,
        ErrorCode code,
        u32 package_id,
        u32 related_package_id,
        u8 dependency_index,
        u8 source_index,
        const std::string& message,
        const char* remediation
    );

    [[nodiscard]] static ErrorCode ValidateManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message
    );

    std::vector<WorldPackageManifest> manifests_ = std::vector<WorldPackageManifest>(0);
};

// 字段级来源解释保留声明包、来源提供包、来源版本和局部字段指纹，
// 来源记录用于解释最终字段值的提供者。
struct WorldPackageFieldSourceExplanation {
    u64 field_id = 0;
    u32 lock_order_index = 0;
    u32 declaring_package_id = 0;
    SemVerVersionPOD declaring_version{};
    u32 source_id = 0;
    WorldPackageSourceKind kind = WorldPackageSourceKind::CONCEPT;
    u64 source_version = 0;
    u64 source_declaration_fingerprint = 0;
    u64 field_declaration_fingerprint = 0;
    u32 provider_package_id = 0;
    SemVerVersionPOD provider_version{};
    bool selected = false;
    // 字段值快照（仅当输入快照集合包含该 field_id 时提供）
    bool has_value = false;
    WorldPackageFieldValueSnapshot value;
    // 字段内容来源索引信息（仅当调用方传入 content_index 且命中时提供）
    bool has_content_index = false;
    u32 content_index_package_id = 0;
    SemVerVersionPOD content_index_package_version{};
    u64 content_index_fingerprint = 0;
};

// 解释器要求调用方同时提供已解析锁定集和清单。结果按锁定顺序返回，
// 未给出内容值时最后一个声明被标记为 selected；有逐包内容值时选最后
// 实际提供快照的来源。结果包含进程内字段来源元数据及可选的字段值和内容索引信息。
class WorldPackageSourceExplainer {
public:
    [[nodiscard]] static ErrorCode ExplainField(
        std::span<const WorldPackageManifest> manifests,
        std::span<const WorldPackageLockEntry> lock_entries,
        u64 expected_lock_fingerprint,
        u64 field_id,
        std::vector<WorldPackageFieldSourceExplanation>* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr,
        const WorldPackageFieldValueSet* value_set = nullptr,
        const WorldPackageFieldContentIndex* content_index = nullptr
    );

private:
    static void ResetDiagnostic(WorldPackageDiagnostic* diagnostic);

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        WorldPackageDiagnosticKind kind,
        u32 package_id,
        u32 related_package_id,
        const char* message,
        const char* remediation,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );
};

// 字段内容索引与规则实现来源索引。
// 进程内作者元数据，不写入任何持久化格式；宿主显式调用 Build* 生成，
// 生命周期由宿主控制。跨层边界：`WorldPackageRuleSourceEntry` 只存 u32 rule_id 句柄值，
// 不持有 kernel 层 RuleDefinition 指针；持久和跨进程格式另行版本化。
// 类的实现（BuildFieldContentIndex / FindReleaseEntry）访问 WorldPackageReleaseEntry 成员，
// 完整定义位于 world_package_release.hpp；为避免循环 include，类定义整体在
// world_package_release.hpp 末尾展开。此处保留前向声明用于 span 参数类型签名。
class WorldPackageContentIndex;

// WLP1 通用包内容容器常量与头部结构。
// WLP1 是 WorldPackageLoadedContent.bytes 的字节布局约定，宿主在生成内容 blob 时按本布局编码；
// 读取由 ContentParser 负责，作者编码由 world_package_content_codec.hpp 提供。所有整数为小端；头结构使用
// #pragma pack 固定结构体的紧凑成员布局。
inline constexpr u32 kWorldPackageContentMagic = 0x31504C57u;  // 小端字节为 "WLP1"
inline constexpr u32 kWorldPackageContentSchemaVersion = 1;
inline constexpr std::size_t kWorldPackageContentHeaderBytes = 20;
inline constexpr std::size_t kWorldPackageContentFieldEntryBytes = 20;

#pragma pack(push, 1)
// WLP1 头部：20 字节。header_fingerprint 采用 FNV-1a 64 位，喂入顺序为
// magic(4) + schema_version(4) + entry_count(4)，供读取方快速检测头部损坏。
struct WorldPackageContentHeader {
    u32 magic = 0;
    u32 schema_version = 0;
    u32 entry_count = 0;
    u64 header_fingerprint = 0;
};

// WLP1 字段值条目头：20 字节；紧随其后跟 value_size 字节的载荷。
// 载荷按 kind 解释：NONE 无载荷；INTEGER/ENUM/BOOLEAN 小端 i64；REAL 小端 8 字节位表示；
// STRING/BYTES 直接拷贝到快照 bytes。
struct WorldPackageContentFieldEntry {
    u64 field_id = 0;
    WorldPackageFieldValueKind kind = WorldPackageFieldValueKind::NONE;
    // 是否携带作者声明的 value_fingerprint；false 时该字段按 0 处理，保持与快照默认一致。
    bool has_value_fingerprint = false;
    u64 value_fingerprint = 0;
    u16 value_size = 0;
};
#pragma pack(pop)

static_assert(sizeof(WorldPackageContentHeader) == kWorldPackageContentHeaderBytes);
static_assert(sizeof(WorldPackageContentFieldEntry) == kWorldPackageContentFieldEntryBytes);

} // namespace worldloom::package
