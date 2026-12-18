#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>

#include <bit>
#include <compare>
#include <map>
#include <string>
#include <type_traits>
#include <variant>

namespace worldloom::kernel {

// 共享的身份、时间与可解释值；关系模型与运行时只向此头依赖，避免源码循环。
using worldloom::core::ErrorCode;
using worldloom::core::f64;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;

using RuleId = u64;
using ActionId = u64;
using EventId = u64;
using Revision = u64;
using WorldTime = i64;
using TimeDomainId = u32;
using DefinitionVersion = u64;
using TimeDomainVersion = u64;

struct WorldAddress {
    u64 world_id = 0;
    u64 branch_id = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return world_id != 0 && branch_id != 0;
    }

    constexpr auto operator<=>(const WorldAddress&) const noexcept = default;
};

struct PersistentIdentity {
    u64 value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr auto operator<=>(const PersistentIdentity&) const noexcept = default;
};

enum class WorldEventKind : u8 {
    ENTITY_CREATED = 1,
    ACTION_COMMITTED = 2,
    TIME_ADVANCED = 3
};

// 原发布来源与分支内操作地址分别保存；历史版本不能从当前安装版本回填。
struct PublicationOrigin {
    WorldAddress address{};
    EventId event_id = 0;
    Revision revision = 0;
    WorldTime time = 0;
    WorldEventKind kind = static_cast<WorldEventKind>(0);
    PersistentIdentity entity{};
    ActionId action_id = 0;
    RuleId rule_id = 0;
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;

    [[nodiscard]] constexpr bool IsAbsent() const noexcept {
        return *this == PublicationOrigin{};
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        if (!address.IsValid() || event_id == 0 || revision == 0 || time_domain == 0 ||
            definition_version == 0 || time_domain_version == 0) return false;
        switch (kind) {
            case WorldEventKind::ENTITY_CREATED:
                return entity.IsValid() && action_id == 0 && rule_id == 0;
            case WorldEventKind::ACTION_COMMITTED:
                return !entity.IsValid() && action_id != 0 && rule_id != 0;
            case WorldEventKind::TIME_ADVANCED:
                return !entity.IsValid() && action_id == 0 && rule_id == 0;
            default: return false;
        }
    }
    constexpr auto operator<=>(const PublicationOrigin&) const noexcept = default;
};

template<class Tag>
struct IssuedIdentity {
    WorldAddress address{};
    u64 value = 0;
    constexpr IssuedIdentity() noexcept = default;
    constexpr IssuedIdentity(WorldAddress issuing_address, u64 local_value) noexcept
        : address(issuing_address), value(local_value) {}
    [[nodiscard]] constexpr bool IsValid() const noexcept { return address.IsValid() && value != 0; }
    constexpr auto operator<=>(const IssuedIdentity&) const noexcept = default;
};
struct EntityIssuanceTag;
struct ActionIssuanceTag;
struct EventIssuanceTag;
struct RelationIssuanceTag;
using IssuedEntityIdentity = IssuedIdentity<EntityIssuanceTag>;
using IssuedActionIdentity = IssuedIdentity<ActionIssuanceTag>;
using IssuedEventIdentity = IssuedIdentity<EventIssuanceTag>;
using IssuedRelationIdentity = IssuedIdentity<RelationIssuanceTag>;

enum class PropertyValueKind : u8 {
    NONE = 0,
    BOOLEAN = 1,
    SIGNED_INTEGER = 2,
    UNSIGNED_INTEGER = 3,
    REAL = 4,
    TEXT = 5
};

// 目前用于跨世界基础契约的可解释标量。复杂组件由后续模式层负责，不能
// 把未支持的类型静默降级成字符串。
class PropertyValue {
public:
    using Storage = std::variant<std::monostate, bool, i64, u64, f64, std::string>;

    PropertyValue() = default;
    PropertyValue(bool value) : value_(value) {}
    PropertyValue(i64 value) : value_(value) {}
    PropertyValue(u64 value) : value_(value) {}
    PropertyValue(f64 value) : value_(value) {}
    // 同步借用并复制文本；按值形参会在进入构造体前触发 Debug 的 noexcept 字符串移动。
    PropertyValue(const std::string& value) : value_(std::in_place_type<std::string>, value) {}
    PropertyValue(const char* value) : value_(std::in_place_type<std::string>, value == nullptr ? "" : value) {}
    // 先构造有效空 alternative，再复制实际值；文本分配失败时析构已有的有效存储，
    // 避免 GNU 13 variant 复制构造尚未设置索引时的异常展开。失值来源由 visit 明确拒绝。
    PropertyValue(const PropertyValue& other) : value_(std::in_place_type<std::monostate>) {
        std::visit([this](const auto& value) { value_.emplace<std::decay_t<decltype(value)>>(value); }, other.value_);
    }
    // 字符串代理在 MSVC Debug 的 noexcept 移动构造中也可能分配。复制不消费源，失败可传播。
    PropertyValue(PropertyValue&& other) : PropertyValue(static_cast<const PropertyValue&>(other)) {}
    PropertyValue& operator=(const PropertyValue& other) {
        if (this == &other) return *this;
        std::visit([this](const auto& value) { value_.emplace<std::decay_t<decltype(value)>>(value); }, other.value_);
        return *this;
    }
    PropertyValue& operator=(PropertyValue&& other) { return *this = static_cast<const PropertyValue&>(other); }

    [[nodiscard]] PropertyValueKind Kind() const noexcept {
        switch (value_.index()) {
            case 1: return PropertyValueKind::BOOLEAN;
            case 2: return PropertyValueKind::SIGNED_INTEGER;
            case 3: return PropertyValueKind::UNSIGNED_INTEGER;
            case 4: return PropertyValueKind::REAL;
            case 5: return PropertyValueKind::TEXT;
            default: return PropertyValueKind::NONE;
        }
    }

    [[nodiscard]] bool IsPresent() const noexcept {
        return !value_.valueless_by_exception() && !std::holds_alternative<std::monostate>(value_);
    }

    [[nodiscard]] bool IsNumeric() const noexcept {
        return std::holds_alternative<i64>(value_) ||
               std::holds_alternative<u64>(value_) ||
               std::holds_alternative<f64>(value_);
    }

    [[nodiscard]] const Storage& StorageValue() const noexcept { return value_; }

    // 状态边界按表示比较，保留实数正负零；避免检查点并发校验漏掉位变化。
    [[nodiscard]] bool operator==(const PropertyValue& other) const noexcept {
        if (Kind() != other.Kind()) return false;
        if (Kind() == PropertyValueKind::REAL) {
            return std::bit_cast<u64>(std::get<f64>(value_)) ==
                std::bit_cast<u64>(std::get<f64>(other.value_));
        }
        return value_ == other.value_;
    }

private:
    Storage value_{};
};

struct EntityState {
    PersistentIdentity identity{};
    std::map<u32, PropertyValue> fields;
    PublicationOrigin born{};
    [[nodiscard]] bool operator==(const EntityState&) const = default;
};

} // namespace worldloom::kernel
