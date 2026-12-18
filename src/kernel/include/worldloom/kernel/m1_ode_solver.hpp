#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace worldloom::kernel {

/**
 * @brief Numeric clamp specification for a single ODE state variable.
 */
struct OdeVariableBound {
    bool clamp_min = false;
    f64 min_value = 0.0;
    bool clamp_max = false;
    f64 max_value = 0.0;

    [[nodiscard]] f64 Apply(f64 v) const noexcept {
        if (clamp_min && v < min_value) v = min_value;
        if (clamp_max && v > max_value) v = max_value;
        return v;
    }
};

/**
 * @brief Arbitrary-dimension continuous ODE derivative evaluator dy/dt = F(t, y, env).
 */
using OdeDerivativeFn = std::function<void(
    f64 t,
    std::span<const f64> y,
    std::span<const f64> env,
    std::span<f64> dy_dt
)>;

/**
 * @brief Generic deterministic 4th-order Runge-Kutta (RK4) ODE solver over dynamic N-D vectors.
 *
 * Replaces the fixed 8D hardcoded ecology ODE solver while preserving strict
 * O(dt^5) local truncation error, non-finite rejection, and output preservation on failure.
 */
class GenericRK4Solver {
public:
    [[nodiscard]] static bool StepRK4(
        f64 t,
        std::span<const f64> y,
        std::span<const f64> env,
        f64 dt,
        const OdeDerivativeFn& deriv,
        std::vector<f64>& out_y,
        std::span<const OdeVariableBound> bounds = {}
    ) noexcept {
        if (!deriv || y.empty() || !std::isfinite(t) || !std::isfinite(dt) || dt < 0.0) {
            return false;
        }
        if (!bounds.empty() && bounds.size() != y.size()) return false;
        for (const f64 v : y) if (!std::isfinite(v)) return false;
        for (const f64 e : env) if (!std::isfinite(e)) return false;
        if (dt == 0.0) {
            try {
                out_y.assign(y.begin(), y.end());
                return true;
            } catch (...) {
                return false;
            }
        }

        const usize n = y.size();
        try {
            std::vector<f64> k1(n, 0.0), k2(n, 0.0), k3(n, 0.0), k4(n, 0.0), tmp(n, 0.0), candidate(n, 0.0);

            deriv(t, y, env, k1);
            for (usize i = 0; i < n; ++i) {
                if (!std::isfinite(k1[i])) return false;
                tmp[i] = y[i] + 0.5 * dt * k1[i];
            }

            deriv(t + 0.5 * dt, tmp, env, k2);
            for (usize i = 0; i < n; ++i) {
                if (!std::isfinite(k2[i])) return false;
                tmp[i] = y[i] + 0.5 * dt * k2[i];
            }

            deriv(t + 0.5 * dt, tmp, env, k3);
            for (usize i = 0; i < n; ++i) {
                if (!std::isfinite(k3[i])) return false;
                tmp[i] = y[i] + dt * k3[i];
            }

            deriv(t + dt, tmp, env, k4);
            for (usize i = 0; i < n; ++i) {
                if (!std::isfinite(k4[i])) return false;
                f64 next = y[i] + (dt / 6.0) * (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]);
                if (!std::isfinite(next)) return false;
                if (!bounds.empty()) next = bounds[i].Apply(next);
                candidate[i] = next;
            }

            out_y.swap(candidate);
            return true;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] static bool Integrate(
        f64 t0,
        f64 t1,
        f64 max_substep_dt,
        std::span<const f64> y0,
        std::span<const f64> env,
        const OdeDerivativeFn& deriv,
        std::vector<f64>& out_y,
        std::span<const OdeVariableBound> bounds = {}
    ) noexcept {
        if (!std::isfinite(t0) || !std::isfinite(t1) || !std::isfinite(max_substep_dt) ||
            max_substep_dt <= 0.0 || t1 < t0) {
            return false;
        }
        try {
            std::vector<f64> current(y0.begin(), y0.end());
            std::vector<f64> next;
            f64 t = t0;
            while (t < t1) {
                const f64 remaining = t1 - t;
                const f64 dt = std::min(max_substep_dt, remaining);
                if (!StepRK4(t, current, env, dt, deriv, next, bounds)) return false;
                current.swap(next);
                t += dt;
            }
            out_y.swap(current);
            return true;
        } catch (...) {
            return false;
        }
    }
};

/**
 * @brief Binds WorldSnapshot entity fields into a GenericRK4Solver state/env vector
 *        and produces StateMutations for WorldRuntime::SubmitAction.
 */
struct OdeStateFieldBinding {
    PersistentIdentity entity{};
    u32 field_id = 0;
    OdeVariableBound bound{};
};

struct OdeEnvFieldBinding {
    PersistentIdentity entity{};
    u32 field_id = 0;
    f64 fallback_value = 0.0;
};

class WorldOdeBinding {
public:
    void Clear() noexcept {
        state_bindings_.clear();
        env_bindings_.clear();
    }

    void AddStateField(PersistentIdentity entity, u32 field_id, OdeVariableBound bound = {}) {
        state_bindings_.push_back({entity, field_id, bound});
    }

    void AddEnvField(PersistentIdentity entity, u32 field_id, f64 fallback_value = 0.0) {
        env_bindings_.push_back({entity, field_id, fallback_value});
    }

    [[nodiscard]] bool StepSnapshot(
        const WorldSnapshot& snap,
        f64 dt,
        const OdeDerivativeFn& deriv,
        std::vector<StateMutation>& out_mutations,
        f64 max_substep_dt = 0.0
    ) const noexcept {
        if (state_bindings_.empty() || !std::isfinite(dt) || dt < 0.0) return false;
        try {
            std::vector<f64> y0;
            std::vector<OdeVariableBound> bounds;
            y0.reserve(state_bindings_.size());
            bounds.reserve(state_bindings_.size());
            for (const auto& b : state_bindings_) {
                const auto val = ReadNumericField(snap, b.entity, b.field_id);
                if (!val.has_value()) return false;
                y0.push_back(*val);
                bounds.push_back(b.bound);
            }

            std::vector<f64> env;
            env.reserve(env_bindings_.size());
            for (const auto& e : env_bindings_) {
                const auto val = ReadNumericField(snap, e.entity, e.field_id);
                env.push_back(val.value_or(e.fallback_value));
            }

            std::vector<f64> y1;
            const f64 t0 = static_cast<f64>(snap.time);
            const bool ok = (max_substep_dt > 0.0 && dt > max_substep_dt)
                ? GenericRK4Solver::Integrate(t0, t0 + dt, max_substep_dt, y0, env, deriv, y1, bounds)
                : GenericRK4Solver::StepRK4(t0, y0, env, dt, deriv, y1, bounds);
            if (!ok || y1.size() != state_bindings_.size()) return false;

            std::vector<StateMutation> candidate;
            candidate.reserve(state_bindings_.size());
            for (usize i = 0; i < state_bindings_.size(); ++i) {
                candidate.push_back(StateMutation{
                    state_bindings_[i].entity,
                    state_bindings_[i].field_id,
                    MutationOp::SET,
                    PropertyValue(y1[i])
                });
            }
            out_mutations.swap(candidate);
            return true;
        } catch (...) {
            return false;
        }
    }

private:
    [[nodiscard]] static std::optional<f64> ReadNumericField(
        const WorldSnapshot& snap,
        PersistentIdentity entity,
        u32 field_id
    ) noexcept {
        const auto val = snap.ReadField(entity, field_id);
        if (!val.has_value()) return std::nullopt;
        if (const auto* r = std::get_if<f64>(&val->StorageValue())) {
            return std::isfinite(*r) ? std::optional<f64>(*r) : std::nullopt;
        }
        if (const auto* s = std::get_if<i64>(&val->StorageValue())) return static_cast<f64>(*s);
        if (const auto* u = std::get_if<u64>(&val->StorageValue())) return static_cast<f64>(*u);
        return std::nullopt;
    }

    std::vector<OdeStateFieldBinding> state_bindings_;
    std::vector<OdeEnvFieldBinding> env_bindings_;
};

/**
 * @brief Example coupled predator-prey-vegetation preset implemented on top of GenericRK4Solver.
 */
struct EcologyOdePreset {
    static void Evaluate(
        f64 /*t*/,
        std::span<const f64> y,
        std::span<const f64> env,
        std::span<f64> dy_dt
    ) noexcept {
        if (y.size() < 4 || dy_dt.size() < 4) return;
        const f64 temp = env.size() > 0 ? env[0] : 20.0;
        const f64 rain = env.size() > 1 ? env[1] : 1.0;
        const f64 sun = env.size() > 2 ? env[2] : 1.0;
        const f64 veg = y[0], prey = y[1], pred = y[2], water = y[3];
        const f64 cap = std::max(10.0, veg * 5.0 + water * 2.0);
        dy_dt[0] = 0.05 * veg * (water / (100.0 + water)) * sun - 0.02 * prey;
        dy_dt[1] = 0.08 * prey * (1.0 - prey / cap) - 0.005 * prey * pred;
        dy_dt[2] = -0.04 * pred + 0.002 * prey * pred;
        dy_dt[3] = rain * 10.0 - 0.002 * std::max(0.0, temp) * water - 0.005 * veg;
    }
};

} // namespace worldloom::kernel
