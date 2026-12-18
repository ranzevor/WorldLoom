#pragma once

#include <worldloom/kernel/world_values.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::kernel {

inline constexpr u32 kBranchOriginProofVersion = 1;
inline constexpr std::size_t kMaxBranchAncestorForks = 64;

struct BranchForkBoundary {
    WorldAddress parent{};
    WorldAddress child{};
    Revision revision = 0;
    WorldTime time = 0;
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    u64 event_prefix = 0;
    PublicationOrigin anchor{};
    [[nodiscard]] bool operator==(const BranchForkBoundary&) const = default;
};

struct BranchOriginState {
    ~BranchOriginState() = default;
    u32 proof_version = kBranchOriginProofVersion;
    WorldAddress root_address{};
    std::vector<BranchForkBoundary> forks = std::vector<BranchForkBoundary>(0);
    [[nodiscard]] bool operator==(const BranchOriginState&) const = default;
    void Swap(BranchOriginState& other) noexcept {
        std::swap(proof_version, other.proof_version);
        std::swap(root_address, other.root_address);
        forks.swap(other.forks);
    }
};

// absent 默认不分配；存在时深复制，完整准备后只交换拥有句柄。
class BranchOriginSection {
public:
    BranchOriginSection() noexcept = default;
    explicit BranchOriginSection(const BranchOriginState& state) : state_(std::make_unique<BranchOriginState>(state)) {}
    BranchOriginSection(const BranchOriginSection& other)
        : state_(other.state_ ? std::make_unique<BranchOriginState>(*other.state_) : nullptr) {}
    BranchOriginSection& operator=(const BranchOriginSection& other) {
        if (this != &other) { BranchOriginSection candidate(other); Swap(candidate); }
        return *this;
    }
    ~BranchOriginSection() = default;
    [[nodiscard]] bool IsPresent() const noexcept { return state_ != nullptr; }
    [[nodiscard]] const BranchOriginState* Get() const noexcept { return state_.get(); }
    [[nodiscard]] BranchOriginState* Get() noexcept { return state_.get(); }
    [[nodiscard]] bool operator==(const BranchOriginSection& other) const {
        return IsPresent() == other.IsPresent() && (!state_ || *state_ == *other.state_);
    }
    void Swap(BranchOriginSection& other) noexcept { state_.swap(other.state_); }
private:
    std::unique_ptr<BranchOriginState> state_;
};

class BranchOriginModel {
public:
    // origin_at 同步借用已拥有的事件表；只读访问，不复制整份历史或建立第二真值。
    template<class OriginAt>
    [[nodiscard]] static ErrorCode Validate(
        const BranchOriginState& state, WorldAddress address, TimeDomainId time_domain,
        DefinitionVersion definition_version, TimeDomainVersion time_domain_version,
        Revision revision, WorldTime time, std::size_t event_count, const OriginAt& origin_at,
        std::string* error = nullptr
    ) {
        const auto fail = [error](const char* reason) {
            if (error != nullptr) *error = reason;
            return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        };
        if (state.proof_version != kBranchOriginProofVersion) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (!address.IsValid() || !state.root_address.IsValid() || state.root_address.world_id != address.world_id ||
            time_domain == 0 || definition_version == 0 || time_domain_version == 0 ||
            state.forks.size() > kMaxBranchAncestorForks) return fail("分支来源的地址、版本或祖先容量无效");
        WorldAddress parent = state.root_address;
        Revision birth_revision = 0;
        WorldTime birth_time = 0;
        u64 birth_prefix = 0;
        DefinitionVersion prior_definition_version = 0;
        TimeDomainVersion prior_time_domain_version = 0;
        for (std::size_t i = 0; i < state.forks.size(); ++i) {
            const auto& edge = state.forks[i];
            if (edge.parent != parent || !edge.child.IsValid() || edge.child.world_id != address.world_id ||
                edge.child == state.root_address || edge.child == edge.parent || edge.time_domain != time_domain ||
                edge.definition_version == 0 || edge.time_domain_version == 0 ||
                edge.definition_version > definition_version || edge.time_domain_version > time_domain_version ||
                edge.definition_version < prior_definition_version || edge.time_domain_version < prior_time_domain_version ||
                edge.revision > revision || edge.time > time || edge.event_prefix > event_count ||
                (i != 0 && (edge.revision < birth_revision || edge.time < birth_time || edge.event_prefix < birth_prefix ||
                 (edge.event_prefix == birth_prefix && (edge.revision != birth_revision || edge.time != birth_time)))))
                return fail("分支父子链或分叉边界不连续");
            for (std::size_t j = 0; j < i; ++j)
                if (state.forks[j].child == edge.child) return fail("分支祖先地址重复或形成环");
            if (edge.event_prefix == 0) {
                if (edge.revision != 0 || !edge.anchor.IsAbsent()) return fail("空分叉边界不能携带发布来源");
            } else {
                const auto& anchor = origin_at(static_cast<std::size_t>(edge.event_prefix - 1));
                if (!anchor.IsValid() || edge.anchor != anchor || edge.revision != anchor.revision || edge.time != anchor.time ||
                    anchor.time_domain != edge.time_domain || anchor.definition_version > edge.definition_version ||
                    anchor.time_domain_version > edge.time_domain_version)
                    return fail("分叉锚没有对应的真实事件前缀");
            }
            parent = edge.child;
            birth_revision = edge.revision;
            birth_time = edge.time;
            birth_prefix = edge.event_prefix;
            prior_definition_version = edge.definition_version;
            prior_time_domain_version = edge.time_domain_version;
        }
        if (parent != address) return fail("分支来源链没有到达当前地址");
        if (event_count == 0 && (!state.forks.empty() && (revision != 0 || time != birth_time)))
            return fail("空事件分支没有发布可用于改变初始边界");
        DefinitionVersion previous_definition_version = 0;
        TimeDomainVersion previous_time_domain_version = 0;
        for (std::size_t i = 0; i < event_count; ++i) {
            const auto& origin = origin_at(i);
            if (!origin.IsValid() || origin.time_domain != time_domain || origin.definition_version > definition_version ||
                origin.time_domain_version > time_domain_version || origin.revision > revision || origin.time > time ||
                origin.definition_version < previous_definition_version ||
                origin.time_domain_version < previous_time_domain_version ||
                !Contains(state, address, event_count, i, origin))
                return fail("发布来源不在其分支出生与离开区间内");
            previous_definition_version = origin.definition_version;
            previous_time_domain_version = origin.time_domain_version;
        }
        return ErrorCode::SUCCESS;
    }

    // 区间谓词只用于已验证的链；完整来源结构与版本由 Validate 核对。
    [[nodiscard]] static bool Contains(
        const BranchOriginState& state, WorldAddress address, std::size_t event_count,
        std::size_t event_index, const PublicationOrigin& origin
    ) noexcept {
        WorldAddress issuing = state.root_address;
        u64 birth_prefix = 0;
        Revision birth_revision = 0;
        WorldTime birth_time = 0;
        DefinitionVersion birth_definition_version = 0;
        TimeDomainVersion birth_time_domain_version = 0;
        bool has_birth = false;
        for (std::size_t i = 0; i <= state.forks.size(); ++i) {
            const bool has_leave = i < state.forks.size();
            const auto* leave = has_leave ? &state.forks[i] : nullptr;
            const u64 leave_prefix = has_leave ? leave->event_prefix : event_count;
            if (issuing == origin.address) {
                return event_index >= birth_prefix && event_index < leave_prefix &&
                    (!has_birth || (origin.revision > birth_revision && origin.time >= birth_time &&
                        origin.definition_version >= birth_definition_version &&
                        origin.time_domain_version >= birth_time_domain_version)) &&
                    (!has_leave || (origin.revision <= leave->revision && origin.time <= leave->time &&
                        origin.definition_version <= leave->definition_version &&
                        origin.time_domain_version <= leave->time_domain_version)) &&
                    (has_leave || issuing == address);
            }
            if (!has_leave) break;
            issuing = leave->child;
            birth_prefix = leave->event_prefix;
            birth_revision = leave->revision;
            birth_time = leave->time;
            birth_definition_version = leave->definition_version;
            birth_time_domain_version = leave->time_domain_version;
            has_birth = true;
        }
        return false;
    }
};

} // namespace worldloom::kernel
