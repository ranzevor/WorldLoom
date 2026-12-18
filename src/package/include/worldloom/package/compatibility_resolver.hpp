#pragma once

#include <worldloom/package/semver_resolver.hpp>
#include <worldloom/package/capability_contract.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace worldloom::package {

using SemVerVersion = worldloom::package::SemVerVersionPOD;

enum class SemVerBoundOp : std::uint8_t {
    EXACT = 0,
    GTE = 1,
    GT = 2,
    LTE = 3,
    LT = 4,
    CARET = 5,
    TILDE = 6
};

struct SemVerComparator {
    SemVerBoundOp op = SemVerBoundOp::EXACT;
    SemVerVersion version{};

    [[nodiscard]] bool operator==(const SemVerComparator&) const = default;
};

struct SemVerRangeClause {
    std::vector<SemVerComparator> comparators;

    [[nodiscard]] bool operator==(const SemVerRangeClause&) const = default;
};

struct SemVerRange {
    std::vector<SemVerRangeClause> alternatives;

    [[nodiscard]] bool operator==(const SemVerRange&) const = default;
};

namespace resolver_detail {

inline std::string_view TrimAscii(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

inline bool ParseUint32Component(std::string_view text, std::uint32_t& out) noexcept {
    if (text.empty()) return false;
    if (text.size() > 1 && text.front() == '0') return false;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return false;
    }
    std::uint32_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return false;
    out = parsed;
    return true;
}

} // namespace resolver_detail

inline bool ParseSemVer(std::string_view text, SemVerVersion& out) noexcept {
    const std::string_view trimmed = resolver_detail::TrimAscii(text);
    const auto dot1 = trimmed.find('.');
    if (dot1 == std::string_view::npos) return false;
    const auto dot2 = trimmed.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos || trimmed.find('.', dot2 + 1) != std::string_view::npos) return false;
    SemVerVersion parsed{};
    if (!resolver_detail::ParseUint32Component(trimmed.substr(0, dot1), parsed.major) ||
        !resolver_detail::ParseUint32Component(trimmed.substr(dot1 + 1, dot2 - dot1 - 1), parsed.minor) ||
        !resolver_detail::ParseUint32Component(trimmed.substr(dot2 + 1), parsed.patch)) {
        return false;
    }
    out = parsed;
    return true;
}

inline std::string FormatSemVer(const SemVerVersion& version) {
    return std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
}

inline bool SatisfiesComparator(const SemVerVersion& actual, const SemVerComparator& comp) noexcept {
    using BaseResolver = worldloom::package::SemVerDependencyResolver<>;
    switch (comp.op) {
        case SemVerBoundOp::EXACT:
            return BaseResolver::CheckVersionConstraint(actual, worldloom::package::ConstraintOp::OP_EXACT, comp.version);
        case SemVerBoundOp::GTE:
            return BaseResolver::CheckVersionConstraint(actual, worldloom::package::ConstraintOp::OP_GTE, comp.version);
        case SemVerBoundOp::GT:
            return actual > comp.version;
        case SemVerBoundOp::LTE:
            return actual <= comp.version;
        case SemVerBoundOp::LT:
            return actual < comp.version;
        case SemVerBoundOp::CARET:
            return BaseResolver::CheckVersionConstraint(actual, worldloom::package::ConstraintOp::OP_CARET, comp.version);
        case SemVerBoundOp::TILDE:
            return BaseResolver::CheckVersionConstraint(actual, worldloom::package::ConstraintOp::OP_TILDE, comp.version);
    }
    return false;
}

inline bool SatisfiesRange(const SemVerVersion& actual, const SemVerRange& range) noexcept {
    if (range.alternatives.empty()) return true;
    for (const auto& clause : range.alternatives) {
        bool clause_ok = true;
        for (const auto& comp : clause.comparators) {
            if (!SatisfiesComparator(actual, comp)) {
                clause_ok = false;
                break;
            }
        }
        if (clause_ok) return true;
    }
    return false;
}

inline bool ParseSemVerRange(std::string_view text, SemVerRange& out) {
    SemVerRange parsed;
    std::string_view remaining = resolver_detail::TrimAscii(text);
    if (remaining.empty()) return false;
    while (true) {
        const auto bar_pos = remaining.find("||");
        const std::string_view raw_clause =
            resolver_detail::TrimAscii(bar_pos == std::string_view::npos ? remaining : remaining.substr(0, bar_pos));
        if (raw_clause.empty()) return false;
        SemVerRangeClause clause;
        if (raw_clause != "*") {
            std::size_t pos = 0;
            while (pos < raw_clause.size()) {
                while (pos < raw_clause.size() && (raw_clause[pos] == ' ' || raw_clause[pos] == '\t')) ++pos;
                if (pos >= raw_clause.size()) break;
                std::size_t next = pos;
                while (next < raw_clause.size() && raw_clause[next] != ' ' && raw_clause[next] != '\t') ++next;
                std::string_view token = raw_clause.substr(pos, next - pos);
                pos = next;
                SemVerComparator comp;
                if (token.starts_with(">=")) {
                    comp.op = SemVerBoundOp::GTE;
                    token.remove_prefix(2);
                } else if (token.starts_with("<=")) {
                    comp.op = SemVerBoundOp::LTE;
                    token.remove_prefix(2);
                } else if (token.starts_with('>')) {
                    comp.op = SemVerBoundOp::GT;
                    token.remove_prefix(1);
                } else if (token.starts_with('<')) {
                    comp.op = SemVerBoundOp::LT;
                    token.remove_prefix(1);
                } else if (token.starts_with('^')) {
                    comp.op = SemVerBoundOp::CARET;
                    token.remove_prefix(1);
                } else if (token.starts_with('~')) {
                    comp.op = SemVerBoundOp::TILDE;
                    token.remove_prefix(1);
                } else if (token.starts_with('=')) {
                    comp.op = SemVerBoundOp::EXACT;
                    token.remove_prefix(1);
                } else {
                    comp.op = SemVerBoundOp::EXACT;
                }
                if (!ParseSemVer(token, comp.version)) return false;
                clause.comparators.push_back(comp);
            }
            if (clause.comparators.empty()) return false;
        }
        parsed.alternatives.push_back(std::move(clause));
        if (bar_pos == std::string_view::npos) break;
        remaining = resolver_detail::TrimAscii(remaining.substr(bar_pos + 2));
        if (remaining.empty()) return false;
    }
    out = std::move(parsed);
    return true;
}

inline std::string FormatSemVerComparator(const SemVerComparator& comp) {
    switch (comp.op) {
        case SemVerBoundOp::EXACT: return "=" + FormatSemVer(comp.version);
        case SemVerBoundOp::GTE: return ">=" + FormatSemVer(comp.version);
        case SemVerBoundOp::GT: return ">" + FormatSemVer(comp.version);
        case SemVerBoundOp::LTE: return "<=" + FormatSemVer(comp.version);
        case SemVerBoundOp::LT: return "<" + FormatSemVer(comp.version);
        case SemVerBoundOp::CARET: return "^" + FormatSemVer(comp.version);
        case SemVerBoundOp::TILDE: return "~" + FormatSemVer(comp.version);
    }
    return FormatSemVer(comp.version);
}

inline std::string FormatSemVerRange(const SemVerRange& range) {
    if (range.alternatives.empty()) return "*";
    std::string out;
    for (std::size_t i = 0; i < range.alternatives.size(); ++i) {
        if (i > 0) out += " || ";
        const auto& clause = range.alternatives[i];
        if (clause.comparators.empty()) {
            out += "*";
            continue;
        }
        for (std::size_t j = 0; j < clause.comparators.size(); ++j) {
            if (j > 0) out += ' ';
            out += FormatSemVerComparator(clause.comparators[j]);
        }
    }
    return out;
}

struct PackageDependencyEdge {
    std::string target_package;
    SemVerRange constraint;

    [[nodiscard]] bool operator==(const PackageDependencyEdge&) const = default;
};

struct PackageCandidate {
    std::string package_id;
    SemVerVersion version{};
    std::string content_id;
    std::vector<PackageDependencyEdge> dependencies;
    std::vector<kernel::VersionRef> capability_contracts;
};

enum class DependencySolveStatus : std::uint8_t {
    RESOLVED = 0,
    INVALID_INPUT = 1,
    MISSING_PACKAGE = 2,
    UNSATISFIABLE_CONSTRAINTS = 3,
    CYCLIC_DEPENDENCY = 4,
    STEP_LIMIT_EXCEEDED = 5
};

struct DependencyConstraintRecord {
    std::string requester;
    std::string target_package;
    SemVerRange constraint;
};

struct ResolvedPackage {
    std::string package_id;
    SemVerVersion version{};
    std::string content_id;
    std::vector<kernel::VersionRef> capability_contracts;
};

struct DependencySolveResult {
    DependencySolveStatus status = DependencySolveStatus::INVALID_INPUT;
    std::vector<ResolvedPackage> assignments;
    std::vector<std::string> load_order;
    std::vector<std::string> cycle_path;
    std::vector<DependencyConstraintRecord> conflicting_constraints;
    std::string lock_digest;
    std::string diagnostic_message;
};

class CompatibilityDependencySolver {
public:
    bool AddCandidate(PackageCandidate candidate, std::string* error = nullptr) {
        if (candidate.package_id.empty()) {
            if (error) *error = "Candidate package_id must not be empty";
            return false;
        }
        std::map<std::string, std::vector<SemVerRange>> grouped_edges;
        for (auto& edge : candidate.dependencies) {
            if (edge.target_package.empty()) {
                if (error) *error = "Dependency target_package must not be empty";
                return false;
            }
            grouped_edges[edge.target_package].push_back(std::move(edge.constraint));
        }
        candidate.dependencies.clear();
        for (auto& [target, ranges] : grouped_edges) {
            SemVerRange combined;
            if (!IntersectRangeList(ranges, combined)) {
                candidate.dependencies.push_back({target, std::move(ranges.front())});
                for (std::size_t idx = 1; idx < ranges.size(); ++idx) {
                    candidate.dependencies.push_back({target, std::move(ranges[idx])});
                }
            } else {
                candidate.dependencies.push_back({target, std::move(combined)});
            }
        }
        auto& bucket = catalog_[candidate.package_id];
        for (const auto& existing : bucket) {
            if (existing.version == candidate.version && existing.content_id == candidate.content_id) {
                if (error) *error = "Duplicate package candidate " + candidate.package_id + "@" + FormatSemVer(candidate.version);
                return false;
            }
        }
        bucket.push_back(std::move(candidate));
        std::sort(bucket.begin(), bucket.end(), [](const PackageCandidate& a, const PackageCandidate& b) {
            if (a.version != b.version) return a.version > b.version;
            return core::Utf8ByteLess(a.content_id, b.content_id);
        });
        return true;
    }

    void Clear() noexcept { catalog_.clear(); }

    [[nodiscard]] DependencySolveResult Solve(
        const std::vector<PackageDependencyEdge>& roots,
        std::size_t max_search_steps = 100000) const {
        DependencySolveResult out;
        if (roots.empty()) {
            out.status = DependencySolveStatus::INVALID_INPUT;
            out.diagnostic_message = "At least one root requirement is required";
            return out;
        }

        SearchState state;
        for (const auto& root : roots) {
            if (root.target_package.empty()) {
                out.status = DependencySolveStatus::INVALID_INPUT;
                out.diagnostic_message = "Root dependency target_package must not be empty";
                return out;
            }
            state.requirements[root.target_package].push_back({"<root>", root.target_package, root.constraint});
        }

        FailureTrack failure;
        failure.max_steps = max_search_steps == 0 ? 1 : max_search_steps;
        if (!Search(state, failure)) {
            if (failure.step_limit_hit) {
                out.status = DependencySolveStatus::STEP_LIMIT_EXCEEDED;
                out.diagnostic_message = "Dependency resolution exceeded maximum search step budget";
                return out;
            }
            if (!failure.cycle_path.empty()) {
                out.status = DependencySolveStatus::CYCLIC_DEPENDENCY;
                out.cycle_path = std::move(failure.cycle_path);
                out.diagnostic_message = "Cyclic dependency detected: ";
                for (std::size_t idx = 0; idx < out.cycle_path.size(); ++idx) {
                    if (idx > 0) out.diagnostic_message += " -> ";
                    out.diagnostic_message += out.cycle_path[idx];
                }
                return out;
            }
            if (!failure.missing_package.empty() && failure.best_conflicts.empty()) {
                out.status = DependencySolveStatus::MISSING_PACKAGE;
                out.conflicting_constraints = std::move(failure.missing_conflicts);
                out.diagnostic_message = "Missing package in catalog: " + failure.missing_package;
                return out;
            }
            out.status = !failure.missing_package.empty() && failure.best_conflicts.empty()
                ? DependencySolveStatus::MISSING_PACKAGE
                : DependencySolveStatus::UNSATISFIABLE_CONSTRAINTS;
            out.conflicting_constraints = std::move(failure.best_conflicts);
            if (!failure.missing_package.empty() && out.conflicting_constraints.empty()) {
                out.status = DependencySolveStatus::MISSING_PACKAGE;
                out.conflicting_constraints = std::move(failure.missing_conflicts);
                out.diagnostic_message = "Missing package in catalog: " + failure.missing_package;
            } else {
                out.diagnostic_message = FormatConflictMessage(out.conflicting_constraints);
            }
            return out;
        }

        out.status = DependencySolveStatus::RESOLVED;
        out.load_order = std::move(failure.resolved_order);
        out.assignments.reserve(out.load_order.size());
        core::Value::Array canonical_entries;
        for (const auto& pkg_id : out.load_order) {
            const auto& cand = catalog_.at(pkg_id).at(failure.resolved_assignment.at(pkg_id));
            out.assignments.push_back({cand.package_id, cand.version, cand.content_id, cand.capability_contracts});
            canonical_entries.emplace_back(core::Value::Object{
                {"package_id", core::Value(cand.package_id)},
                {"version", core::Value(FormatSemVer(cand.version))},
                {"content_id", core::Value(cand.content_id)}
            });
        }
        std::vector<std::uint8_t> encoded;
        if (core::EncodeValue(core::Value(std::move(canonical_entries)), encoded) == core::ValueError::NONE) {
            out.lock_digest = kernel::definition_detail::Digest(encoded);
        }
        out.diagnostic_message = "Resolved " + std::to_string(out.assignments.size()) + " package(s)";
        return out;
    }

private:
    struct SearchState {
        std::map<std::string, std::size_t> assigned;
        std::map<std::string, std::vector<DependencyConstraintRecord>> requirements;
    };

    struct FailureTrack {
        std::size_t steps = 0;
        std::size_t max_steps = 100000;
        bool step_limit_hit = false;
        std::size_t deepest_depth = 0;
        std::string missing_package;
        std::vector<DependencyConstraintRecord> missing_conflicts;
        std::vector<DependencyConstraintRecord> best_conflicts;
        std::vector<std::string> cycle_path;
        std::map<std::string, std::size_t> resolved_assignment;
        std::vector<std::string> resolved_order;
    };

    static bool IntersectRangeList(const std::vector<SemVerRange>& ranges, SemVerRange& combined) {
        if (ranges.empty()) {
            combined = SemVerRange{};
            return true;
        }
        SemVerRange current = ranges.front();
        if (current.alternatives.empty()) {
            current.alternatives.push_back(SemVerRangeClause{});
        }
        for (std::size_t r = 1; r < ranges.size(); ++r) {
            const auto& rhs_alts = ranges[r].alternatives;
            if (rhs_alts.empty()) continue;
            SemVerRange next;
            if (current.alternatives.size() * rhs_alts.size() > 256) return false;
            for (const auto& lhs_clause : current.alternatives) {
                for (const auto& rhs_clause : rhs_alts) {
                    SemVerRangeClause merged = lhs_clause;
                    merged.comparators.insert(merged.comparators.end(), rhs_clause.comparators.begin(), rhs_clause.comparators.end());
                    next.alternatives.push_back(std::move(merged));
                }
            }
            current = std::move(next);
        }
        combined = std::move(current);
        return true;
    }

    static std::string FormatConflictMessage(const std::vector<DependencyConstraintRecord>& records) {
        if (records.empty()) return "No compatible candidate assignment satisfies dependency constraints";
        std::string msg = "Unsatisfiable constraints for package '" + records.front().target_package + "': ";
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (i > 0) msg += "; ";
            msg += records[i].requester + " requires " + FormatSemVerRange(records[i].constraint);
        }
        return msg;
    }

    bool TopologicalVerify(
        const std::map<std::string, std::size_t>& assigned,
        std::vector<std::string>& out_order,
        std::vector<std::string>& out_cycle) const {
        enum class Mark : std::uint8_t { UNVISITED = 0, VISITING = 1, DONE = 2 };
        std::map<std::string, Mark> state;
        std::vector<std::string> stack;
        std::vector<std::string> order;
        for (const auto& [pkg, idx] : assigned) {
            (void)idx;
            state.emplace(pkg, Mark::UNVISITED);
        }

        const auto dfs = [&](auto& self, const std::string& node) -> bool {
            state[node] = Mark::VISITING;
            stack.push_back(node);
            const auto& cand = catalog_.at(node).at(assigned.at(node));
            std::set<std::string> unique_targets;
            for (const auto& edge : cand.dependencies) {
                unique_targets.insert(edge.target_package);
            }
            for (const auto& target : unique_targets) {
                if (!assigned.contains(target)) continue;
                const Mark mark = state[target];
                if (mark == Mark::VISITING) {
                    const auto it = std::find(stack.begin(), stack.end(), target);
                    out_cycle.clear();
                    for (auto cur = it; cur != stack.end(); ++cur) {
                        const auto& cur_cand = catalog_.at(*cur).at(assigned.at(*cur));
                        out_cycle.push_back(*cur + "@" + FormatSemVer(cur_cand.version));
                    }
                    const auto& tgt_cand = catalog_.at(target).at(assigned.at(target));
                    out_cycle.push_back(target + "@" + FormatSemVer(tgt_cand.version));
                    return false;
                }
                if (mark == Mark::UNVISITED && !self(self, target)) {
                    return false;
                }
            }
            stack.pop_back();
            state[node] = Mark::DONE;
            order.push_back(node);
            return true;
        };

        for (const auto& [pkg, idx] : assigned) {
            (void)idx;
            if (state[pkg] == Mark::UNVISITED && !dfs(dfs, pkg)) return false;
        }
        out_order = std::move(order);
        return true;
    }

    bool Search(SearchState& state, FailureTrack& failure) const {
        if (++failure.steps > failure.max_steps) {
            failure.step_limit_hit = true;
            return false;
        }

        std::string next_pkg;
        std::vector<std::size_t> next_choices;
        bool has_unassigned = false;

        for (const auto& [pkg, records] : state.requirements) {
            const auto cat_it = catalog_.find(pkg);
            if (cat_it == catalog_.end()) {
                if (failure.missing_package.empty() && state.assigned.size() >= failure.deepest_depth) {
                    failure.deepest_depth = state.assigned.size();
                    failure.missing_package = pkg;
                    failure.missing_conflicts = records;
                }
                return false;
            }
            const auto& candidates = cat_it->second;
            const auto assigned_it = state.assigned.find(pkg);
            if (assigned_it != state.assigned.end()) {
                const auto& chosen = candidates[assigned_it->second];
                for (const auto& rec : records) {
                    if (!SatisfiesRange(chosen.version, rec.constraint)) {
                        if (state.assigned.size() >= failure.deepest_depth) {
                            failure.deepest_depth = state.assigned.size();
                            failure.best_conflicts = records;
                        }
                        return false;
                    }
                }
                continue;
            }

            std::vector<std::size_t> surviving;
            for (std::size_t idx = 0; idx < candidates.size(); ++idx) {
                bool ok = true;
                for (const auto& rec : records) {
                    if (!SatisfiesRange(candidates[idx].version, rec.constraint)) {
                        ok = false;
                        break;
                    }
                }
                if (ok) surviving.push_back(idx);
            }
            if (surviving.empty()) {
                if (state.assigned.size() >= failure.deepest_depth) {
                    failure.deepest_depth = state.assigned.size();
                    failure.best_conflicts = records;
                }
                return false;
            }
            if (!has_unassigned || surviving.size() < next_choices.size()) {
                has_unassigned = true;
                next_pkg = pkg;
                next_choices = std::move(surviving);
            }
        }

        if (!has_unassigned) {
            std::vector<std::string> order;
            std::vector<std::string> cycle;
            if (!TopologicalVerify(state.assigned, order, cycle)) {
                if (failure.cycle_path.empty()) failure.cycle_path = std::move(cycle);
                return false;
            }
            failure.resolved_assignment = state.assigned;
            failure.resolved_order = std::move(order);
            return true;
        }

        const auto& pkg_candidates = catalog_.at(next_pkg);
        for (const std::size_t idx : next_choices) {
            const auto& candidate = pkg_candidates[idx];
            state.assigned.emplace(next_pkg, idx);
            const std::string requester_label = next_pkg + "@" + FormatSemVer(candidate.version);
            for (const auto& edge : candidate.dependencies) {
                state.requirements[edge.target_package].push_back({requester_label, edge.target_package, edge.constraint});
            }
            if (Search(state, failure)) return true;
            for (const auto& edge : candidate.dependencies) {
                auto req_it = state.requirements.find(edge.target_package);
                if (req_it != state.requirements.end()) {
                    req_it->second.pop_back();
                    if (req_it->second.empty()) state.requirements.erase(req_it);
                }
            }
            state.assigned.erase(next_pkg);
            if (failure.step_limit_hit) return false;
        }
        return false;
    }

    std::map<std::string, std::vector<PackageCandidate>> catalog_;
};

enum class UpgradeDisposition : std::uint8_t {
    UNSPECIFIED = 0,
    BLOCK_UPGRADE = 1,
    SYNCHRONOUS_MIGRATE = 2,
    DEFER_BINDING = 3,
    ISOLATED_COMPATIBLE = 4
};

enum class UpgradeOutcome : std::uint8_t {
    ADOPTED_TARGET = 0,
    ADOPTED_WITH_DEFERRED = 1,
    ADOPTED_WITH_ISOLATION = 2,
    BLOCKED = 3,
    MISSING_POLICY = 4,
    PREPARATION_FAILED = 5
};

enum class BindingState : std::uint8_t {
    ACTIVE_ON_TARGET = 0,
    ACTIVE_ON_SOURCE = 1,
    BLOCKED_CONFLICT = 2,
    DEFERRED = 3,
    ISOLATED_READ_ONLY = 4,
    MISSING_DISPOSITION = 5,
    PREPARATION_ERROR = 6
};

struct HistoricalBoundaryPin {
    kernel::VersionRef source_world;
    std::uint64_t pinned_revision = 0;
    bool read_only = true;
    std::string access_mode = "read_only_snapshot";
};

struct ConsumerCapabilityBindingSpec {
    std::string binding_id;
    kernel::VersionRef source_requirement;
    kernel::VersionRef source_provider;
    std::optional<kernel::VersionRef> target_requirement;
    kernel::VersionRef target_provider;
    std::vector<kernel::VersionRef> target_mappings;
    UpgradeDisposition disposition = UpgradeDisposition::UNSPECIFIED;
    bool target_preparation_ready = true;
    std::string target_preparation_error;
    kernel::VersionRef source_world;
    std::uint64_t source_revision = 0;
};

struct ConsumerCapabilityBindingResolution {
    std::string binding_id;
    BindingState state = BindingState::MISSING_DISPOSITION;
    bool read_only = false;
    bool allows_write = true;
    kernel::VersionRef active_requirement;
    kernel::VersionRef active_provider;
    std::optional<HistoricalBoundaryPin> isolation_pin;
    std::optional<CapabilityCompatibilityReport> compatibility_report;
    std::vector<std::string> recovery_conditions;
    std::string reason;
};

struct UpgradeEvaluationResult {
    UpgradeOutcome outcome = UpgradeOutcome::MISSING_POLICY;
    bool target_adopted = false;
    bool has_deferred = false;
    bool has_isolated = false;
    std::vector<ConsumerCapabilityBindingResolution> bindings;
    std::string diagnostic_message;
};

inline bool ValidateBindingWriteAccess(
    const ConsumerCapabilityBindingResolution& binding,
    std::string* error = nullptr) {
    if (binding.read_only || binding.state == BindingState::ISOLATED_READ_ONLY) {
        if (error) {
            *error = "Write rejected: binding '" + binding.binding_id + "' is pinned to read-only historical world boundary";
        }
        return false;
    }
    if (!binding.allows_write || binding.state == BindingState::DEFERRED ||
        binding.state == BindingState::BLOCKED_CONFLICT || binding.state == BindingState::PREPARATION_ERROR) {
        if (error) {
            *error = "Write rejected: binding '" + binding.binding_id + "' does not allow write operations in current state";
        }
        return false;
    }
    return true;
}

inline kernel::DefinitionError EvaluateWorldUpgrade(
    const kernel::DefinitionSnapshot& snapshot,
    const DependencySolveResult* solved_dependencies,
    std::span<const ConsumerCapabilityBindingSpec> specs,
    const core::Value& context,
    UpgradeEvaluationResult& out,
    kernel::DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        UpgradeEvaluationResult eval;
        if (specs.empty()) {
            return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::VALIDATION_FAILED, "upgrade",
                                                   "World upgrade evaluation requires at least one consumer binding");
        }
        if (solved_dependencies && solved_dependencies->status != DependencySolveStatus::RESOLVED) {
            eval.outcome = UpgradeOutcome::PREPARATION_FAILED;
            eval.diagnostic_message = solved_dependencies->diagnostic_message;
            for (const auto& spec : specs) {
                ConsumerCapabilityBindingResolution res;
                res.binding_id = spec.binding_id;
                res.state = BindingState::ACTIVE_ON_SOURCE;
                res.active_requirement = spec.source_requirement;
                res.active_provider = spec.source_provider;
                res.reason = solved_dependencies->diagnostic_message;
                eval.bindings.push_back(std::move(res));
            }
            out = std::move(eval);
            return kernel::DefinitionError::NONE;
        }

        bool any_prep_error = false;
        bool any_blocked = false;
        bool any_missing_policy = false;
        std::string first_blocker_msg;

        for (const auto& spec : specs) {
            if (spec.binding_id.empty()) {
                return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::VALIDATION_FAILED, "upgrade/binding",
                                                       "Binding identity must not be empty");
            }
            ConsumerCapabilityBindingResolution res;
            res.binding_id = spec.binding_id;
            res.active_requirement = spec.source_requirement;
            res.active_provider = spec.source_provider;

            if (spec.disposition == UpgradeDisposition::ISOLATED_COMPATIBLE) {
                res.state = BindingState::ISOLATED_READ_ONLY;
                res.read_only = true;
                res.allows_write = false;
                res.isolation_pin = HistoricalBoundaryPin{spec.source_world, spec.source_revision, true, "read_only_snapshot"};
                res.reason = "Consumer bound to immutable read-only historical world boundary";
                eval.has_isolated = true;
                eval.bindings.push_back(std::move(res));
                continue;
            }

            if (spec.disposition == UpgradeDisposition::SYNCHRONOUS_MIGRATE) {
                if (!spec.target_preparation_ready) {
                    res.state = BindingState::PREPARATION_ERROR;
                    res.allows_write = false;
                    res.reason = spec.target_preparation_error.empty()
                        ? "Target consumer preparation failed"
                        : spec.target_preparation_error;
                    any_prep_error = true;
                    if (first_blocker_msg.empty()) first_blocker_msg = res.reason;
                    eval.bindings.push_back(std::move(res));
                    continue;
                }
                if (!spec.target_requirement) {
                    res.state = BindingState::PREPARATION_ERROR;
                    res.allows_write = false;
                    res.reason = "SYNCHRONOUS_MIGRATE requires an explicit target_requirement";
                    any_prep_error = true;
                    if (first_blocker_msg.empty()) first_blocker_msg = res.reason;
                    eval.bindings.push_back(std::move(res));
                    continue;
                }
                CapabilityCompatibilityReport report;
                const auto err = CheckCapabilityCompatibility(snapshot, *spec.target_requirement, spec.target_provider,
                                                              spec.target_mappings, context, report, diagnostic);
                if (err != kernel::DefinitionError::NONE) return err;
                res.compatibility_report = report;
                if (report.status != CompatibilityStatus::SATISFIED) {
                    res.state = BindingState::PREPARATION_ERROR;
                    res.allows_write = false;
                    res.reason = "Synchronously migrated requirement does not satisfy target provider (" +
                                 std::string(capability_detail::StatusName(report.status)) + ")";
                    any_prep_error = true;
                    if (first_blocker_msg.empty()) first_blocker_msg = res.reason;
                } else {
                    res.state = BindingState::ACTIVE_ON_TARGET;
                    res.active_requirement = *spec.target_requirement;
                    res.active_provider = spec.target_provider;
                    res.reason = "Synchronously migrated to target world capability";
                }
                eval.bindings.push_back(std::move(res));
                continue;
            }

            CapabilityCompatibilityReport report;
            const auto err = CheckCapabilityCompatibility(snapshot, spec.source_requirement, spec.target_provider,
                                                          spec.target_mappings, context, report, diagnostic);
            if (err != kernel::DefinitionError::NONE) return err;
            res.compatibility_report = report;

            if (spec.disposition == UpgradeDisposition::UNSPECIFIED) {
                if (report.status == CompatibilityStatus::SATISFIED && spec.source_provider == spec.target_provider) {
                    res.state = BindingState::ACTIVE_ON_TARGET;
                    res.active_provider = spec.target_provider;
                    res.reason = "Unchanged binding remains compatible";
                } else {
                    res.state = BindingState::MISSING_DISPOSITION;
                    res.reason = "Missing author upgrade disposition for capability binding '" + spec.binding_id + "'";
                    any_missing_policy = true;
                    if (first_blocker_msg.empty()) first_blocker_msg = res.reason;
                }
                eval.bindings.push_back(std::move(res));
                continue;
            }

            if (spec.disposition == UpgradeDisposition::BLOCK_UPGRADE) {
                if (report.status == CompatibilityStatus::SATISFIED) {
                    res.state = BindingState::ACTIVE_ON_TARGET;
                    res.active_provider = spec.target_provider;
                    res.reason = "Target provider satisfies existing requirement";
                } else {
                    res.state = BindingState::BLOCKED_CONFLICT;
                    res.reason = "Upgrade blocked by author policy due to semantic conflict (" +
                                 std::string(capability_detail::StatusName(report.status)) + ")";
                    any_blocked = true;
                    if (first_blocker_msg.empty()) first_blocker_msg = res.reason;
                }
                eval.bindings.push_back(std::move(res));
                continue;
            }

            if (spec.disposition == UpgradeDisposition::DEFER_BINDING) {
                if (report.status == CompatibilityStatus::SATISFIED) {
                    res.state = BindingState::ACTIVE_ON_TARGET;
                    res.active_provider = spec.target_provider;
                    res.reason = "Target provider satisfies binding directly";
                } else {
                    res.state = BindingState::DEFERRED;
                    res.allows_write = false;
                    res.reason = "Capability binding deferred on target world pending compatible adaptation or requirement update";
                    for (const auto& [aspect, detail] : report.issues) {
                        res.recovery_conditions.push_back(aspect + ": " + detail);
                    }
                    if (res.recovery_conditions.empty()) {
                        res.recovery_conditions.push_back("Update requirement or provide verified mapping for target provider");
                    }
                    eval.has_deferred = true;
                }
                eval.bindings.push_back(std::move(res));
                continue;
            }

            return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::INVALID_VALUE, "upgrade/disposition",
                                                   "Unsupported upgrade disposition");
        }

        if (any_prep_error || any_blocked || any_missing_policy) {
            eval.target_adopted = false;
            eval.outcome = any_prep_error ? UpgradeOutcome::PREPARATION_FAILED
                         : (any_blocked ? UpgradeOutcome::BLOCKED : UpgradeOutcome::MISSING_POLICY);
            eval.diagnostic_message = first_blocker_msg;
            for (std::size_t idx = 0; idx < eval.bindings.size(); ++idx) {
                if (eval.bindings[idx].state == BindingState::ACTIVE_ON_TARGET) {
                    eval.bindings[idx].state = BindingState::ACTIVE_ON_SOURCE;
                    eval.bindings[idx].active_requirement = specs[idx].source_requirement;
                    eval.bindings[idx].active_provider = specs[idx].source_provider;
                    eval.bindings[idx].read_only = false;
                    eval.bindings[idx].allows_write = true;
                }
            }
        } else {
            eval.target_adopted = true;
            if (eval.has_deferred) {
                eval.outcome = UpgradeOutcome::ADOPTED_WITH_DEFERRED;
                eval.diagnostic_message = "Target world adopted with deferred incompatible capability binding(s)";
            } else if (eval.has_isolated) {
                eval.outcome = UpgradeOutcome::ADOPTED_WITH_ISOLATION;
                eval.diagnostic_message = "Target world adopted while preserving read-only isolated source view";
            } else {
                eval.outcome = UpgradeOutcome::ADOPTED_TARGET;
                eval.diagnostic_message = "Target world adopted cleanly across all consumer bindings";
            }
        }

        out = std::move(eval);
        return kernel::DefinitionError::NONE;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::ALLOCATION_FAILED, "upgrade",
                                               "World upgrade evaluation allocation failed");
    }
}

} // namespace worldloom::package
