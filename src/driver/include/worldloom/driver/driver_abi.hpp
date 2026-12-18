#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/sha256.hpp>
#include <array>
#include <bit>
#include <type_traits>
#include <variant>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

/**
 * @brief Schema-level field mutation operators emitted by drivers.
 */
enum class WorldPatchOp : u8 {
    SET     = 0x01,
    ADD     = 0x02,
    BIT_OR  = 0x03,
    BIT_AND = 0x04,
    MIN     = 0x05,
    MAX     = 0x06
};

/**
 * @brief Entity/Schema-driven field patch targeting PersistentIdentity + schema field_id.
 *
 * Replaces transient EntityHandle + raw byte offset AtomicComponentPatch with a
 * type-checked patch directly convertible into kernel::StateMutation.
 */
struct WorldFieldPatch {
    kernel::PersistentIdentity entity{};
    u32 field_id = 0;
    WorldPatchOp op = WorldPatchOp::SET;
    kernel::PropertyValue value{};
    u16 priority = 0;
    u64 domain_tag = 0;
    kernel::PersistentIdentity source_entity{};

    [[nodiscard]] bool operator==(const WorldFieldPatch&) const = default;

    [[nodiscard]] ErrorCode Validate() const noexcept {
        if (!entity.IsValid()) {
            return ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED;
        }
        if (field_id == 0) {
            return ErrorCode::ERR_PATCH_FIELD_RANGE_INVALID;
        }
        if (!value.IsPresent()) {
            return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
        }
        const auto kind = value.Kind();
        if (kind == kernel::PropertyValueKind::REAL) {
            const f64 v = std::get<f64>(value.StorageValue());
            if (!std::isfinite(v)) return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
        }
        switch (op) {
            case WorldPatchOp::SET:
                return ErrorCode::SUCCESS;
            case WorldPatchOp::ADD:
            case WorldPatchOp::MIN:
            case WorldPatchOp::MAX:
                return value.IsNumeric() ? ErrorCode::SUCCESS : ErrorCode::ERR_PATCH_INVALID_OPCODE;
            case WorldPatchOp::BIT_OR:
            case WorldPatchOp::BIT_AND:
                return (kind == kernel::PropertyValueKind::SIGNED_INTEGER ||
                        kind == kernel::PropertyValueKind::UNSIGNED_INTEGER)
                    ? ErrorCode::SUCCESS
                    : ErrorCode::ERR_PATCH_INVALID_OPCODE;
        }
        return ErrorCode::ERR_PATCH_INVALID_OPCODE;
    }

    [[nodiscard]] std::optional<kernel::StateMutation> ToStateMutation() const {
        if (Validate() != ErrorCode::SUCCESS) return std::nullopt;
        if (op != WorldPatchOp::SET && op != WorldPatchOp::ADD) return std::nullopt;
        kernel::StateMutation m{};
        m.entity = entity;
        m.field_id = field_id;
        m.operation = (op == WorldPatchOp::ADD) ? kernel::MutationOp::ADD : kernel::MutationOp::SET;
        m.value = value;
        return m;
    }
};

/**
 * @brief Heap-backed candidate patch batch for driver steps and WorldRuntime commits.
 */
class WorldPatchBatch {
public:
    void Clear() noexcept {
        patches_.clear();
        relation_effects_.clear();
    }

    void Reserve(usize patch_count, usize relation_count = 0) {
        patches_.reserve(patch_count);
        if (relation_count) relation_effects_.reserve(relation_count);
    }

    [[nodiscard]] bool Push(WorldFieldPatch patch) {
        if (patch.Validate() != ErrorCode::SUCCESS) return false;
        patches_.push_back(std::move(patch));
        return true;
    }

    [[nodiscard]] bool PushSet(
        kernel::PersistentIdentity entity,
        u32 field_id,
        kernel::PropertyValue value,
        u16 priority = 0,
        u64 domain_tag = 0
    ) {
        return Push(WorldFieldPatch{entity, field_id, WorldPatchOp::SET, std::move(value), priority, domain_tag});
    }

    [[nodiscard]] bool PushAdd(
        kernel::PersistentIdentity entity,
        u32 field_id,
        kernel::PropertyValue value,
        u16 priority = 0,
        u64 domain_tag = 0
    ) {
        return Push(WorldFieldPatch{entity, field_id, WorldPatchOp::ADD, std::move(value), priority, domain_tag});
    }

    void PushRelationEffect(kernel::RelationEffect effect) {
        relation_effects_.push_back(std::move(effect));
    }

    [[nodiscard]] std::span<const WorldFieldPatch> Patches() const noexcept { return patches_; }
    [[nodiscard]] std::span<WorldFieldPatch> PatchesMut() noexcept { return patches_; }
    [[nodiscard]] std::vector<WorldFieldPatch>& PatchVectorMut() noexcept { return patches_; }

    [[nodiscard]] std::span<const kernel::RelationEffect> RelationEffects() const noexcept {
        return relation_effects_;
    }
    [[nodiscard]] std::vector<kernel::RelationEffect>& RelationEffectsMut() noexcept {
        return relation_effects_;
    }

    [[nodiscard]] usize Size() const noexcept { return patches_.size(); }
    [[nodiscard]] bool Empty() const noexcept { return patches_.empty() && relation_effects_.empty(); }

    void Swap(WorldPatchBatch& other) noexcept {
        patches_.swap(other.patches_);
        relation_effects_.swap(other.relation_effects_);
    }

    /**
     * @brief Materializes SET/ADD field patches + relation effects into a WorldRuntime::ActionEvaluation.
     */
    [[nodiscard]] ErrorCode ToActionEvaluation(
        kernel::ActionEvaluation& out_eval,
        kernel::ActionState state = kernel::ActionState::COMPLETED,
        const kernel::WorldSnapshot* snapshot = nullptr
    ) const {
        struct FoldedField {
            bool has_set = false;
            kernel::PropertyValue set_value{};
            std::vector<kernel::PropertyValue> pending_adds;
        };
        std::map<std::pair<kernel::PersistentIdentity, u32>, FoldedField> per_field;

        for (const auto& p : patches_) {
            const auto err = p.Validate();
            if (err != ErrorCode::SUCCESS) return err;
            auto& f = per_field[{p.entity, p.field_id}];
            if (p.op == WorldPatchOp::SET) {
                f.has_set = true;
                f.set_value = p.value;
                f.pending_adds.clear();
                continue;
            }
            if (!f.has_set && snapshot != nullptr) {
                if (const auto base = snapshot->ReadField(p.entity, p.field_id)) {
                    f.has_set = true;
                    f.set_value = *base;
                }
            }
            if (f.has_set) {
                auto resolved = FoldWithBaseline(f.set_value, p);
                if (!resolved.has_value()) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
                f.set_value = *resolved;
            } else if (p.op == WorldPatchOp::ADD) {
                f.pending_adds.push_back(p.value);
            } else {
                return snapshot == nullptr
                    ? ErrorCode::ERR_PATCH_INVALID_OPCODE
                    : ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED;
            }
        }

        kernel::ActionEvaluation eval;
        eval.state = state;
        eval.mutations.reserve(per_field.size());
        for (const auto& [key, f] : per_field) {
            if (f.has_set) {
                eval.mutations.push_back(kernel::StateMutation{
                    key.first, key.second, kernel::MutationOp::SET, f.set_value});
            } else {
                for (const auto& v : f.pending_adds) {
                    eval.mutations.push_back(kernel::StateMutation{
                        key.first, key.second, kernel::MutationOp::ADD, v});
                }
            }
        }
        eval.relation_effects = relation_effects_;
        out_eval = std::move(eval);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] std::string ContentId() const {
        Sha256 digest;
        const auto integer=[&](u64 number) {
            std::array<u8,8> frame{};
            for (std::size_t i=0;i<frame.size();++i) {
                frame[i]=static_cast<u8>(number);
                number>>=8;
            }
            digest.Update(frame);
        };
        const auto property=[&](const kernel::PropertyValue& value) {
            integer(static_cast<u64>(value.Kind()));
            std::visit([&](const auto& part) {
                using T=std::decay_t<decltype(part)>;
                if constexpr (std::is_same_v<T,std::string>) {integer(part.size());digest.Update(part);}
                else if constexpr (std::is_same_v<T,f64>) integer(std::bit_cast<u64>(part));
                else if constexpr (std::is_integral_v<T>) integer(static_cast<u64>(part));
            },value.StorageValue());
        };
        digest.Update("worldloom.driver.patch_batch/2");
        integer(patches_.size());
        for (const auto& part:patches_) {
            integer(part.entity.value);
            integer(part.field_id);
            integer(static_cast<u64>(part.op));
            property(part.value);
            integer(part.priority);
            integer(part.domain_tag);
            integer(part.source_entity.value);
        }
        integer(relation_effects_.size());
        for (const auto& effect:relation_effects_) {
            integer(static_cast<u64>(effect.kind));
            integer(effect.identity.value);
            const auto& fact=effect.spec;
            integer(fact.type.type_id);
            integer(fact.type.version);
            integer(fact.endpoints.size());
            for (const auto& endpoint:fact.endpoints) {
                integer(endpoint.role_id);
                integer(endpoint.entity.value);
            }
            integer(fact.attributes.size());
            for (const auto& [id,value]:fact.attributes) {integer(id);property(value);}
            integer(static_cast<u64>(fact.begin));
            integer(fact.planned_end?1u:0u);
            if (fact.planned_end) integer(static_cast<u64>(*fact.planned_end));
        }
        return Sha256::ToPrefixedHex(digest.Finalize());
    }

    [[nodiscard]] static kernel::RuleImplementationSource RuleSource() {
        static const auto source=[] {
            const auto digest=Sha256::Hash("worldloom.driver.patch_batch/2");
            u64 key{};
            for (std::size_t i=0;i<8;++i) key=(key<<8u)|digest.bytes[i];
            return kernel::RuleImplementationSource{"worldloom.driver.patch_batch",2,key};
        }();
        return source;
    }

    [[nodiscard]] kernel::ActionReceipt ApplyToRuntime(
        kernel::WorldRuntime& runtime,
        kernel::RuleId rule_id,
        kernel::PersistentIdentity actor,
        u64 request_id = 0,
        std::optional<kernel::WorldTime> at_time = std::nullopt
    ) const {
        kernel::ActionEvaluation eval;
        const auto snap = runtime.Snapshot();
        const auto code = ToActionEvaluation(eval, kernel::ActionState::COMPLETED, &snap);
        if (code != ErrorCode::SUCCESS) {
            kernel::ActionReceipt fail{};
            fail.error_code = code;
            return fail;
        }
        const auto source=RuleSource();
        const auto reg=runtime.RegisterDriverRule(rule_id,source);
        if (reg != ErrorCode::SUCCESS) {
            kernel::ActionReceipt fail{};
            fail.error_code = reg;
            return fail;
        }
        kernel::ActionRequest req{};
        req.address = runtime.GetAddress();
        req.actor = actor;
        req.target = actor;
        req.rule_id = rule_id;
        req.request_id = request_id;
        req.at_time = at_time;
        req.parameters=ContentId();
        return runtime.SubmitDriverAction(req,{snap.revision,source,std::move(eval)});
    }

private:
    [[nodiscard]] static std::optional<kernel::PropertyValue> FoldWithBaseline(
        const kernel::PropertyValue& cur,
        const WorldFieldPatch& p
    ) noexcept {
        const auto ck = cur.Kind();
        const auto pk = p.value.Kind();
        if (ck != pk) return std::nullopt;
        if (p.op == WorldPatchOp::ADD) {
            if (ck == kernel::PropertyValueKind::REAL) {
                const f64 a = std::get<f64>(cur.StorageValue());
                const f64 b = std::get<f64>(p.value.StorageValue());
                const f64 s = a + b;
                return std::isfinite(s) ? std::optional<kernel::PropertyValue>(kernel::PropertyValue(s)) : std::nullopt;
            }
            if (ck == kernel::PropertyValueKind::SIGNED_INTEGER) {
                const i64 a = std::get<i64>(cur.StorageValue());
                const i64 b = std::get<i64>(p.value.StorageValue());
                if ((b > 0 && a > (std::numeric_limits<i64>::max)() - b) ||
                    (b < 0 && a < (std::numeric_limits<i64>::min)() - b)) return std::nullopt;
                return kernel::PropertyValue(static_cast<i64>(a + b));
            }
            if (ck == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
                const u64 a = std::get<u64>(cur.StorageValue());
                const u64 b = std::get<u64>(p.value.StorageValue());
                if (a > (std::numeric_limits<u64>::max)() - b) return std::nullopt;
                return kernel::PropertyValue(static_cast<u64>(a + b));
            }
            return std::nullopt;
        }
        if (p.op == WorldPatchOp::BIT_OR || p.op == WorldPatchOp::BIT_AND) {
            if (ck == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
                const u64 a = std::get<u64>(cur.StorageValue());
                const u64 b = std::get<u64>(p.value.StorageValue());
                return kernel::PropertyValue(p.op == WorldPatchOp::BIT_OR ? (a | b) : (a & b));
            }
            if (ck == kernel::PropertyValueKind::SIGNED_INTEGER) {
                const i64 a = std::get<i64>(cur.StorageValue());
                const i64 b = std::get<i64>(p.value.StorageValue());
                return kernel::PropertyValue(p.op == WorldPatchOp::BIT_OR ? (a | b) : (a & b));
            }
            return std::nullopt;
        }
        if (p.op == WorldPatchOp::MIN || p.op == WorldPatchOp::MAX) {
            if (ck == kernel::PropertyValueKind::REAL) {
                const f64 a = std::get<f64>(cur.StorageValue());
                const f64 b = std::get<f64>(p.value.StorageValue());
                if (!std::isfinite(a) || !std::isfinite(b)) return std::nullopt;
                return kernel::PropertyValue(p.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
            }
            if (ck == kernel::PropertyValueKind::SIGNED_INTEGER) {
                const i64 a = std::get<i64>(cur.StorageValue());
                const i64 b = std::get<i64>(p.value.StorageValue());
                return kernel::PropertyValue(p.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
            }
            if (ck == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
                const u64 a = std::get<u64>(cur.StorageValue());
                const u64 b = std::get<u64>(p.value.StorageValue());
                return kernel::PropertyValue(p.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
            }
        }
        return std::nullopt;
    }

    std::vector<WorldFieldPatch> patches_;
    std::vector<kernel::RelationEffect> relation_effects_;
};

/**
 * @brief Execution context passed to schema-driven world drivers with typed extension slots.
 */
struct WorldDriverContext {
    const kernel::WorldSnapshot* snapshot = nullptr;
    const kernel::DefinitionCatalog* catalog = nullptr;
    kernel::WorldAddress address{};
    kernel::Revision revision = 0;
    kernel::WorldTime world_time = 0;
    f64 delta_time = 0.0;
    u64 execution_tick = 0;
    std::map<std::string, const void*, std::less<>> extensions;
    std::map<std::string, void*, std::less<>> mutable_extensions;

    void BindFromSnapshot(const kernel::WorldSnapshot& snap, f64 dt, u64 tick = 0) noexcept {
        snapshot = &snap;
        address = snap.address;
        revision = snap.revision;
        world_time = snap.time;
        delta_time = dt;
        execution_tick = tick;
    }

    void SetExtension(std::string key, const void* ptr) {
        extensions.insert_or_assign(std::move(key), ptr);
    }

    void SetMutableExtension(std::string key, void* ptr) {
        mutable_extensions.insert_or_assign(std::move(key), ptr);
    }

    template <typename T>
    [[nodiscard]] const T* GetExtension(std::string_view key) const noexcept {
        const auto it = extensions.find(key);
        if (it == extensions.end()) return nullptr;
        return static_cast<const T*>(it->second);
    }

    template <typename T>
    [[nodiscard]] T* GetMutableExtension(std::string_view key) const noexcept {
        const auto it = mutable_extensions.find(key);
        if (it == mutable_extensions.end()) return nullptr;
        return static_cast<T*>(it->second);
    }
};

struct WorldDriverInitParams {
    std::string capability_key;
    u32 priority = 0;
    std::map<std::string, kernel::PropertyValue> config;
};

/**
 * @brief Unified schema & PersistentIdentity world driver module interface.
 */
class IWorldDriver {
public:
    virtual ~IWorldDriver() = default;
    [[nodiscard]] virtual ErrorCode Initialize(const WorldDriverInitParams& params) noexcept = 0;
    [[nodiscard]] virtual ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept = 0;
    [[nodiscard]] virtual ErrorCode Shutdown() noexcept = 0;
    [[nodiscard]] virtual std::string_view GetCapabilityKey() const noexcept = 0;
    [[nodiscard]] virtual u32 GetPriority() const noexcept = 0;
    [[nodiscard]] virtual std::string_view GetDriverName() const noexcept = 0;
};

/**
 * @brief Thread-safe hot-swappable lease host for an active IWorldDriver.
 *
 * In-flight calls acquire a shared_ptr lease; old drivers stay alive until their last
 * in-flight lease completes, then Shutdown() runs automatically on destruction.
 */
class WorldDriverHost {
public:
    WorldDriverHost() noexcept = default;
    ~WorldDriverHost() noexcept { Shutdown(); }
    WorldDriverHost(const WorldDriverHost&) = delete;
    WorldDriverHost& operator=(const WorldDriverHost&) = delete;

    [[nodiscard]] bool RegisterOrHotSwap(
        std::unique_ptr<IWorldDriver> new_driver,
        const WorldDriverInitParams& init_params
    ) noexcept {
        if (!new_driver) return false;
        if (new_driver->Initialize(init_params) != ErrorCode::SUCCESS) {
            static_cast<void>(new_driver->Shutdown());
            return false;
        }
        try {
            std::shared_ptr<IWorldDriver> ready(new_driver.release(), [](IWorldDriver* driver) noexcept {
                if (driver) {
                    static_cast<void>(driver->Shutdown());
                    delete driver;
                }
            });
            active_driver_.exchange(std::move(ready), std::memory_order_acq_rel);
            return true;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] ErrorCode ExecuteStep(
        const WorldDriverContext& ctx,
        WorldPatchBatch& out_batch
    ) noexcept {
        const auto lease = AcquireActiveDriver();
        if (!lease) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        return lease->Step(ctx, out_batch);
    }

    [[nodiscard]] std::shared_ptr<IWorldDriver> AcquireActiveDriver() const noexcept {
        return active_driver_.load(std::memory_order_acquire);
    }

    [[nodiscard]] IWorldDriver* GetActiveDriver() const noexcept {
        return AcquireActiveDriver().get();
    }

    void Shutdown() noexcept {
        active_driver_.store(nullptr, std::memory_order_release);
    }

private:
    std::atomic<std::shared_ptr<IWorldDriver>> active_driver_{nullptr};
};

} // namespace worldloom::driver
