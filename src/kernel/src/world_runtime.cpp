#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>

namespace worldloom::kernel {

namespace {

// Publish a commit's final rows together. Readers may still hold the old
// partition, so only untouched groups and pages can be shared with it.
WorldPartitionChunk UpsertPartitionBatch(const WorldPartitionChunk& previous,
        PartitionId pid, Revision revision, std::vector<const EntityState*>& rows) {
    if (rows.empty()) return previous;
    if (rows.size() == 1) return detail::PartitionUpsertEntity(previous, pid, revision, *rows.front());
    const auto by_id = [](const EntityState* a, const EntityState* b) { return a->identity < b->identity; };
    if (!std::is_sorted(rows.begin(), rows.end(), by_id)) std::stable_sort(rows.begin(), rows.end(), by_id);

    auto next = previous ? std::make_shared<WorldPartitionBucket>(*previous)
                         : std::make_shared<WorldPartitionBucket>();
    next->partition_id = pid;
    next->revision = revision;
    next->version += rows.size();
    for (auto it = rows.begin(); it != rows.end();) {
        const auto group_index = (*it)->identity.value >> (kPartitionPageShift + kPartitionGroupShift);
        auto& group_slot = next->groups[group_index];
        auto group = group_slot ? std::make_shared<WorldPartitionPageGroup>(*group_slot)
                                : std::make_shared<WorldPartitionPageGroup>();
        while (it != rows.end()) {
            const auto page_index = (*it)->identity.value >> kPartitionPageShift;
            if ((page_index >> kPartitionGroupShift) != group_index) break;
            auto& page_slot = group->pages[page_index];
            auto page = std::make_shared<WorldPartitionPage>();
            do {
                const auto& row = **it;
                page->entities.insert_or_assign(page->entities.end(), row.identity, row);
                ++it;
            } while (it != rows.end() && ((*it)->identity.value >> kPartitionPageShift) == page_index);
            if (page_slot) {
                for (const auto& [id, old] : page_slot->entities) page->entities.try_emplace(id, old);
                next->entity_count -= page_slot->entities.size();
            }
            next->entity_count += page->entities.size();
            page_slot = std::move(page);
        }
        group_slot = std::move(group);
    }
    return next;
}

} // namespace

WorldRuntime::WorldRuntime(
        WorldAddress address,
        TimeDomainId time_domain,
        WorldTime initial_time,
        DefinitionVersion definition_version,
        TimeDomainVersion time_domain_version): address_(address),
          time_domain_(time_domain),
          definition_version_(definition_version == 0 ? 1 : definition_version),
          time_domain_version_(time_domain_version == 0 ? 1 : time_domain_version),
          authority_(std::make_shared<const detail::WorldRuntimeAuthorityTag>()),
          current_time_(initial_time),
          events_(0),
          dynamic_slots_(0),
          free_dynamic_slots_(0) {}

WorldRuntime::WorldRuntime(WorldAddress address, TimeDomainId time_domain, WorldTime initial_time,
        DefinitionVersion definition_version, TimeDomainVersion time_domain_version,
        const RelationOptions& options): WorldRuntime(address, time_domain, initial_time, definition_version, time_domain_version) {
    if (!address.IsValid() || time_domain == 0 || definition_version == 0 || time_domain_version == 0 ||
        RelationModel::ValidateOptions(options) != ErrorCode::SUCCESS) {
        throw std::invalid_argument("关系运行时地址、版本、时域或声明配置无效");
    }
    RelationState state;
    state.options = options;
    RelationSection section(state);
    BranchOriginState branch_state;
    branch_state.root_address = address;
    BranchOriginSection branch_section(branch_state);
    auto authority = std::make_shared<const detail::WorldRuntimeAuthorityTag>();
    relations_.Swap(section);
    branch_.Swap(branch_section);
    authority_.swap(authority);
    profile_ = WorldRuntimeProfile::RELATIONS;
}

std::optional<WorldRuntimeCatalogLimits> WorldRuntime::GetCatalogLimits() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!catalog_.enabled) return std::nullopt;
    return WorldRuntimeCatalogLimits{catalog_.max_entries, catalog_.max_callbacks, catalog_.max_source_bytes};
}

bool WorldRuntime::IsScalarSnapshotRepresentation(const WorldSnapshot& snapshot) noexcept {
    if (snapshot.profile != WorldRuntimeProfile::SCALAR || snapshot.relations.IsPresent() || snapshot.branch.IsPresent()) return false;
    for (const auto& [identity, entity] : snapshot.entities) {
        (void)identity;
        if (!entity.born.IsAbsent()) return false;
    }
    return true;
}

bool WorldRuntime::IsScalarCheckpointRepresentation(const WorldCheckpoint& checkpoint) noexcept {
    if (checkpoint.schema_version != kWorldCheckpointSchemaVersion ||
        checkpoint.profile != WorldRuntimeProfile::SCALAR || checkpoint.relations.IsPresent() || checkpoint.branch.IsPresent()) return false;
    for (const auto& [identity, entity] : checkpoint.entities) {
        (void)identity;
        if (!entity.born.IsAbsent()) return false;
    }
    const auto absent = [](const auto& value) noexcept {
        return value.rule_source.IsAbsent() && value.relation_effect_count == 0 &&
            value.relation_changes.empty() && value.relation_contributions.empty() && value.origin.IsAbsent();
    };
    for (const auto& [id, action] : checkpoint.actions) {
        (void)id;
        if (!absent(action)) return false;
        for (const auto& phase : action.phases) if (!absent(phase)) return false;
    }
    for (const auto& [id, active] : checkpoint.active_actions) {
        (void)id; if (!active.rule_source.IsAbsent() || !active.start_origin.IsAbsent()) return false;
    }
    for (const auto& [id, cached] : checkpoint.receipts) {
        (void)id; if (!absent(cached.receipt)) return false;
    }
    for (const auto& event : checkpoint.events)
        if (event.relation_effect_count != 0 || !event.origin.IsAbsent() || event.entity_identity.IsValid()) return false;
    return true;
}

ErrorCode WorldRuntime::CaptureProfileMigrationBoundary(
        WorldMigrationCapture* output,
        std::string* error_message) const {
    if (!address_.IsValid()) {
        if (error_message != nullptr) *error_message = "迁移来源运行时地址无效";
        return ErrorCode::ERR_WORLD_INVALID_ID;
    }
    if (output == nullptr) {
        if (error_message != nullptr) *error_message = "迁移来源捕获输出为空";
        return ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    }
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        if (profile_ != WorldRuntimeProfile::SCALAR &&
            (profile_ != WorldRuntimeProfile::RELATIONS || !relations_.IsPresent())) {
            if (error_message != nullptr) *error_message = "运行时配置不支持迁移边界捕获";
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        if (!authority_) {
            if (error_message != nullptr) *error_message = "运行时来源授权无效";
            return ErrorCode::ERR_WORLD_INVALID_ID;
        }
        auto payload = std::make_unique<WorldMigrationCapture::Payload>(
            ExportCheckpointLocked(), rules_, catalog_, dispatch_, authority_, binding_generation_);
        WorldMigrationCapture captured;
        captured.payload_.swap(payload);
        output->Swap(captured);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "迁移边界捕获失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    }
}

ErrorCode WorldRuntime::RegisterRule(RuleId rule_id, const RuleEvaluator& evaluator,
        const RuleImplementationSource& source) {
    RuleDefinition definition{.evaluator = evaluator};
    definition.source = source;
    return RegisterRuleSet(rule_id, definition);
}

ErrorCode WorldRuntime::RegisterRuleSet(
        RuleId rule_id,
        const RuleDefinition& definition
    ) {
    if (!address_.IsValid()) return ErrorCode::ERR_WORLD_INVALID_ID;
    if (rule_id == 0 || !definition.evaluator ||
        (profile_ == WorldRuntimeProfile::RELATIONS && !definition.source.IsValid()) ||
        definition.budget.max_reaction_rounds == 0 ||
        definition.budget.max_derived_events == 0) {
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    for (const RuleEvaluator& evaluator : definition.companions) {
        if (!evaluator) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    for (const RuleEvaluator& evaluator : definition.reactions) {
        if (!evaluator) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    for (const auto& check : definition.preconditions) if (!check) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    for (const auto& check : definition.postconditions) if (!check) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    detail::WorldRuleBindings candidate;
    detail::WorldRuleCatalog catalog;
    u64 base_binding_generation = 0;
    Revision base_revision = 0;
    WorldTime base_time = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (definition.driver_input) {
            const auto current=rules_.find(rule_id);
            if (current!=rules_.end())
                return current->second->driver_input && current->second->source==definition.source?
                    ErrorCode::SUCCESS:ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        }
        if (binding_generation_ == std::numeric_limits<u64>::max()) {
            return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        }
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled && (FindCatalogEntry(catalog_, rule_id, definition.source) != nullptr ||
            HasPublishedRuleConflict(catalog_, rule_id, definition.source)))
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (catalog_.enabled && !ValidRuleDefinition(definition, profile_ == WorldRuntimeProfile::SCALAR))
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (catalog_.enabled && !CatalogCanAdd(catalog_, definition))
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        candidate = rules_;
        catalog = catalog_;
        base_binding_generation = binding_generation_;
        base_revision = current_revision_;
        base_time = current_time_;
    }
    // 宿主复制构造可正式恢复或发布；候选复制及退休定义的最后引用均留在锁外。
    auto entry = std::make_shared<const RuleDefinition>(definition);
    candidate.erase(rule_id);
    candidate.emplace(rule_id, entry);
    if (catalog.enabled) catalog.entries.emplace(detail::WorldRuleCatalogKey{rule_id, entry->source}, entry);
    if (catalog.enabled && !CatalogWithinCapacity(catalog))
        return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (binding_generation_ != base_binding_generation || current_revision_ != base_revision ||
            current_time_ != base_time) return ErrorCode::ERR_WORLD_STALE_REVISION;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        rules_.swap(candidate);
        catalog_.Swap(catalog);
        const bool was_synced = (partition_sync_generation_ == binding_generation_);
        ++binding_generation_;
        if (was_synced) partition_sync_generation_ = binding_generation_;
        ++mutation_seq_;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::AddRuleCompanion(
        RuleId rule_id,
        RuleEvaluator evaluator
    ) {
    if (!evaluator) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    detail::WorldRuleEntry retained;
    u64 base_binding_generation = 0;
    Revision base_revision = 0;
    WorldTime base_time = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = rules_.find(rule_id);
        if (it == rules_.end()) return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (binding_generation_ == std::numeric_limits<u64>::max()) {
            return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        }
        retained = it->second;
        base_binding_generation = binding_generation_;
        base_revision = current_revision_;
        base_time = current_time_;
    }
    auto candidate = std::make_shared<RuleDefinition>(*retained);
    candidate->companions.push_back(evaluator);
    candidate->composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    detail::WorldRuleEntry replacement = candidate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (binding_generation_ != base_binding_generation || current_revision_ != base_revision ||
            current_time_ != base_time) return ErrorCode::ERR_WORLD_STALE_REVISION;
        const auto it = rules_.find(rule_id);
        if (it == rules_.end() || it->second != retained) return ErrorCode::ERR_WORLD_STALE_REVISION;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        it->second.swap(replacement);
        const bool was_synced = (partition_sync_generation_ == binding_generation_);
        ++binding_generation_;
        if (was_synced) partition_sync_generation_ = binding_generation_;
        ++mutation_seq_;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::AddRuleReaction(
        RuleId rule_id,
        RuleEvaluator evaluator
    ) {
    if (!evaluator) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    detail::WorldRuleEntry retained;
    u64 base_binding_generation = 0;
    Revision base_revision = 0;
    WorldTime base_time = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = rules_.find(rule_id);
        if (it == rules_.end()) return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (binding_generation_ == std::numeric_limits<u64>::max()) {
            return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        }
        retained = it->second;
        base_binding_generation = binding_generation_;
        base_revision = current_revision_;
        base_time = current_time_;
    }
    auto candidate = std::make_shared<RuleDefinition>(*retained);
    candidate->reactions.push_back(evaluator);
    detail::WorldRuleEntry replacement = candidate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (binding_generation_ != base_binding_generation || current_revision_ != base_revision ||
            current_time_ != base_time) return ErrorCode::ERR_WORLD_STALE_REVISION;
        const auto it = rules_.find(rule_id);
        if (it == rules_.end() || it->second != retained) return ErrorCode::ERR_WORLD_STALE_REVISION;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        it->second.swap(replacement);
        const bool was_synced = (partition_sync_generation_ == binding_generation_);
        ++binding_generation_;
        if (was_synced) partition_sync_generation_ = binding_generation_;
        ++mutation_seq_;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::AddRuleChecks(RuleId rule_id,
        const RulePrecondition& precondition, const RulePostcondition& postcondition,
        bool postcondition_needs_full_history) {
    return AddRuleChecksImpl(rule_id, precondition, postcondition, postcondition_needs_full_history, false);
}

ErrorCode WorldRuntime::AddRuleChecksForDelta(RuleId rule_id,
        const RulePrecondition& precondition, const RulePostcondition& postcondition) {
    return AddRuleChecksImpl(rule_id, precondition, postcondition, false, true);
}

ErrorCode WorldRuntime::AddRuleChecksImpl(RuleId rule_id,
        const RulePrecondition& precondition, const RulePostcondition& postcondition,
        bool postcondition_needs_full_history, bool accepts_delta) {
    if (!precondition && !postcondition) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    detail::WorldRuleEntry retained;
    u64 generation = 0;
    Revision revision = 0;
    WorldTime time = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = rules_.find(rule_id);
        if (found == rules_.end()) return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (binding_generation_ == std::numeric_limits<u64>::max()) return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        retained = found->second;
        generation = binding_generation_;
        revision = current_revision_;
        time = current_time_;
    }
    auto candidate = std::make_shared<RuleDefinition>(*retained);
    candidate->checks_use_delta = accepts_delta && (candidate->checks_use_delta ||
        (candidate->preconditions.empty() && candidate->postconditions.empty()));
    if (precondition) candidate->preconditions.push_back(precondition);
    if (postcondition) {
        const bool had_post = !candidate->postconditions.empty();
        candidate->postconditions.push_back(postcondition);
        candidate->postcondition_needs_full_history = had_post
            ? (candidate->postcondition_needs_full_history || postcondition_needs_full_history)
            : postcondition_needs_full_history;
    }
    detail::WorldRuleEntry replacement = candidate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = rules_.find(rule_id);
        if (generation != binding_generation_ || revision != current_revision_ || time != current_time_ ||
            found == rules_.end() || found->second != retained) return ErrorCode::ERR_WORLD_STALE_REVISION;
        if (HasActiveRuleLocked(rule_id)) return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        if (catalog_.enabled) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        found->second.swap(replacement);
        const bool was_synced = (partition_sync_generation_ == binding_generation_);
        ++binding_generation_;
        if (was_synced) partition_sync_generation_ = binding_generation_;
        ++mutation_seq_;
    }
    return ErrorCode::SUCCESS;
}

PartitionId WorldRuntime::PartitionOf(PersistentIdentity identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    return PartitionOfLocked(identity);
}

bool WorldRuntime::HasPartition(PartitionId partition_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    return partitions_.find(partition_id) != partitions_.end();
}

std::size_t WorldRuntime::PartitionCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    return partitions_.size();
}

std::size_t WorldRuntime::PartitionEntityCount(PartitionId partition_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    const auto it = partitions_.find(partition_id);
    return (it == partitions_.end() || !it->second) ? 0 : it->second->entity_count;
}

WorldPartitionChunk WorldRuntime::PartitionSnapshot(PartitionId partition_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    return FindPartitionLocked(partition_id);
}

PartitionedWorldSnapshot WorldRuntime::PartitionedSnapshot(
        std::span<const PartitionId> partition_ids
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    PartitionedWorldSnapshot snapshot;
    snapshot.address = address_;
    snapshot.time_domain = time_domain_;
    snapshot.revision = current_revision_;
    snapshot.time = current_time_;
    snapshot.profile = profile_;
    for (const PartitionId pid : partition_ids) {
        if (const auto chunk = FindPartitionLocked(pid)) {
            snapshot.partitions.emplace(pid, chunk);
        }
    }
    return snapshot;
}

EntityReceipt WorldRuntime::CreateEntity(
        PersistentIdentity requested_identity,
        const std::map<u32, PropertyValue>& initial_fields) {
    return CreateEntityInPartitionImpl(std::nullopt, requested_identity, initial_fields);
}

EntityReceipt WorldRuntime::CreateEntityInPartition(
        PartitionId partition_id,
        PersistentIdentity requested_identity,
        const std::map<u32, PropertyValue>& initial_fields) {
    return CreateEntityInPartitionImpl(partition_id, requested_identity, initial_fields);
}

DynamicObjectReceipt WorldRuntime::SpawnDynamicObject(
        PartitionId partition_id,
        const std::map<u32, PropertyValue>& initial_fields) {
    DynamicObjectReceipt receipt;
    receipt.partition_id = partition_id;
    if (!address_.IsValid()) {
        receipt.error_code = ErrorCode::ERR_WORLD_INVALID_ID;
        return receipt;
    }
    if (!ValidFieldMap(initial_fields)) {
        receipt.error_code = ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
        return receipt;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();

    if (next_dynamic_identity_ == 0) {
        receipt.error_code = ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        return receipt;
    }
    u32 slot_index = 0;
    bool reused_slot = false;
    if (!free_dynamic_slots_.empty()) {
        slot_index = free_dynamic_slots_.back();
        reused_slot = true;
    } else {
        if (dynamic_slots_.size() >= std::numeric_limits<u32>::max()) {
            receipt.error_code = ErrorCode::ERR_HANDLE_POOL_EXHAUSTED;
            return receipt;
        }
        slot_index = static_cast<u32>(dynamic_slots_.size());
    }

    const u32 generation = reused_slot ? dynamic_slots_[slot_index].generation : 1u;
    const PersistentIdentity identity{next_dynamic_identity_};
    EntityState state;
    state.identity = identity;
    state.fields = initial_fields;

    WorldPartitionChunk existing_chunk = FindDynamicPartitionLocked(partition_id);
    WorldPartitionChunk next_chunk = detail::PartitionUpsertEntity(
        existing_chunk, partition_id, current_revision_, state);

    std::map<PartitionId, WorldPartitionChunk> staged_part;
    std::map<PartitionId, WorldPartitionChunk>::node_type part_node;
    const auto part_it = dynamic_partitions_.find(partition_id);
    if (part_it == dynamic_partitions_.end()) {
        staged_part.emplace(partition_id, next_chunk);
        part_node = staged_part.extract(partition_id);
    }

    if (!reused_slot) {
        detail::EnsureAppendCapacity(dynamic_slots_, 1);
        dynamic_slots_.push_back(DynamicObjectSlot{});
    }

    DynamicObjectSlot& slot = dynamic_slots_[slot_index];
    slot.generation = generation;
    slot.alive = true;
    slot.partition_id = partition_id;
    slot.identity = identity;
    slot.state = std::move(state);
    if (reused_slot) {
        free_dynamic_slots_.pop_back();
    }
    next_dynamic_identity_ = (identity.value == std::numeric_limits<u64>::max()) ? 0 : (identity.value + 1);

    if (part_it != dynamic_partitions_.end()) {
        part_it->second.swap(next_chunk);
    } else {
        dynamic_partitions_.insert(std::move(part_node));
    }

    ++mutation_seq_;
    ++metrics_.dynamic_objects_spawned;
    ++metrics_.dynamic_objects_alive;
    ++metrics_.partition_chunk_updates;

    receipt.error_code = ErrorCode::SUCCESS;
    receipt.handle = EntityHandle{slot_index, generation};
    receipt.identity = identity;
    receipt.revision = current_revision_;
    return receipt;
}

bool WorldRuntime::HasDynamicObject(EntityHandle handle) const {
    if (!handle.IsValid()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle.index >= dynamic_slots_.size()) return false;
    const auto& slot = dynamic_slots_[handle.index];
    return slot.alive && slot.generation == handle.generation;
}

ErrorCode WorldRuntime::GetDynamicObject(
        EntityHandle handle,
        EntityState* output,
        PartitionId* out_partition) const {
    if (output == nullptr) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle.index >= dynamic_slots_.size()) return ErrorCode::ERR_HANDLE_INVALID_INDEX;
    const auto& slot = dynamic_slots_[handle.index];
    if (!handle.IsValid() || !slot.alive || slot.generation != handle.generation) {
        return ErrorCode::ERR_HANDLE_GENERATION_MISMATCH;
    }
    *output = slot.state;
    if (out_partition != nullptr) *out_partition = slot.partition_id;
    return ErrorCode::SUCCESS;
}

std::optional<PropertyValue> WorldRuntime::ReadDynamicField(
        EntityHandle handle,
        u32 field_id
    ) const {
    if (!handle.IsValid()) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle.index >= dynamic_slots_.size()) return std::nullopt;
    const auto& slot = dynamic_slots_[handle.index];
    if (!slot.alive || slot.generation != handle.generation) return std::nullopt;
    const auto it = slot.state.fields.find(field_id);
    return it == slot.state.fields.end() ? std::nullopt : std::optional<PropertyValue>(it->second);
}

ErrorCode WorldRuntime::UpdateDynamicObject(
        EntityHandle handle,
        const std::vector<StateMutation>& mutations
    ) {
    if (mutations.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (handle.index >= dynamic_slots_.size()) return ErrorCode::ERR_HANDLE_INVALID_INDEX;
        const auto& slot = dynamic_slots_[handle.index];
        return (handle.IsValid() && slot.alive && slot.generation == handle.generation)
            ? ErrorCode::SUCCESS : ErrorCode::ERR_HANDLE_GENERATION_MISMATCH;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle.index >= dynamic_slots_.size()) return ErrorCode::ERR_HANDLE_INVALID_INDEX;
    auto& slot = dynamic_slots_[handle.index];
    if (!handle.IsValid() || !slot.alive || slot.generation != handle.generation) {
        return ErrorCode::ERR_HANDLE_GENERATION_MISMATCH;
    }
    EntityState updated = slot.state;
    for (const StateMutation& m : mutations) {
        if (m.entity.IsValid() && m.entity != slot.identity) {
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
        const auto code = ApplySingleMutation(updated, m.field_id, m.operation, m.value, nullptr);
        if (code != ErrorCode::SUCCESS) return code;
    }
    WorldPartitionChunk next_chunk = detail::PartitionUpsertEntity(
        FindDynamicPartitionLocked(slot.partition_id), slot.partition_id, current_revision_, updated);
    slot.state.fields.swap(updated.fields);
    dynamic_partitions_[slot.partition_id].swap(next_chunk);
    ++mutation_seq_;
    ++metrics_.partition_chunk_updates;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::DespawnDynamicObject(EntityHandle handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle.index >= dynamic_slots_.size()) return ErrorCode::ERR_HANDLE_INVALID_INDEX;
    auto& slot = dynamic_slots_[handle.index];
    if (!handle.IsValid() || !slot.alive || slot.generation != handle.generation) {
        return ErrorCode::ERR_HANDLE_GENERATION_MISMATCH;
    }
    const PartitionId pid = slot.partition_id;
    WorldPartitionChunk next_chunk = detail::PartitionEraseEntity(
        FindDynamicPartitionLocked(pid), pid, current_revision_, slot.identity);
    const bool recycle = slot.generation < 0xFFFFFFFEu;
    if (recycle) {
        detail::EnsureAppendCapacity(free_dynamic_slots_, 1);
    }
    slot.alive = false;
    slot.state = EntityState{};
    slot.identity = PersistentIdentity{};
    if (recycle) {
        ++slot.generation;
        free_dynamic_slots_.push_back(handle.index);
    } else {
        slot.generation = 0xFFFFFFFFu;
    }
    if (next_chunk && next_chunk->entity_count == 0) {
        dynamic_partitions_.erase(pid);
    } else if (next_chunk) {
        dynamic_partitions_[pid].swap(next_chunk);
    }
    ++mutation_seq_;
    ++metrics_.dynamic_objects_despawned;
    if (metrics_.dynamic_objects_alive != 0) --metrics_.dynamic_objects_alive;
    ++metrics_.partition_chunk_updates;
    return ErrorCode::SUCCESS;
}

PartitionedWorldSnapshot WorldRuntime::DynamicPartitionedSnapshot(
        std::span<const PartitionId> partition_ids
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    PartitionedWorldSnapshot snapshot;
    snapshot.address = address_;
    snapshot.time_domain = time_domain_;
    snapshot.revision = current_revision_;
    snapshot.time = current_time_;
    snapshot.profile = profile_;
    for (const PartitionId pid : partition_ids) {
        if (const auto chunk = FindDynamicPartitionLocked(pid)) {
            snapshot.partitions.emplace(pid, chunk);
        }
    }
    return snapshot;
}

WorldTransaction WorldRuntime::BeginTransaction() const {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    WorldTransaction tx;
    tx.runtime = this;
    tx.base_revision = current_revision_;
    tx.base_binding_generation = binding_generation_;
    tx.state = TransactionState::TX_STATE_PENDING;
    tx.occ.tx_id = current_revision_ < std::numeric_limits<Revision>::max()
        ? static_cast<u64>(current_revision_ + 1)
        : 1ULL;
    tx.occ.base_world_revision = current_revision_;
    tx.occ.state = TransactionState::TX_STATE_PENDING;
    return tx;
}

std::optional<PropertyValue> WorldRuntime::ReadFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id
    ) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING || !entity.IsValid()) return std::nullopt;
    if (const auto staged = tx.staged_entities.find(entity); staged != tx.staged_entities.end()) {
        const auto fit = staged->second.fields.find(field_id);
        return fit == staged->second.fields.end() ? std::nullopt : std::optional<PropertyValue>(fit->second);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    OCCTransactionEngine::RecordRead(tx.occ, entity.value, field_id);
    const auto ent_it = entities_.find(entity);
    const bool exists = ent_it != entities_.end();
    tx.read_existence.try_emplace(entity, exists);
    const Revision observed_rev = GetFieldWriteRevisionLocked(entity, field_id);
    if (observed_rev > tx.base_revision || GetEntityWriteRevisionLocked(entity) > tx.base_revision) {
        tx.conflict_detected = true;
    }
    tx.read_fields.try_emplace({entity, field_id}, observed_rev);
    if (!exists) return std::nullopt;
    const auto field_it = ent_it->second.fields.find(field_id);
    return field_it == ent_it->second.fields.end() ? std::nullopt : std::optional<PropertyValue>(field_it->second);
}

bool WorldRuntime::HasEntityInTx(WorldTransaction& tx, PersistentIdentity entity) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING || !entity.IsValid()) return false;
    if (tx.staged_entities.find(entity) != tx.staged_entities.end()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    OCCTransactionEngine::RecordRead(tx.occ, entity.value, 0);
    const bool exists = entities_.find(entity) != entities_.end();
    tx.read_existence.try_emplace(entity, exists);
    if (GetEntityWriteRevisionLocked(entity) > tx.base_revision) {
        tx.conflict_detected = true;
    }
    return exists;
}

WorldPartitionChunk WorldRuntime::ReadPartitionInTx(
        WorldTransaction& tx,
        PartitionId partition_id
    ) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING) return nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    const auto chunk = FindPartitionLocked(partition_id);
    const u64 version = chunk ? chunk->version : 0;
    const Revision write_rev = GetPartitionWriteRevisionLocked(partition_id);
    if (write_rev > tx.base_revision) {
        tx.conflict_detected = true;
    }
    tx.read_partitions.try_emplace(partition_id, version);
    return chunk;
}

ErrorCode WorldRuntime::CreateEntityInTx(
        WorldTransaction& tx,
        PartitionId partition_id,
        PersistentIdentity identity,
        const std::map<u32, PropertyValue>& initial_fields) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING) {
        return ErrorCode::ERR_OCC_VALIDATION_FAILED;
    }
    if (!identity.IsValid()) return ErrorCode::ERR_WORLD_INVALID_ID;
    if (!ValidFieldMap(initial_fields)) return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    if (tx.staged_entities.find(identity) != tx.staged_entities.end()) {
        return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
    }
    const PartitionId resolved_partition = partition_id != 0 ? partition_id : DefaultPartitionFor(identity);
    EntityState staged;
    staged.identity = identity;
    staged.fields = initial_fields;
    tx.creates.push_back(WorldTransaction::PendingEntityCreate{resolved_partition, identity, initial_fields});
    tx.staged_entities.emplace(identity, std::move(staged));
    OCCTransactionEngine::RecordWrite(tx.occ, identity.value, 0);
    for (const auto& [field_id, value] : initial_fields) {
        (void)value;
        tx.written_fields.emplace(identity, field_id);
        OCCTransactionEngine::RecordWrite(tx.occ, identity.value, field_id);
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::MutateInTx(
        WorldTransaction& tx,
        const StateMutation& mutation
    ) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING) {
        return ErrorCode::ERR_OCC_VALIDATION_FAILED;
    }
    if (!mutation.entity.IsValid()) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    if (!mutation.value.IsPresent() || (mutation.value.Kind() == PropertyValueKind::REAL &&
        !std::isfinite(std::get<f64>(mutation.value.StorageValue())))) {
        return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    }
    tx.writes.push_back(mutation);
    tx.written_fields.emplace(mutation.entity, mutation.field_id);
    if (const auto sit = tx.staged_entities.find(mutation.entity); sit != tx.staged_entities.end()) {
        const auto code = ApplySingleMutation(sit->second, mutation.field_id, mutation.operation, mutation.value, nullptr);
        if (code != ErrorCode::SUCCESS) {
            tx.writes.pop_back();
            return code;
        }
    }
    OCCTransactionEngine::RecordWrite(tx.occ, mutation.entity.value, mutation.field_id);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::SetFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& value
    ) const {
    return MutateInTx(tx, StateMutation{entity, field_id, MutationOp::SET, value});
}

ErrorCode WorldRuntime::AddFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& delta
    ) const {
    return MutateInTx(tx, StateMutation{entity, field_id, MutationOp::ADD, delta});
}

ErrorCode WorldRuntime::RequireFieldEqualsInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& expected
    ) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING || !entity.IsValid()) {
        return ErrorCode::ERR_OCC_VALIDATION_FAILED;
    }
    if (!expected.IsPresent()) return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    if (tx.staged_entities.find(entity) == tx.staged_entities.end()) {
        (void)ReadFieldInTx(tx, entity, field_id);
    }
    tx.field_expectations.push_back({entity, field_id, expected});
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::RequireFieldAtLeastInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& minimum
    ) const {
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING || !entity.IsValid()) {
        return ErrorCode::ERR_OCC_VALIDATION_FAILED;
    }
    if (!minimum.IsNumeric()) return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    if (tx.staged_entities.find(entity) == tx.staged_entities.end()) {
        (void)ReadFieldInTx(tx, entity, field_id);
    }
    tx.min_expectations.push_back({entity, field_id, minimum});
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::ValidateOCCContext(const TransactionContext& ctx) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ctx.base_world_revision > current_revision_) {
        return ErrorCode::ERR_OCC_VALIDATION_FAILED;
    }
    if (occ_write_history_.HasConflict(ctx.base_world_revision, current_revision_, ctx.read_bloom)) {
        return ErrorCode::ERR_OCC_CONFLICT;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::CommitTransaction(
        WorldTransaction& tx,
        std::string* error_message) {
    const auto fail = [&](ErrorCode code, const char* msg) {
        tx.state = TransactionState::TX_STATE_ABORTED;
        tx.occ.state = TransactionState::TX_STATE_ABORTED;
        if (error_message != nullptr) *error_message = msg;
        return code;
    };
    if (tx.runtime != this || tx.state != TransactionState::TX_STATE_PENDING) {
        return fail(ErrorCode::ERR_OCC_VALIDATION_FAILED, "OCC事务上下文无效或已结束");
    }
    if (!address_.IsValid()) {
        return fail(ErrorCode::ERR_WORLD_INVALID_ID, "世界地址无效");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    EnsurePartitionIndexSyncedLocked();
    if (tx.require_exact_revision && tx.base_revision!=current_revision_) {
        ++metrics_.occ_conflicts;
        return fail(ErrorCode::ERR_WORLD_STALE_REVISION,"求值期间世界修订发生变化");
    }
    if (tx.base_binding_generation != binding_generation_) {
        ++metrics_.occ_conflicts;
        return fail(ErrorCode::ERR_WORLD_STALE_REVISION, "事务期间规则或检查点绑定已变更");
    }
    if (tx.conflict_detected) {
        ++metrics_.occ_conflicts;
        return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC事务读取阶段已检测到冲突");
    }
    for (const auto& [key, recorded_rev] : tx.read_fields) {
        if (GetFieldWriteRevisionLocked(key.first, key.second) > tx.base_revision ||
            GetEntityWriteRevisionLocked(key.first) > tx.base_revision) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC读集字段已被并发提交修改");
        }
        (void)recorded_rev;
    }
    for (const auto& [entity, expected_exists] : tx.read_existence) {
        const bool exists = entities_.find(entity) != entities_.end();
        if (exists != expected_exists || GetEntityWriteRevisionLocked(entity) > tx.base_revision) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC实体存在性读集已被并发修改");
        }
    }
    if (tx.require_exact_partition_versions) {
        for (const auto& [pid, recorded_ver] : tx.read_partitions) {
            const auto chunk = FindPartitionLocked(pid);
            const u64 current_ver = chunk ? chunk->version : 0;
            if (current_ver != recorded_ver) {
                ++metrics_.occ_conflicts;
                return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC分区快照版本已被并发修改");
            }
        }
    }

    // Check preconditions on live state before creating/mutating:
    for (const auto& exp : tx.field_expectations) {
        const auto eit = entities_.find(exp.entity);
        if (eit == entities_.end()) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC前置字段实体不存在");
        }
        const auto fit = eit->second.fields.find(exp.field_id);
        if (fit == eit->second.fields.end() || !(fit->second == exp.expected)) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC字段期望值前置条件不满足");
        }
    }
    for (const auto& min_exp : tx.min_expectations) {
        const auto eit = entities_.find(min_exp.entity);
        if (eit == entities_.end()) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC资源下限实体不存在");
        }
        const auto fit = eit->second.fields.find(min_exp.field_id);
        if (fit == eit->second.fields.end() || !ValueAtLeast(fit->second, min_exp.minimum)) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_OCC_CONFLICT, "OCC共享资源下限前置条件不满足");
        }
    }

    if (tx.creates.empty() && tx.writes.empty()) {
        tx.state = TransactionState::TX_STATE_COMMITTED;
        tx.occ.state = TransactionState::TX_STATE_COMMITTED;
        ++metrics_.occ_commits;
        return ErrorCode::SUCCESS;
    }

    const std::size_t event_count = tx.creates.size() + (tx.writes.empty() ? 0u : 1u);
    if (current_revision_ > std::numeric_limits<Revision>::max() - event_count) {
        return fail(ErrorCode::ERR_WORLD_REVISION_EXHAUSTED, "世界修订序列耗尽");
    }
    if (next_event_id_ == 0 ||
        (event_count > 1 && next_event_id_ > std::numeric_limits<EventId>::max() - (event_count - 1))) {
        return fail(ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED, "世界事件序列耗尽");
    }
    if (tx.creates.size() > entities_.max_size() - entities_.size() ||
        event_count > events_.max_size() - events_.size()) {
        return fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "事务实体或事件容器空间不足");
    }

    // Build staged overlays completely outside committed containers:
    std::map<PersistentIdentity, EntityState> created_map;
    std::map<PersistentIdentity, EntityState> updated_map;
    std::map<PersistentIdentity, PartitionId> created_partitions;
    std::map<PartitionId, WorldPartitionChunk> touched_partitions;
    std::vector<WorldEvent> appended_events(0);
    appended_events.reserve(event_count);

    Revision rev_cursor = current_revision_;
    EventId event_cursor = next_event_id_;
    u64 next_id_cursor = next_identity_;

    for (const auto& c : tx.creates) {
        if (!c.identity.IsValid() || !ValidFieldMap(c.fields)) {
            return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "事务创建实体或字段无效");
        }
        if (entities_.find(c.identity) != entities_.end() || created_map.find(c.identity) != created_map.end()) {
            ++metrics_.occ_conflicts;
            return fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "事务创建实体身份已存在");
        }
        ++rev_cursor;
        const EventId eid = TakeSequence(event_cursor);
        const auto origin = OriginForPublication(profile_, address_, time_domain_, definition_version_,
            time_domain_version_, eid, rev_cursor, current_time_, WorldEventKind::ENTITY_CREATED, c.identity);
        EntityState e;
        e.identity = c.identity;
        e.fields = c.fields;
        e.born = origin;
        created_map.emplace(c.identity, std::move(e));
        created_partitions.emplace(c.identity, c.partition_id);
        if (c.identity.value >= next_id_cursor && c.identity.value != std::numeric_limits<u64>::max()) {
            next_id_cursor = c.identity.value + 1;
        }
        appended_events.push_back(WorldEvent{
            .event_id = eid,
            .kind = WorldEventKind::ENTITY_CREATED,
            .address = address_,
            .revision = rev_cursor,
            .time = current_time_,
            .action_id = 0,
            .rule_id = 0,
            .mutation_count = 0,
            .origin = origin,
            .entity_identity = profile_ == WorldRuntimeProfile::RELATIONS ? c.identity : PersistentIdentity{}
        });
    }

    const Revision final_write_rev = !tx.writes.empty() ? (rev_cursor + 1) : rev_cursor;
    for (const StateMutation& m : tx.writes) {
        if (!m.entity.IsValid()) {
            return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "事务状态效果缺少持久身份");
        }
        if (const auto cit = created_map.find(m.entity); cit != created_map.end()) {
            std::string merr;
            const auto code = ApplySingleMutation(cit->second, m.field_id, m.operation, m.value, &merr);
            if (code != ErrorCode::SUCCESS) return fail(code, merr.c_str());
            continue;
        }
        auto uit = updated_map.find(m.entity);
        if (uit == updated_map.end()) {
            const auto eit = entities_.find(m.entity);
            if (eit == entities_.end()) {
                return fail(ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND, "事务状态效果目标实体不存在");
            }
            uit = updated_map.emplace(m.entity, eit->second).first;
        }
        std::string merr;
        const auto code = ApplySingleMutation(uit->second, m.field_id, m.operation, m.value, &merr);
        if (code != ErrorCode::SUCCESS) return fail(code, merr.c_str());
    }

    if (!tx.writes.empty()) {
        ++rev_cursor;
        const EventId eid = TakeSequence(event_cursor);
        const auto origin = OriginForPublication(profile_, address_, time_domain_, definition_version_,
            time_domain_version_, eid, rev_cursor, current_time_, WorldEventKind::TIME_ADVANCED);
        appended_events.push_back(WorldEvent{
            .event_id = eid,
            .kind = WorldEventKind::TIME_ADVANCED,
            .address = address_,
            .revision = rev_cursor,
            .time = current_time_,
            .action_id = 0,
            .rule_id = 0,
            .mutation_count = 0,
            .origin = origin
        });
    }

    std::map<PartitionId, std::vector<const EntityState*>> by_part;
    for (const auto& [id, ent] : created_map) by_part[created_partitions.at(id)].push_back(&ent);
    for (const auto& [id, ent] : updated_map) by_part[PartitionOfLocked(id)].push_back(&ent);
    for (auto& [pid, rows] : by_part)
        touched_partitions.emplace(pid, UpsertPartitionBatch(FindPartitionLocked(pid), pid, rev_cursor, rows));

    // Pre-prepare ALL map nodes and reserve events_ BEFORE mutating *this:
    std::vector<std::map<PersistentIdentity, EntityState>::node_type> created_entity_nodes(0);
    created_entity_nodes.reserve(created_map.size());
    std::vector<std::map<PersistentIdentity, PartitionId>::node_type> created_part_idx_nodes(0);
    created_part_idx_nodes.reserve(created_partitions.size());
    {
        std::map<PersistentIdentity, EntityState> tmp_ce(created_map);
        for (const auto& [id, ent] : created_map) {
            (void)ent;
            created_entity_nodes.push_back(tmp_ce.extract(id));
        }
        std::map<PersistentIdentity, PartitionId> tmp_cp(created_partitions);
        for (const auto& [id, pid] : created_partitions) {
            (void)pid;
            created_part_idx_nodes.push_back(tmp_cp.extract(id));
        }
    }

    std::vector<std::pair<PartitionId, WorldPartitionChunk>> existing_part_updates(0);
    std::vector<std::map<PartitionId, WorldPartitionChunk>::node_type> new_part_nodes(0);
    std::vector<std::map<PartitionId, Revision>::node_type> new_part_rev_nodes(0);
    {
        std::map<PartitionId, WorldPartitionChunk> tmp_p;
        std::map<PartitionId, Revision> tmp_pr;
        for (const auto& [pid, chunk] : touched_partitions) {
            if (partitions_.find(pid) != partitions_.end()) {
                existing_part_updates.emplace_back(pid, chunk);
            } else {
                tmp_p.emplace(pid, chunk);
                new_part_nodes.push_back(tmp_p.extract(pid));
            }
            if (partition_write_revisions_.find(pid) == partition_write_revisions_.end()) {
                tmp_pr.emplace(pid, final_write_rev);
                new_part_rev_nodes.push_back(tmp_pr.extract(pid));
            }
        }
    }

    std::vector<std::map<PersistentIdentity, Revision>::node_type> new_ent_rev_nodes(0);
    {
        std::map<PersistentIdentity, Revision> tmp_er;
        for (const auto& [id, ent] : created_map) {
            (void)ent;
            if (entity_write_revisions_.find(id) == entity_write_revisions_.end()) {
                tmp_er.emplace(id, final_write_rev);
                new_ent_rev_nodes.push_back(tmp_er.extract(id));
            }
        }
        for (const auto& [id, ent] : updated_map) {
            (void)ent;
            if (entity_write_revisions_.find(id) == entity_write_revisions_.end()) {
                tmp_er.emplace(id, final_write_rev);
                new_ent_rev_nodes.push_back(tmp_er.extract(id));
            }
        }
    }

    std::vector<std::map<std::pair<PersistentIdentity, u32>, Revision>::node_type> new_field_rev_nodes(0);
    {
        std::map<std::pair<PersistentIdentity, u32>, Revision> tmp_fr;
        for (const auto& key : tx.written_fields) {
            if (field_write_revisions_.find(key) == field_write_revisions_.end() &&
                tmp_fr.find(key) == tmp_fr.end()) {
                tmp_fr.emplace(key, final_write_rev);
                new_field_rev_nodes.push_back(tmp_fr.extract(key));
            }
        }
    }

    detail::EnsureAppendCapacity(events_, appended_events.size());

    // --- Noexcept commit boundary ---
    for (auto& node : created_entity_nodes) entities_.insert(std::move(node));
    for (auto& node : created_part_idx_nodes) entity_partitions_.insert(std::move(node));
    for (auto& [id, ent] : updated_map) {
        entities_.find(id)->second.fields.swap(ent.fields);
    }
    for (auto& [pid, chunk] : existing_part_updates) {
        partitions_.find(pid)->second.swap(chunk);
        partition_write_revisions_.find(pid)->second = final_write_rev;
    }
    for (auto& node : new_part_nodes) partitions_.insert(std::move(node));
    for (auto& node : new_part_rev_nodes) partition_write_revisions_.insert(std::move(node));
    for (auto& node : new_ent_rev_nodes) entity_write_revisions_.insert(std::move(node));
    for (const auto& [id, ent] : created_map) {
        (void)ent;
        entity_write_revisions_.find(id)->second = final_write_rev;
    }
    for (const auto& [id, ent] : updated_map) {
        (void)ent;
        entity_write_revisions_.find(id)->second = final_write_rev;
    }
    for (auto& node : new_field_rev_nodes) field_write_revisions_.insert(std::move(node));
    for (const auto& key : tx.written_fields) {
        field_write_revisions_.find(key)->second = final_write_rev;
    }
    for (const auto& ev : appended_events) events_.push_back(ev);
    current_revision_ = rev_cursor;
    next_identity_ = next_id_cursor;
    next_event_id_ = event_cursor;
    checkpoint_installed_ = true;
    ++mutation_seq_;
    ++metrics_.incremental_commits;
    ++metrics_.occ_commits;
    metrics_.partition_chunk_updates += touched_partitions.size();
    occ_write_history_.RecordCommit(rev_cursor, tx.occ.write_bloom);

    tx.state = TransactionState::TX_STATE_COMMITTED;
    tx.occ.state = TransactionState::TX_STATE_COMMITTED;
    return ErrorCode::SUCCESS;
}

std::optional<PropertyValue> WorldRuntime::ReadField(
        PersistentIdentity identity,
        u32 field_id
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entity_it = entities_.find(identity);
    if (entity_it == entities_.end()) return std::nullopt;
    const auto field_it = entity_it->second.fields.find(field_id);
    if (field_it == entity_it->second.fields.end()) return std::nullopt;
    return field_it->second;
}

std::optional<IssuedEntityIdentity> WorldRuntime::ResolveEntityIdentity(PersistentIdentity identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entities_.find(identity);
    if (profile_ != WorldRuntimeProfile::RELATIONS || found == entities_.end()) return std::nullopt;
    return IssuedEntityIdentity{found->second.born.address, identity.value};
}

std::optional<IssuedActionIdentity> WorldRuntime::ResolveActionIdentity(ActionId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = actions_.find(id);
    if (profile_ != WorldRuntimeProfile::RELATIONS || found == actions_.end() || found->second.phases.empty())
        return std::nullopt;
    return IssuedActionIdentity{found->second.phases.front().origin.address, id};
}

std::optional<IssuedEventIdentity> WorldRuntime::ResolveEventIdentity(EventId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS) return std::nullopt;
    for (const auto& event : events_) if (event.event_id == id) return IssuedEventIdentity{event.origin.address, id};
    return std::nullopt;
}

std::optional<IssuedRelationIdentity> WorldRuntime::ResolveRelationIdentity(RelationIdentity id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS) return std::nullopt;
    const auto found = relations_.Get()->facts.find(id);
    if (found == relations_.Get()->facts.end()) return std::nullopt;
    return IssuedRelationIdentity{found->second.created.address, id.value};
}

std::optional<EntityState> WorldRuntime::GetEntity(IssuedEntityIdentity identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS || !identity.IsValid()) return std::nullopt;
    const auto found = entities_.find(PersistentIdentity{identity.value});
    if (found == entities_.end() || found->second.born.address != identity.address) return std::nullopt;
    return found->second;
}

std::optional<WorldEvent> WorldRuntime::GetEvent(IssuedEventIdentity identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS || !identity.IsValid()) return std::nullopt;
    for (const auto& event : events_)
        if (event.event_id == identity.value && event.origin.address == identity.address) return event;
    return std::nullopt;
}

RelationQueryResult WorldRuntime::GetRelation(IssuedRelationIdentity identity, WorldTime at_time) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS) return {};
    const auto found = relations_.Get()->facts.find(RelationIdentity{identity.value});
    if (!identity.IsValid() || found == relations_.Get()->facts.end() || found->second.created.address != identity.address)
        return {.status = RelationQueryStatus::NOT_FOUND, .identity = RelationIdentity{identity.value}, .fact = std::nullopt};
    return RelationModel::Query(*relations_.Get(), RelationIdentity{identity.value}, at_time);
}

bool WorldRuntime::MatchesAdoptionBoundary(const WorldAdoptionBoundary& boundary) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boundary.owner == this && binding_generation_ == boundary.binding_generation &&
        ExportCheckpointLocked() == boundary.checkpoint;
}

ErrorCode WorldRuntime::CaptureMigrationBoundary(
        WorldMigrationCapture* output, std::string* error_message) const {
    if (!output || profile_ != WorldRuntimeProfile::RELATIONS) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    try {
        WorldMigrationCapture captured;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            captured.payload_ = std::make_unique<WorldMigrationCapture::Payload>(ExportCheckpointLocked(), rules_,
                catalog_, dispatch_, authority_, binding_generation_);
        }
        output->Swap(captured);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message) *error_message = "实际迁移边界捕获失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    }
}

bool WorldRuntime::MatchesMigrationBoundary(const WorldMigrationCapture& captured) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return captured.payload_ && captured.payload_->authority == authority_ &&
        captured.payload_->generation == binding_generation_ && captured.payload_->dispatch == dispatch_ &&
        MatchesCheckpointLocked(captured.payload_->checkpoint);
}

std::shared_ptr<const RuleDefinition> WorldRuntime::ResolveHistoricalRule(
        RuleId id, const RuleImplementationSource& source
    ) const {
    detail::WorldRuleEntry retained;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto* entry = FindCatalogEntry(catalog_, id, source);
        if (entry) retained = *entry;
    }
    return retained ? std::make_shared<const RuleDefinition>(*retained) : std::shared_ptr<const RuleDefinition>{};
}

ErrorCode WorldRuntime::CheckCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message) {
    return ValidateCheckpoint(checkpoint, checkpoint.address, checkpoint.time_domain,
        checkpoint.definition_version, checkpoint.time_domain_version, error_message);
}

ErrorCode WorldRuntime::CheckCheckpointHistory(
        const WorldCheckpoint& before, const WorldCheckpoint& after,
        std::string* error_message) {
    auto code = CheckCheckpoint(before, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    code = CheckCheckpoint(after, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    if (before.schema_version != after.schema_version || before.profile != after.profile ||
        before.address != after.address || before.time_domain != after.time_domain ||
        after.revision < before.revision) {
        if (error_message != nullptr) *error_message = "完整历史不能切换语境或回退发布修订";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
    return CheckHistoryPreserved(before, after, false, error_message);
}

ErrorCode WorldRuntime::CloneForCheckpoint(
        const WorldCheckpoint& checkpoint, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) const {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy dispatch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (checkpoint.address.world_id != address_.world_id ||
                checkpoint.profile != profile_ ||
                (profile_ == WorldRuntimeProfile::RELATIONS &&
                 (checkpoint.address != address_ || !checkpoint.relations.IsPresent() ||
                  checkpoint.relations.Get()->options != relations_.Get()->options)) ||
                checkpoint.time_domain != time_domain_ ||
                checkpoint.definition_version != definition_version_ ||
                checkpoint.time_domain_version != time_domain_version_) {
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            }
            rules = rules_;
            catalog = catalog_;
            dispatch = dispatch_;
            if (profile_ == WorldRuntimeProfile::RELATIONS) {
                const auto history = CheckHistoryPreserved(ExportCheckpointLocked(), checkpoint, false, error_message);
                if (history != ErrorCode::SUCCESS) return history;
            }
        }
        std::unique_ptr<WorldRuntime> candidate;
        if (profile_ == WorldRuntimeProfile::RELATIONS) {
            candidate = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain,
                checkpoint.time, checkpoint.definition_version, checkpoint.time_domain_version,
                checkpoint.relations.Get()->options);
        } else {
            candidate = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain,
                checkpoint.time, checkpoint.definition_version, checkpoint.time_domain_version);
        }
        // active 恢复前先复制确切安装声明，不能靠恢复后补绑定绕过检查。
        candidate->rules_.swap(rules);
        candidate->catalog_.Swap(catalog);
        candidate->dispatch_ = dispatch;
        const auto code = candidate->RestoreCheckpoint(checkpoint, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        *output = std::move(candidate);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        if (error_message != nullptr) *error_message = "独立候选复制分配失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        if (error_message != nullptr) *error_message = "独立候选复制失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::ReinstantiateFromCheckpoint(
        const WorldCheckpoint& checkpoint, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) const {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy dispatch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (checkpoint.address != address_ ||
                checkpoint.profile != profile_ ||
                (profile_ == WorldRuntimeProfile::RELATIONS &&
                 (!checkpoint.relations.IsPresent() ||
                  checkpoint.relations.Get()->options != relations_.Get()->options)) ||
                checkpoint.time_domain != time_domain_ ||
                checkpoint.definition_version != definition_version_ ||
                checkpoint.time_domain_version != time_domain_version_) {
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            }
            rules = rules_;
            catalog = catalog_;
            dispatch = dispatch_;
        }
        std::unique_ptr<WorldRuntime> candidate;
        if (profile_ == WorldRuntimeProfile::RELATIONS) {
            candidate = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain,
                checkpoint.time, checkpoint.definition_version, checkpoint.time_domain_version,
                checkpoint.relations.Get()->options);
        } else {
            candidate = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain,
                checkpoint.time, checkpoint.definition_version, checkpoint.time_domain_version);
        }
        candidate->rules_.swap(rules);
        candidate->catalog_.Swap(catalog);
        candidate->dispatch_ = dispatch;
        const auto code = candidate->RestoreCheckpoint(checkpoint, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        *output = std::move(candidate);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        if (error_message != nullptr) *error_message = "独立冷恢复分配失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        if (error_message != nullptr) *error_message = "独立冷恢复失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::CheckRuleBindingDelta(
        const WorldMigrationCapture& source, std::span<const RuleId> allowed
    ) const {
    if (!source.payload_) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        const auto permitted = [&](RuleId id) {
            return std::find(allowed.begin(), allowed.end(), id) != allowed.end();
        };
        std::lock_guard<std::mutex> lock(mutex_);
        if (dispatch_ != source.payload_->dispatch)
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        const auto& original = source.payload_->rules;
        for (const auto& [id, entry] : original) {
            const auto changed = rules_.find(id);
            if (changed == rules_.end()) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            if (changed->second != entry &&
                (!permitted(id) || changed->second->source == entry->source))
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        for (const auto& [id, entry] : rules_) {
            (void)entry;
            if (!original.contains(id) && !permitted(id))
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        // A provider cannot change any already captured historical implementation.
        for (const auto& [key, entry] : catalog_.entries) {
            const auto old = source.payload_->catalog.entries.find(key);
            if (old != source.payload_->catalog.entries.end()) {
                if (old->second != entry) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            } else if (!permitted(key.rule_id)) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        for (const auto& [key, entry] : source.payload_->catalog.entries) {
            const auto current = catalog_.entries.find(key);
            if (current == catalog_.entries.end() && source.payload_->catalog.enabled)
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            if (current != catalog_.entries.end() && current->second != entry)
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) { return ErrorCode::ERR_WORLD_ALLOCATION_FAILED; }
    catch (...) { return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID; }
}

ErrorCode WorldRuntime::CommitCandidateIfUnchanged(
        const WorldAdoptionBoundary& boundary, const WorldRuntime& candidate,
        std::string* error_message, const WorldCheckpoint* expected_candidate) {
    if (&candidate == this || boundary.owner != this) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        detail::WorldRuleCatalog known_catalog;
        WorldRuntimeDispatchPolicy owner_dispatch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (binding_generation_ != boundary.binding_generation || !MatchesCheckpointLocked(boundary.checkpoint))
                return ErrorCode::ERR_WORLD_STALE_REVISION;
            known_catalog = catalog_;
            owner_dispatch = dispatch_;
            for (const auto& [id, entry] : rules_)
                known_catalog.entries.emplace(detail::WorldRuleCatalogKey{id, entry->source}, entry);
        }
        WorldCheckpoint checkpoint;
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy candidate_dispatch;
        std::unique_ptr<MigrationProof> migration;
        {
            std::lock_guard<std::mutex> lock(candidate.mutex_);
            checkpoint = candidate.ExportCheckpointLocked();
            if (expected_candidate && checkpoint != *expected_candidate) {
                return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
            }
            rules = candidate.rules_;
            catalog = candidate.catalog_;
            candidate_dispatch = candidate.dispatch_;
            if (candidate.migration_proof_ != nullptr)
                migration = std::make_unique<MigrationProof>(candidate.migration_proof_->source, candidate.migration_proof_->target);
        }
        const auto code = CheckCheckpoint(checkpoint, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        const auto& before = boundary.checkpoint;
        if (candidate_dispatch != owner_dispatch) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (before.profile == WorldRuntimeProfile::RELATIONS &&
            (checkpoint.definition_version != before.definition_version || checkpoint.time_domain_version != before.time_domain_version)) {
            if (!migration || migration->source != before ||
                migration->target.definition_version != checkpoint.definition_version ||
                migration->target.time_domain_version != checkpoint.time_domain_version ||
                CheckHistoryPreserved(migration->source, migration->target, true, error_message) != ErrorCode::SUCCESS ||
                CheckHistoryPreserved(migration->target, checkpoint, false, error_message) != ErrorCode::SUCCESS)
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        if (checkpoint.address != before.address || checkpoint.time_domain != before.time_domain ||
            checkpoint.profile != before.profile || checkpoint.schema_version != before.schema_version ||
            (profile_ == WorldRuntimeProfile::RELATIONS &&
             (!checkpoint.relations.IsPresent() || !before.relations.IsPresent() ||
              checkpoint.relations.Get()->options != before.relations.Get()->options)) ||
            checkpoint.definition_version < before.definition_version ||
            checkpoint.time_domain_version < before.time_domain_version ||
            checkpoint.revision < before.revision || checkpoint.time < before.time) {
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        }
        for (const auto& [id, active] : checkpoint.active_actions) {
            (void)id;
            const auto resolved = CheckActiveRule(rules, catalog, candidate_dispatch, checkpoint.profile, active);
            if (resolved != ErrorCode::SUCCESS) return resolved;
        }
        const auto history = CheckHistoryPreserved(before, checkpoint, false, error_message);
        if (history != ErrorCode::SUCCESS) return history;
        const auto catalog_code = MergeRuleCatalog(known_catalog, catalog, rules, checkpoint);
        if (catalog_code != ErrorCode::SUCCESS) return catalog_code;
        std::lock_guard<std::mutex> lock(mutex_);
        if (binding_generation_ != boundary.binding_generation ||
            ExportCheckpointLocked() != before) {
            if (error_message != nullptr) *error_message = "采用准备后的正式状态或规则绑定已改变";
            return ErrorCode::ERR_WORLD_STALE_REVISION;
        }
        if (binding_generation_ == std::numeric_limits<u64>::max()) {
            return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        }
        entities_.swap(checkpoint.entities);
        actions_.swap(checkpoint.actions);
        active_actions_.swap(checkpoint.active_actions);
        receipts_.swap(checkpoint.receipts);
        events_.swap(checkpoint.events);
        relations_.Swap(checkpoint.relations);
        branch_.Swap(checkpoint.branch);
        rules_.swap(rules);
        catalog_.Swap(catalog);
        current_revision_ = checkpoint.revision;
        current_time_ = checkpoint.time;
        next_identity_ = checkpoint.next_identity;
        next_action_id_ = checkpoint.next_action_id;
        next_event_id_ = checkpoint.next_event_id;
        definition_version_ = checkpoint.definition_version;
        time_domain_version_ = checkpoint.time_domain_version;
        migration_proof_.reset();
        checkpoint_installed_ = true;
        ++binding_generation_;
        ++mutation_seq_;
        ++metrics_.full_checkpoint_checks;
        occ_write_history_ = RecentWriteHistoryTracker<64>{};
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        if (error_message != nullptr) *error_message = "正式候选采用准备分配失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        if (error_message != nullptr) *error_message = "正式候选采用准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::CaptureForkSeed(
        WorldForkSeed* output, std::string* error_message) const {
    if (output == nullptr || profile_ != WorldRuntimeProfile::RELATIONS)
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    try {
        WorldForkSeed captured;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            captured.payload_ = std::make_unique<WorldForkSeed::Payload>(ExportCheckpointLocked(), rules_, catalog_, dispatch_, authority_);
        }
        output->Swap(captured);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "分叉边界捕获失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::ExportCheckpointForBranch(
        WorldAddress branch_address, const WorldForkSeed& seed, WorldCheckpoint* output,
        std::string* error_message) const {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    if (profile_ != WorldRuntimeProfile::RELATIONS || !seed.payload_ ||
        seed.payload_->authority != authority_) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    try {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto history = CheckForkSeedHistoryPreserved(seed.payload_->checkpoint, ExportCheckpointLocked(), error_message);
            if (history != ErrorCode::SUCCESS) return history;
        }
        WorldCheckpoint branch(seed.payload_->checkpoint);
        const auto code = PrepareBranchCheckpoint(branch_address, branch, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        output->Swap(branch);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "历史分支检查点准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::ExportCheckpointForBranch(
        WorldAddress branch_address,
        WorldCheckpoint* output,
        std::string* error_message) const {
    if (output == nullptr) {
        if (error_message != nullptr) *error_message = "分支检查点输出不能为空";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
    if (!branch_address.IsValid() ||
        branch_address.world_id != address_.world_id ||
        branch_address.branch_id == address_.branch_id) {
        if (error_message != nullptr) {
            *error_message = "分支地址必须属于同一世界且使用新的分支身份";
        }
        return ErrorCode::ERR_WORLD_INVALID_ID;
    }

    if (profile_ == WorldRuntimeProfile::RELATIONS) {
        WorldForkSeed seed;
        const auto captured = CaptureForkSeed(&seed, error_message);
        if (captured != ErrorCode::SUCCESS) return captured;
        return ExportCheckpointForBranch(branch_address, seed, output, error_message);
    }
    try {
        WorldCheckpoint branch = ExportCheckpoint();
        const auto code = PrepareBranchCheckpoint(branch_address, branch, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        output->Swap(branch);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "分支检查点准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::CloneForBranch(
        WorldAddress branch_address, const WorldForkSeed& seed, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) const {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        WorldCheckpoint branch;
        const auto code = ExportCheckpointForBranch(branch_address, seed, &branch, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        auto candidate = std::make_unique<WorldRuntime>(branch.address, branch.time_domain, branch.time,
            branch.definition_version, branch.time_domain_version, branch.relations.Get()->options);
        auto bindings = seed.payload_->rules;
        auto catalog = seed.payload_->catalog;
        candidate->rules_.swap(bindings);
        candidate->catalog_.Swap(catalog);
        candidate->dispatch_ = seed.payload_->dispatch;
        const auto restored = candidate->RestoreCheckpoint(branch, error_message);
        if (restored != ErrorCode::SUCCESS) return restored;
        output->swap(candidate);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "历史分支实例准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::CloneForBranch(
        WorldAddress branch_address, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) const {
    if (profile_ == WorldRuntimeProfile::SCALAR) {
        WorldCheckpoint branch;
        const auto code = ExportCheckpointForBranch(branch_address, &branch, error_message);
        return code == ErrorCode::SUCCESS ? CloneForCheckpoint(branch, output, error_message) : code;
    }
    WorldForkSeed seed;
    const auto code = CaptureForkSeed(&seed, error_message);
    return code == ErrorCode::SUCCESS ? CloneForBranch(branch_address, seed, output, error_message) : code;
}

ErrorCode WorldRuntime::CreateFromCheckpointWithCatalog(
        const WorldCheckpoint& checkpoint, const WorldRuntimeCatalogInstallation& supplied,
        std::unique_ptr<WorldRuntime>* output, std::string* error_message) {
    if (!output) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        const auto& installation = supplied.installation;
        if ((installation.profile != WorldRuntimeProfile::SCALAR &&
             installation.profile != WorldRuntimeProfile::RELATIONS) ||
            checkpoint.profile != installation.profile ||
            installation.address != checkpoint.address || installation.time_domain != checkpoint.time_domain ||
            installation.definition_version != checkpoint.definition_version ||
            installation.time_domain_version != checkpoint.time_domain_version ||
            !supplied.dispatch.IsValid() || !installation.in_flight.empty() ||
            (installation.profile == WorldRuntimeProfile::RELATIONS &&
             (!installation.relations || !checkpoint.relations.IsPresent() ||
              *installation.relations != checkpoint.relations.Get()->options)) ||
            (installation.profile == WorldRuntimeProfile::SCALAR &&
             (installation.relations || checkpoint.relations.IsPresent() ||
              supplied.dispatch.value != WorldActionDispatchPolicy::DEFAULT_MATCH)))
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        const auto input_code = CheckCatalogInstallation(supplied);
        if (input_code != ErrorCode::SUCCESS) return input_code;
        const auto validation = CheckCheckpoint(checkpoint, error_message);
        if (validation != ErrorCode::SUCCESS) return validation;
        detail::WorldRuleBindings defaults;
        detail::WorldRuleCatalog catalog;
        catalog.enabled = true;
        catalog.max_entries = supplied.limits.max_entries;
        catalog.max_callbacks = supplied.limits.max_callbacks;
        catalog.max_source_bytes = supplied.limits.max_source_bytes;
        for (const auto& [id, definition] : installation.rules) {
            auto entry = std::make_shared<const RuleDefinition>(definition);
            defaults.emplace(id, entry);
            catalog.entries.emplace(detail::WorldRuleCatalogKey{id, entry->source}, entry);
        }
        for (const auto& historical : supplied.historical) {
            auto entry = std::make_shared<const RuleDefinition>(historical.definition);
            catalog.entries.emplace(detail::WorldRuleCatalogKey{historical.rule_id, entry->source}, entry);
        }
        const auto restored = CreateWithCatalog(checkpoint, defaults, catalog, supplied.dispatch, output, error_message);
        if (error_message && restored == ErrorCode::ERR_WORLD_RULE_NOT_FOUND)
            *error_message = "检查点历史缺少确切规则实现";
        else if (error_message && restored == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION)
            *error_message = "活动行动与目录安装的默认规则来源不符";
        return restored;
    } catch (const std::bad_alloc&) {
        if (error_message) *error_message = "运行时目录冷安装分配失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        if (error_message) *error_message = "运行时目录冷安装准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::CreateFromCheckpoint(
        const WorldCheckpoint& checkpoint, const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output, std::string* error_message) {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    if (installation.address != checkpoint.address || installation.time_domain != checkpoint.time_domain ||
        installation.definition_version != checkpoint.definition_version ||
        installation.time_domain_version != checkpoint.time_domain_version || installation.profile != checkpoint.profile ||
        (checkpoint.profile == WorldRuntimeProfile::RELATIONS &&
         (!installation.relations || !checkpoint.relations.IsPresent() ||
          *installation.relations != checkpoint.relations.Get()->options)) ||
        (checkpoint.profile == WorldRuntimeProfile::SCALAR && installation.relations))
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    const auto validation = CheckCheckpoint(checkpoint, error_message);
    if (validation != ErrorCode::SUCCESS) return validation;
    try {
        std::unique_ptr<WorldRuntime> candidate;
        if (installation.profile == WorldRuntimeProfile::RELATIONS) {
            candidate = std::make_unique<WorldRuntime>(installation.address, installation.time_domain, checkpoint.time,
                installation.definition_version, installation.time_domain_version, *installation.relations);
        } else {
            candidate = std::make_unique<WorldRuntime>(installation.address, installation.time_domain, checkpoint.time,
                installation.definition_version, installation.time_domain_version);
        }
        for (const auto& [id, rule] : installation.rules) {
            const auto registered = candidate->RegisterRuleSet(id, rule);
            if (registered != ErrorCode::SUCCESS) return registered;
        }
        for (const auto& [id,definition]:installation.in_flight) {
            const auto found=checkpoint.active_actions.find(id);
            if (checkpoint.profile!=WorldRuntimeProfile::RELATIONS || found==checkpoint.active_actions.end() ||
                !ValidRuleDefinition(definition,false) || definition.source!=found->second.rule_source)
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            candidate->catalog_.in_flight.emplace(id,std::pair{found->second.request.rule_id,
                std::make_shared<const RuleDefinition>(definition)});
        }
        const auto restored = candidate->RestoreCheckpoint(checkpoint, error_message);
        if (restored != ErrorCode::SUCCESS) return restored;
        output->swap(candidate);
        return ErrorCode::SUCCESS;
    } catch (...) {
        if (error_message != nullptr) *error_message = "独立恢复实例准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldRuntime::PrepareBranchCheckpoint(
        WorldAddress branch_address, WorldCheckpoint& branch, std::string* error_message
    ) {
    if (!branch_address.IsValid() || branch_address.world_id != branch.address.world_id || branch_address == branch.address)
        return ErrorCode::ERR_WORLD_INVALID_ID;
    if (branch.profile == WorldRuntimeProfile::RELATIONS) {
        auto* lineage = branch.branch.Get();
        if (lineage == nullptr || lineage->forks.size() >= kMaxBranchAncestorForks)
            return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        lineage->forks.push_back({branch.address, branch_address, branch.revision, branch.time, branch.time_domain,
            branch.definition_version, branch.time_domain_version, static_cast<u64>(branch.events.size()),
            branch.events.empty() ? PublicationOrigin{} : branch.events.back().origin});
    }
    branch.address = branch_address;
    for (auto& [action_id, action] : branch.actions) {
        (void)action_id;
        action.request.address = branch_address;
    }
    for (auto& [action_id, active] : branch.active_actions) {
        (void)action_id;
        active.request.address = branch_address;
    }
    for (auto& [request_id, cached] : branch.receipts) {
        (void)request_id;
        if (cached.kind != RequestKind::ADVANCE_LONG_ACTION) {
            cached.request.address = branch_address;
        }
    }
    for (WorldEvent& event : branch.events) {
        event.address = branch_address;
    }
    return CheckCheckpoint(branch, error_message);
}

ErrorCode WorldRuntime::RestoreCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message) {
    return RestoreCheckpointImpl(checkpoint, error_message, nullptr);
}

ErrorCode WorldRuntime::RestoreCheckpointImpl(
        const WorldCheckpoint& checkpoint, std::string* error_message,
        std::unique_ptr<WorldRuntime::MigrationProof>* prepared_migration
    ) {
    if (checkpoint.profile != profile_ ||
        (profile_ == WorldRuntimeProfile::RELATIONS &&
         (checkpoint.address != address_ || !checkpoint.relations.IsPresent())))
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    const ErrorCode validation = ValidateCheckpoint(
        checkpoint,
        address_,
        time_domain_,
        GetDefinitionVersion(),
        GetTimeDomainVersion(),
        error_message
    );
    if (validation != ErrorCode::SUCCESS) return validation;

    // 先在锁外复制，之后只交换已经验证的容器，避免失败留下半个恢复状态。
    auto entities = checkpoint.entities;
    auto actions = checkpoint.actions;
    auto active_actions = checkpoint.active_actions;
    auto receipts = checkpoint.receipts;
    auto events = checkpoint.events;
    RelationSection relations(checkpoint.relations);
    BranchOriginSection branch(checkpoint.branch);
    decltype(catalog_.in_flight) released;

    std::lock_guard<std::mutex> lock(mutex_);
    if (address_ != checkpoint.address || time_domain_ != checkpoint.time_domain ||
        definition_version_ != checkpoint.definition_version ||
        time_domain_version_ != checkpoint.time_domain_version) {
        if (error_message != nullptr) *error_message = "检查点目标世界在恢复前已改变";
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    }
    if (binding_generation_ == std::numeric_limits<u64>::max()) {
        return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
    }
    if (profile_ == WorldRuntimeProfile::RELATIONS) {
        if (checkpoint_installed_ || current_revision_ != 0) {
            const auto history = CheckHistoryPreserved(ExportCheckpointLocked(), checkpoint, false, error_message);
            if (history != ErrorCode::SUCCESS) return history;
        }
        if (relations_.Get()->options != checkpoint.relations.Get()->options)
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        for (const auto& [id, active] : active_actions) {
            (void)id;
            const auto resolved = CheckActiveRule(rules_, catalog_, dispatch_, profile_, active);
            if (resolved != ErrorCode::SUCCESS) return resolved;
        }
    }
    if (catalog_.enabled && !CatalogResolvesCheckpoint(catalog_, checkpoint))
        return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
    entities_.swap(entities);
    actions_.swap(actions);
    active_actions_.swap(active_actions);
    for (auto it=catalog_.in_flight.begin();it!=catalog_.in_flight.end();) {
        if (!active_actions_.contains(it->first)) released.insert(catalog_.in_flight.extract(it++));
        else ++it;
    }
    receipts_.swap(receipts);
    events_.swap(events);
    relations_.Swap(relations);
    branch_.Swap(branch);
    current_revision_ = checkpoint.revision;
    current_time_ = checkpoint.time;
    next_identity_ = checkpoint.next_identity;
    next_action_id_ = checkpoint.next_action_id;
    next_event_id_ = checkpoint.next_event_id;
    history_floor_revision_ = checkpoint.history_floor_revision;
    history_floor_action_id_ = checkpoint.history_floor_action_id;
    if (prepared_migration != nullptr) migration_proof_.swap(*prepared_migration);
    else migration_proof_.reset();
    checkpoint_installed_ = true;
    ++binding_generation_;
    ++mutation_seq_;
    ++metrics_.full_checkpoint_checks;
    occ_write_history_ = RecentWriteHistoryTracker<64>{};
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::RestoreCheckpointWithMigration(
        const WorldCheckpoint& source,
        const WorldCheckpointMigration& migration,
        std::string* error_message) {
    if (source.profile != profile_ ||
        (profile_ == WorldRuntimeProfile::RELATIONS &&
         (!source.relations.IsPresent() || source.address != address_)))
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    if (profile_ == WorldRuntimeProfile::RELATIONS) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (source.relations.Get()->options != relations_.Get()->options)
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    }
    if (!migration) {
        if (error_message != nullptr) *error_message = "显式检查点迁移回调不能为空";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }

    const ErrorCode source_validation = ValidateCheckpoint(
        source,
        source.address,
        source.time_domain,
        source.definition_version,
        source.time_domain_version,
        error_message
    );
    if (source_validation != ErrorCode::SUCCESS) return source_validation;

    try {
        WorldCheckpoint migrated;
        const ErrorCode migration_code = migration(
            source,
            &migrated,
            error_message
        );
        if (migration_code != ErrorCode::SUCCESS) return migration_code;
        const auto history = CheckHistoryPreserved(source, migrated, true, error_message);
        if (history != ErrorCode::SUCCESS) return history;
        std::unique_ptr<MigrationProof> prepared;
        if (profile_ == WorldRuntimeProfile::RELATIONS) prepared = std::make_unique<MigrationProof>(source, migrated);
        return RestoreCheckpointImpl(migrated, error_message, profile_ == WorldRuntimeProfile::RELATIONS ? &prepared : nullptr);
    } catch (...) {
        if (error_message != nullptr) *error_message = "显式检查点迁移执行失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

std::optional<ActionRecord> WorldRuntime::GetAction(ActionId action_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = actions_.find(action_id);
    if (it == actions_.end()) return std::nullopt;
    return it->second;
}

std::optional<ActionRecord> WorldRuntime::GetAction(IssuedActionIdentity identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (profile_ != WorldRuntimeProfile::RELATIONS || !identity.IsValid()) return std::nullopt;
    const auto found = actions_.find(identity.value);
    if (found == actions_.end() || found->second.phases.empty() ||
        found->second.phases.front().origin.address != identity.address) return std::nullopt;
    return found->second;
}

std::vector<WorldEvent> WorldRuntime::GetEventsAfter(Revision revision) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<WorldEvent> result;
    if (events_.empty() || events_.back().revision <= revision) {
        return result;
    }
    std::size_t idx = events_.size();
    while (idx > 0 && events_[idx - 1].revision > revision) {
        --idx;
    }
    result.reserve(events_.size() - idx);
    for (std::size_t i = idx; i < events_.size(); ++i) {
        result.push_back(events_[i]);
    }
    return result;
}

ErrorCode WorldRuntime::AdvanceTime(
        WorldTime new_time,
        Revision* out_revision) {
    if (!address_.IsValid()) return ErrorCode::ERR_WORLD_INVALID_ID;
    std::lock_guard<std::mutex> lock(mutex_);
    if (new_time < current_time_) return ErrorCode::ERR_WORLD_TIME_REGRESSION;
    if (new_time == current_time_) {
        if (out_revision != nullptr) *out_revision = current_revision_;
        return ErrorCode::SUCCESS;
    }
    if (!CanAdvanceRevisionLocked()) return ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
    if (!CanAllocateEventIdLocked()) return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;

    const WorldEvent event{
        .event_id = next_event_id_,
        .kind = WorldEventKind::TIME_ADVANCED,
        .address = address_,
        .revision = current_revision_ + 1,
        .time = new_time,
        .action_id = 0,
        .rule_id = 0,
        .mutation_count = 0,
        .origin = OriginForPublication(profile_, address_, time_domain_, definition_version_,
            time_domain_version_, next_event_id_, current_revision_ + 1, new_time, WorldEventKind::TIME_ADVANCED)
    };
    try { events_.push_back(event); }
    catch (...) { return ErrorCode::ERR_WORLD_ALLOCATION_FAILED; }
    current_time_ = new_time;
    ++current_revision_;
    (void)AllocateEventIdLocked();
    checkpoint_installed_ = true;
    ++mutation_seq_;
    ++metrics_.incremental_commits;
    if (out_revision != nullptr) *out_revision = current_revision_;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::SubmitActionWithStateValidator(
        const ActionRequest& input_request,
        const ActionStateValidator& validator,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason) {
    if (out_shared_receipt == nullptr) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    ActionReceipt receipt;
    ActionDeltaCandidate delta;
    bool hit_cached = false;
    ActionReceipt cached;
    const ErrorCode prep_code = PrepareInstantActionDelta(
        input_request, nullptr, &validator, nullptr, receipt, delta, hit_cached, cached);
    if (prep_code != ErrorCode::SUCCESS) {
        if (out_error_reason != nullptr) *out_error_reason = receipt.reason;
        return prep_code;
    }
    if (hit_cached) {
        auto owned = std::make_shared<const ActionReceipt>(cached);
        out_shared_receipt->swap(owned);
        return cached.error_code;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const ErrorCode begin_code = TryBeginActionCommitLocked(
            delta, input_request, RequestKind::SUBMIT_ACTION,
            "请求键已用于内容不同的即时行动", "评估期间世界已产生新的发布修订",
            receipt, hit_cached, cached);
        if (begin_code != ErrorCode::SUCCESS) {
            if (out_error_reason != nullptr) *out_error_reason = receipt.reason;
            return begin_code;
        }
        if (hit_cached) {
            auto owned = std::make_shared<const ActionReceipt>(cached);
            out_shared_receipt->swap(owned);
            return cached.error_code;
        }
        auto owned = std::make_shared<const ActionReceipt>(receipt);
        AdoptActionDeltaLocked(delta);
        out_shared_receipt->swap(owned);
    }
    MaybeAutoCompactHistory();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::SubmitActionWithDeltaValidator(
        const ActionRequest& input_request,
        const ActionDeltaValidator& validator,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason) {
    return SubmitActionWithDeltaValidationScope(input_request, validator, std::nullopt, out_shared_receipt, out_error_reason);
}

ErrorCode WorldRuntime::SubmitActionWithDeltaValidationScope(
        const ActionRequest& input_request,
        const ActionDeltaValidator& validator,
        std::optional<std::span<const PersistentIdentity>> validation_entities,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason,
        core::Value::Array* observations) {
    if (out_shared_receipt == nullptr) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    if (observations) observations->clear();
    const auto sink=observations?std::make_shared<core::Value::Array>():nullptr;
    ActionReceipt receipt;
    ActionDeltaCandidate delta;
    bool hit_cached = false;
    ActionReceipt cached;
    const ErrorCode prep_code = PrepareInstantActionDelta(
        input_request, nullptr, nullptr, &validator, receipt, delta, hit_cached, cached, validation_entities,sink);
    if (prep_code != ErrorCode::SUCCESS) {
        if (out_error_reason != nullptr) *out_error_reason = receipt.reason;
        return prep_code;
    }
    if (hit_cached) {
        auto owned = std::make_shared<const ActionReceipt>(cached);
        out_shared_receipt->swap(owned);
        return cached.error_code;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const ErrorCode begin_code = TryBeginActionCommitLocked(
            delta, input_request, RequestKind::SUBMIT_ACTION,
            "请求键已用于内容不同的即时行动", "评估期间世界已产生新的发布修订",
            receipt, hit_cached, cached);
        if (begin_code != ErrorCode::SUCCESS) {
            if (out_error_reason != nullptr) *out_error_reason = receipt.reason;
            return begin_code;
        }
        if (hit_cached) {
            auto owned = std::make_shared<const ActionReceipt>(cached);
            out_shared_receipt->swap(owned);
            return cached.error_code;
        }
        auto owned = std::make_shared<const ActionReceipt>(receipt);
        AdoptActionDeltaLocked(delta);
        if (sink && receipt.state==ActionState::COMPLETED) observations->swap(*sink);
        out_shared_receipt->swap(owned);
    }
    MaybeAutoCompactHistory();
    return ErrorCode::SUCCESS;
}

void WorldRuntime::MaybeAutoCompactHistory() {
    Revision target_floor = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!history_policy_.auto_compact) return;
        if (actions_.size() <= history_policy_.max_retained_actions &&
            events_.size() <= history_policy_.max_retained_events) {
            return;
        }
        if (current_revision_ <= history_policy_.min_retained_revisions) return;
        target_floor = current_revision_ - history_policy_.min_retained_revisions;
    }
    static_cast<void>(CompactHistoryBefore(target_floor));
}

ActionReceipt WorldRuntime::SubmitScopedAction(
        const ActionRequest& input_request,
        const ActionScope& scope
    ) {
    return SubmitActionImpl(input_request, &scope);
}

ActionReceipt WorldRuntime::StartScopedLongAction(
        const ActionRequest& input_request,
        const ActionScope& scope
    ) {
    return StartLongActionImpl(input_request, &scope);
}

ActionReceipt WorldRuntime::AdvanceLongAction(
        ActionId action_id,
        ActionState requested_state,
        std::optional<WorldTime> requested_time,
        u64 request_id) {
    return AdvanceLongActionImpl(action_id, requested_state, nullptr, requested_time, request_id);
}

ActionReceipt WorldRuntime::AdvanceScopedLongAction(
        ActionId action_id,
        ActionState requested_state,
        const ActionScope& scope,
        std::optional<WorldTime> requested_time,
        u64 request_id) {
    return AdvanceLongActionImpl(action_id, requested_state, &scope, requested_time, request_id);
}

std::vector<ActiveLongAction> WorldRuntime::ActiveActions() const {
    std::lock_guard guard(mutex_);
    std::vector<ActiveLongAction> result;
    result.reserve(active_actions_.size());
    for (const auto& [_,action]:active_actions_) result.push_back(action);
    return result;
}

std::optional<ActiveLongAction> WorldRuntime::GetActiveLongAction(ActionId action_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = active_actions_.find(action_id);
    if (it == active_actions_.end()) return std::nullopt;
    return it->second;
}

ErrorCode WorldRuntime::RunAtomicEvolution(
        const EvolutionStepCallback& step_fn,
        const EvolutionStateValidator& state_validator,
        std::string* error_message) {
    if (!step_fn) return ErrorCode::ERR_WORLD_ACTION_INVALID;
    struct RollbackMark {
        u64 binding_generation = 0;
        u64 mutation_seq = 0;
        Revision revision = 0;
        WorldTime time = 0;
        u64 next_identity = 1;
        ActionId next_action_id = 1;
        EventId next_event_id = 1;
        bool checkpoint_installed = false;
        std::size_t events_size = 0;
        std::size_t receipts_size = 0;
        std::map<PersistentIdentity, EntityState> entities;
        RelationSection relations;
        std::map<ActionId, ActiveLongAction> active_actions;
        std::map<ActionId, ActionRecord> active_action_records;
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy dispatch;
        RecentWriteHistoryTracker<64> occ_write_history{};
    };

    RollbackMark mark;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        mark.binding_generation = binding_generation_;
        mark.mutation_seq = mutation_seq_;
        mark.revision = current_revision_;
        mark.time = current_time_;
        mark.next_identity = next_identity_;
        mark.next_action_id = next_action_id_;
        mark.next_event_id = next_event_id_;
        mark.checkpoint_installed = checkpoint_installed_;
        mark.events_size = events_.size();
        mark.receipts_size = receipts_.size();
        mark.entities = entities_;
        mark.relations = relations_;
        mark.active_actions = active_actions_;
        for (const auto& [aid, active] : active_actions_) {
            (void)active;
            if (const auto ait = actions_.find(aid); ait != actions_.end()) {
                mark.active_action_records.emplace(aid, ait->second);
            }
        }
        mark.rules = rules_;
        mark.catalog = catalog_;
        mark.dispatch = dispatch_;
        mark.occ_write_history = occ_write_history_;
    } catch (const std::bad_alloc&) {
        if (error_message) *error_message = "演化事务快照分配失败";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        if (error_message) *error_message = "演化事务初始化失败";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }

    auto rollback_locked = [&]() noexcept {
        try {
            if (events_.size() > mark.events_size) {
                events_.resize(mark.events_size);
            }
            if (mark.next_action_id > 0) {
                actions_.erase(actions_.lower_bound(mark.next_action_id), actions_.end());
            }
            for (const auto& [aid, rec] : mark.active_action_records) {
                actions_[aid] = rec;
            }
            if (receipts_.size() != mark.receipts_size && mark.next_action_id > 0) {
                for (auto it = receipts_.begin(); it != receipts_.end(); ) {
                    if (it->second.receipt.action_id >= mark.next_action_id) it = receipts_.erase(it);
                    else ++it;
                }
            }
            entities_.swap(mark.entities);
            relations_.Swap(mark.relations);
            active_actions_.swap(mark.active_actions);
            rules_.swap(mark.rules);
            catalog_.Swap(mark.catalog);
            dispatch_ = mark.dispatch;
            occ_write_history_ = mark.occ_write_history;
            binding_generation_ = mark.binding_generation;
            mutation_seq_ = mark.mutation_seq;
            current_revision_ = mark.revision;
            current_time_ = mark.time;
            next_identity_ = mark.next_identity;
            next_action_id_ = mark.next_action_id;
            next_event_id_ = mark.next_event_id;
            checkpoint_installed_ = mark.checkpoint_installed;
            partition_sync_generation_ = 0;
            entity_partitions_.clear();
            partitions_.clear();
            partition_write_revisions_.clear();
            entity_write_revisions_.clear();
            field_write_revisions_.clear();
        } catch (...) {}
    };
    const auto rollback = [&]() {
        std::lock_guard<std::mutex> lock(mutex_);
        rollback_locked();
    };

    try {
        ErrorCode code = step_fn(*this, error_message);
        if (code != ErrorCode::SUCCESS) {
            rollback();
            return code;
        }
        WorldSnapshot post_snap;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (rules_ != mark.rules || dispatch_ != mark.dispatch) {
                if (error_message) *error_message = "演化推进修改了锁定的规则绑定";
                rollback_locked();
                return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            }
            post_snap = SnapshotLocked();
        }
        if (state_validator) {
            code = state_validator(post_snap, error_message);
            if (code != ErrorCode::SUCCESS) {
                rollback();
                return code;
            }
        }
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        rollback();
        if (error_message) *error_message = "演化事务执行内存不足";
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        rollback();
        if (error_message) *error_message = "演化事务执行抛出异常";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
}

bool WorldRuntime::HasActiveRuleLocked(RuleId rule_id) const noexcept {
    if (profile_ != WorldRuntimeProfile::RELATIONS) return false;
    for (const auto& [id, active] : active_actions_) {
        (void)id; if (active.request.rule_id == rule_id) return true;
    }
    return false;
}

void WorldRuntime::CaptureActionSnapshotLocked(
        const RuleDefinition& definition,
        const ActionRequest& request,
        const ActionScope* scope,
        const ActiveLongAction* active,
        WorldTime eval_time,
        ActionSnapshot& snapshot,
        WorldRuntime::ActionDeltaCandidate& delta,
        std::map<PersistentIdentity, EntityState>& relation_extra_entities,
        std::optional<WorldCheckpoint>& postcondition_base
    ) const {
    const bool use_scoped =
        (definition.snapshot_scope == ActionSnapshotScope::ACCESSED_PARTITIONS) ||
        (scope != nullptr) ||
        static_cast<bool>(definition.read_entity_scope);
    snapshot.address = address_;
    snapshot.time_domain = time_domain_;
    snapshot.revision = current_revision_;
    snapshot.time = eval_time;
    snapshot.profile = profile_;
    snapshot.relations = relations_;
    snapshot.branch = branch_;
    snapshot.request = request;
    snapshot.next_identity = next_identity_;
    if (definition.reads_commitments) {
        for (const auto& [id,running]:active_actions_) {
            if (active && id==active->action_id) continue;
            snapshot.committed_entities.insert(running.request.actor);
            if (running.request.target.IsValid()) snapshot.committed_entities.insert(running.request.target);
            for (const auto& change:running.reservations) snapshot.committed_entities.insert(change.entity);
        }
    }
    if (active) {
        snapshot.started_time=active->started_time;
        snapshot.reservations=active->reservations;
    }

    delta.base_revision = current_revision_;
    delta.base_time = current_time_;
    delta.base_mutation_seq = mutation_seq_;
    delta.base_binding_generation = binding_generation_;
    delta.base_definition_version = definition_version_;
    delta.base_time_domain_version = time_domain_version_;
    delta.base_next_identity = next_identity_;
    delta.next_identity = next_identity_;
    delta.base_next_action_id = next_action_id_;
    delta.base_next_event_id = next_event_id_;
    delta.used_rule_entity_filter = !use_scoped && definition.entity_filter && definition.companions.empty() &&
        definition.reactions.empty() && (definition.checks_use_delta ||
            (definition.preconditions.empty() && definition.postconditions.empty())) &&
        (!definition.can_filter_entities || definition.can_filter_entities());
    delta.used_full_world_snapshot = !use_scoped && !delta.used_rule_entity_filter;

    if (!use_scoped) {
        if (delta.used_rule_entity_filter) {
            CopyFilteredEntitiesLocked(*definition.entity_filter, snapshot.entities);
            const auto add = [&](PersistentIdentity id) {
                if (const auto it = entities_.find(id); it != entities_.end())
                    snapshot.entities.try_emplace(id, it->second);
            };
            add(request.actor);
            add(request.target);
            if (active) for (const auto& reservation : active->reservations) add(reservation.entity);
        } else {
            snapshot.entities = entities_;
        }
        if (!definition.postconditions.empty() && definition.postcondition_needs_full_history) {
            postcondition_base.emplace(ExportCheckpointLocked());
        }
    } else {
        EnsurePartitionIndexSyncedLocked();
        const auto include_entity = [&](PersistentIdentity eid) {
            if (!eid.IsValid()) return;
            if (snapshot.entities.find(eid) != snapshot.entities.end()) return;
            if (const auto it = entities_.find(eid); it != entities_.end()) {
                snapshot.entities.emplace(eid, it->second);
            }
        };
        const auto include_partition = [&](PartitionId pid) {
            if (pid == 0) return;
            const auto chunk = FindPartitionLocked(pid);
            if (!chunk) return;
            chunk->ForEachEntity([&](const EntityState& ent) {
                snapshot.entities.try_emplace(ent.identity, ent);
            });
        };
        const bool include_actor_target = (scope == nullptr) || scope->include_actor_and_target;
        if (include_actor_target) {
            include_entity(request.actor);
            if (request.target.IsValid()) include_entity(request.target);
        }
        for (const PartitionId pid : definition.read_partitions) {
            include_partition(pid);
        }
        if (scope != nullptr) {
            for (const PartitionId pid : scope->partitions) include_partition(pid);
            for (const PersistentIdentity eid : scope->entities) include_entity(eid);
        }
        if (definition.read_entity_scope) {
            std::vector<PersistentIdentity> scoped_entities;
            definition.read_entity_scope(request, scoped_entities);
            for (const PersistentIdentity eid : scoped_entities) {
                include_entity(eid);
            }
        }
        if (active != nullptr) {
            for (const StateMutation& res : active->reservations) include_entity(res.entity);
        }
        if (profile_ == WorldRuntimeProfile::RELATIONS && relations_.IsPresent()) {
            for (const auto& [rid, fact] : relations_.Get()->facts) {
                (void)rid;
                for (const auto& ep : fact.spec.endpoints) {
                    if (snapshot.entities.find(ep.entity) == snapshot.entities.end() &&
                        relation_extra_entities.find(ep.entity) == relation_extra_entities.end()) {
                        if (const auto eit = entities_.find(ep.entity); eit != entities_.end()) {
                            relation_extra_entities.emplace(ep.entity, eit->second);
                        }
                    }
                }
            }
        }
    }
    delta.copied_entities_for_snapshot = snapshot.entities.size();
}

ErrorCode WorldRuntime::EvaluatePostconditionsForDelta(
        const RuleDefinition& definition,
        ActionSnapshot& before_snapshot,
        std::optional<WorldCheckpoint>& postcondition_base,
        const WorldRuntime::ActionDeltaCandidate& delta,
        std::string* error_message,
        std::map<PersistentIdentity, EntityState>* validation_rows
    ) {
    const auto apply_rows = [&delta](auto& rows) {
        for (const auto& [pid, ent] : delta.created_entities) {
            (void)pid;
            rows.insert_or_assign(ent.identity, ent);
        }
        for (const auto& [id, ent] : delta.updated_entities) rows.insert_or_assign(id, ent);
    };
    if (definition.postconditions.empty()) {
        if (validation_rows) apply_rows(*validation_rows);
        return ErrorCode::SUCCESS;
    }
    std::optional<ActionSnapshot> delta_before;
    if (definition.checks_use_delta && !postcondition_base) {
        // The evaluator has finished. Transfer only this invocation's private snapshot nodes.
        auto& selected = delta_before.emplace();
        selected.address = before_snapshot.address;
        selected.time_domain = before_snapshot.time_domain;
        selected.revision = before_snapshot.revision;
        selected.time = before_snapshot.time;
        selected.profile = before_snapshot.profile;
        selected.relations.Swap(before_snapshot.relations);
        selected.branch.Swap(before_snapshot.branch);
        selected.request = before_snapshot.request;
        selected.next_identity = before_snapshot.next_identity;
        const auto add = [&](PersistentIdentity id) {
            if (auto node = before_snapshot.entities.extract(id); !node.empty())
                selected.entities.insert(std::move(node));
        };
        add(before_snapshot.request.actor);
        add(before_snapshot.request.target);
        for (const auto& [id, entity] : delta.updated_entities) { (void)entity; add(id); }
        for (const auto& [partition, entity] : delta.created_entities) { (void)partition; add(entity.identity); }
    }
    const auto& checked_before = delta_before ? *delta_before : before_snapshot;
    WorldCheckpoint scratch;
    auto& candidate = postcondition_base ? *postcondition_base : scratch;
    if (!postcondition_base) {
        candidate.profile = before_snapshot.profile;
        candidate.schema_version = before_snapshot.profile == WorldRuntimeProfile::SCALAR
            ? kWorldCheckpointSchemaVersion : kRelationsWorldCheckpointSchemaVersion;
        candidate.address = before_snapshot.address;
        candidate.time_domain = before_snapshot.time_domain;
        candidate.definition_version = delta.base_definition_version;
        candidate.time_domain_version = delta.base_time_domain_version;
        if (delta_before) {
            for (const auto& [id, entity] : checked_before.entities)
                if (!delta.updated_entities.contains(id)) candidate.entities.emplace(id, entity);
        } else {
            candidate.entities = checked_before.entities;
        }
        if (!delta.update_relations) candidate.relations = checked_before.relations;
        candidate.branch = checked_before.branch;
        candidate.next_identity = delta.base_next_identity;
    }
    apply_rows(candidate.entities);
    candidate.revision = delta.new_revision;
    candidate.time = delta.new_time;
    candidate.next_identity = delta.next_identity;
    candidate.next_action_id = delta.next_action_id;
    candidate.next_event_id = delta.next_event_id;
    if (delta.update_relations) {
        candidate.relations = delta.next_relations;
    }
    if (delta.action_record.has_value()) {
        candidate.actions[delta.action_id] = *delta.action_record;
    }
    if (delta.erase_active_action) {
        candidate.active_actions.erase(delta.action_id);
    } else if (delta.active_action.has_value()) {
        candidate.active_actions[delta.action_id] = *delta.active_action;
    }
    if (delta.cached_receipt.has_value()) {
        candidate.receipts[delta.cached_receipt->request.request_id] = *delta.cached_receipt;
    }
    for (const auto& ev : delta.created_events) {
        candidate.events.push_back(ev);
    }
    candidate.events.push_back(delta.committed_event);
    const auto code = CheckRuleOutcome(definition, checked_before, candidate, error_message);
    if (delta_before) {
        before_snapshot.relations.Swap(delta_before->relations);
        before_snapshot.branch.Swap(delta_before->branch);
        before_snapshot.entities.merge(delta_before->entities);
    }
    if (code == ErrorCode::SUCCESS && validation_rows) {
        // Reuse the checked rows, keeping the publication delta isolated from mutable validators.
        if (delta_before) {
            for (auto& [id, entity] : candidate.entities)
                validation_rows->insert_or_assign(id, std::move(entity));
        } else {
            apply_rows(*validation_rows);
        }
    }
    return code;
}

ErrorCode WorldRuntime::TryBeginActionCommitLocked(
        WorldRuntime::ActionDeltaCandidate& delta,
        const ActionRequest& request_key,
        RequestKind kind,
        const char* conflict_reason,
        const char* stale_reason,
        ActionReceipt& receipt,
        bool& hit_cached,
        ActionReceipt& cached_out
    ) {
    hit_cached = false;
    if (request_key.request_id != 0) {
        bool conflict = false;
        if (TryGetCachedReceiptLocked(request_key.request_id, kind, request_key, &cached_out, &conflict)) {
            if (conflict) {
                receipt.error_code = ErrorCode::ERR_WORLD_REQUEST_CONFLICT;
                receipt.reason = conflict_reason;
                return receipt.error_code;
            }
            hit_cached = true;
            return ErrorCode::SUCCESS;
        }
    }
    if (binding_generation_ != delta.base_binding_generation || mutation_seq_ != delta.base_mutation_seq) {
        receipt.error_code = ErrorCode::ERR_WORLD_STALE_REVISION;
        receipt.reason = stale_reason;
        return receipt.error_code;
    }
    if (kind == RequestKind::ADVANCE_LONG_ACTION) {
        const auto active_it = active_actions_.find(delta.action_id);
        if (active_it == active_actions_.end() || active_it->second.state != delta.expected_active_state) {
            receipt.error_code = ErrorCode::ERR_WORLD_STALE_REVISION;
            receipt.reason = stale_reason;
            return receipt.error_code;
        }
    }
    const ErrorCode prep_code = PrepareActionAdoptionLocked(delta, &receipt.reason);
    if (prep_code != ErrorCode::SUCCESS) {
        receipt.error_code = prep_code;
        return prep_code;
    }
    return ErrorCode::SUCCESS;
}

ActionReceipt WorldRuntime::CommitActionDeltaImpl(
        WorldRuntime::ActionDeltaCandidate& delta,
        const ActionRequest& request_key,
        RequestKind kind,
        const char* conflict_reason,
        const char* stale_reason,
        ActionReceipt& receipt
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    bool hit_cached = false;
    ActionReceipt cached;
    if (TryBeginActionCommitLocked(
            delta, request_key, kind, conflict_reason, stale_reason,
            receipt, hit_cached, cached) != ErrorCode::SUCCESS) {
        return ActionReceipt(receipt);
    }
    if (hit_cached) {
        return ActionReceipt(cached);
    }
    NormalReturnAdoption guard(*this, delta);
    return ActionReceipt(receipt);
}

ErrorCode WorldRuntime::PrepareInstantActionDelta(
        const ActionRequest& request,
        const ActionScope* scope,
        const ActionStateValidator* state_validator,
        const ActionDeltaValidator* delta_validator,
        ActionReceipt& receipt,
        WorldRuntime::ActionDeltaCandidate& delta,
        bool& hit_cached,
        ActionReceipt& cached_out,
        std::optional<std::span<const PersistentIdentity>> validation_entities,
        const std::shared_ptr<core::Value::Array>& observations,
        const std::shared_ptr<const DriverInput>& driver
    ) {
    hit_cached = false;
    if (!address_.IsValid() || request.address != address_) {
        receipt.error_code = ErrorCode::ERR_WORLD_INVALID_ID;
        return receipt.error_code;
    }
    if ((!request.actor.IsValid() && !request.WorldOrigin()) || request.rule_id == 0 ||
        request.action_id != 0 || request.requested_state != ActionState::PROPOSED) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        return receipt.error_code;
    }

    ActionSnapshot snapshot;
    std::map<PersistentIdentity, EntityState> relation_extra_entities;
    std::optional<WorldCheckpoint> postcondition_base;
    std::optional<std::map<PersistentIdentity, EntityState>> validation_base_entities;
    std::optional<RuleDefinition> definition;
    detail::WorldRuleEntry retained_definition;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request.request_id != 0) {
            bool conflict = false;
            if (TryGetCachedReceiptLocked(
                    request.request_id, RequestKind::SUBMIT_ACTION, request, &cached_out, &conflict)) {
                if (conflict) {
                    receipt.error_code = ErrorCode::ERR_WORLD_REQUEST_CONFLICT;
                    receipt.reason = "请求键已用于内容不同的即时行动";
                    return receipt.error_code;
                }
                hit_cached = true;
                return ErrorCode::SUCCESS;
            }
        }
        if (request.expected_revision != 0 && request.expected_revision != current_revision_) {
            receipt.error_code = ErrorCode::ERR_WORLD_STALE_REVISION;
            return receipt.error_code;
        }
        if (request.WorldOrigin()) {
            const auto selected=rules_.find(request.rule_id);
            if (selected==rules_.end() || !selected->second->allow_world_origin) {
                receipt.error_code=ErrorCode::ERR_WORLD_ACTION_INVALID;
                receipt.reason="当前法则不接受世界自主触发";
                return receipt.error_code;
            }
        }
        if ((request.actor.IsValid() && entities_.find(request.actor) == entities_.end()) ||
            (request.target.IsValid() && entities_.find(request.target) == entities_.end())) {
            receipt.error_code = ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
            return receipt.error_code;
        }
        if (request.at_time.has_value() && request.at_time.value() < current_time_) {
            receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
            return receipt.error_code;
        }
        const auto rule_it = rules_.find(request.rule_id);
        if (rule_it == rules_.end()) {
            receipt.error_code = ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
            return receipt.error_code;
        }
        if (static_cast<bool>(driver)!=rule_it->second->driver_input ||
            (driver && driver->source!=rule_it->second->source)) {
            receipt.error_code=ErrorCode::ERR_WORLD_ACTION_INVALID;
            receipt.reason="提交来源与法则声明不一致";
            return receipt.error_code;
        }
        if (driver && driver->revision!=current_revision_) {
            receipt.error_code=ErrorCode::ERR_WORLD_STALE_REVISION;
            return receipt.error_code;
        }
        retained_definition = rule_it->second;
        CaptureActionSnapshotLocked(
            *retained_definition, request, scope, nullptr,
            request.at_time.value_or(current_time_), snapshot, delta,
            relation_extra_entities, postcondition_base);
        if (validation_entities && delta.used_rule_entity_filter) {
            for (const auto id : *validation_entities) {
                if (const auto it = entities_.find(id); it != entities_.end())
                    snapshot.entities.try_emplace(id, it->second);
            }
            delta.copied_entities_for_snapshot = snapshot.entities.size();
        } else if ((state_validator != nullptr || delta_validator != nullptr) && !delta.used_full_world_snapshot) {
            validation_base_entities.emplace(entities_);
        }
    }

    snapshot.observations=observations;
    snapshot.driver_input=driver;
    definition.emplace(*retained_definition);
    RuleEvaluationTrace trace;
    EvaluateRule(*definition, snapshot, delta.base_next_action_id,
        &relation_extra_entities, trace, delta.updated_entities);
    if (trace.error_code != ErrorCode::SUCCESS) {
        receipt.error_code = trace.error_code;
        receipt.reason = std::move(trace.reason);
        return receipt.error_code;
    }
    const auto& evaluation = trace.evaluation;

    if (!IsPublishedInstantActionState(evaluation.state)) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "规则评估器必须返回准备、进行、完成或明确终态";
        return receipt.error_code;
    }
    if ((evaluation.state == ActionState::REJECTED ||
         evaluation.state == ActionState::FAILED ||
         evaluation.state == ActionState::EXPIRED) &&
        (!evaluation.mutations.empty() || !evaluation.created_entities.empty())) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "拒绝、失败或过期的行动不能携带状态效果";
        return receipt.error_code;
    }
    if (!evaluation.reservation_mutations.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "即时行动不能携带资源预约效果";
        return receipt.error_code;
    }
    if (!FitsU32(evaluation.mutations.size())) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "即时行动效果数量超出事件记录范围";
        return receipt.error_code;
    }
    if (evaluation.resulting_time.has_value() && evaluation.resulting_time.value() < snapshot.time) {
        receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
        receipt.reason = "行动结果时间早于其评估时间";
        return receipt.error_code;
    }
    for (const StateMutation& m : evaluation.mutations) {
        delta.written_fields.emplace(m.entity, m.field_id);
    }

    receipt.error_code = PrepareActionDeltaPublication(
        delta, snapshot, relation_extra_entities, nullptr, nullptr, request, request,
        RequestKind::SUBMIT_ACTION, evaluation, trace, evaluation.mutations.size(),
        evaluation.resulting_time.value_or(snapshot.time), &receipt);
    if (receipt.error_code != ErrorCode::SUCCESS) return receipt.error_code;
    auto& validation_rows = validation_base_entities ? *validation_base_entities : snapshot.entities;
    const bool validate = state_validator != nullptr || delta_validator != nullptr;
    receipt.error_code = EvaluatePostconditionsForDelta(
        *definition, snapshot, postcondition_base, delta, &receipt.reason, validate ? &validation_rows : nullptr);
    if (receipt.error_code != ErrorCode::SUCCESS) return receipt.error_code;

    if (validate) {
        WorldCheckpoint state_view;
        state_view.profile = snapshot.profile;
        state_view.schema_version = snapshot.profile == WorldRuntimeProfile::SCALAR
            ? kWorldCheckpointSchemaVersion : kRelationsWorldCheckpointSchemaVersion;
        state_view.address = snapshot.address;
        state_view.time_domain = snapshot.time_domain;
        state_view.definition_version = delta.base_definition_version;
        state_view.time_domain_version = delta.base_time_domain_version;
        state_view.revision = delta.new_revision;
        state_view.time = delta.new_time;
        state_view.next_identity = delta.next_identity;
        state_view.next_action_id = delta.next_action_id;
        state_view.next_event_id = delta.next_event_id;
        state_view.entities.swap(validation_rows);
        std::vector<PersistentIdentity> touched;
        if (delta_validator != nullptr) {
            touched.reserve(delta.created_entities.size() + delta.updated_entities.size());
            for (const auto& [pid, ent] : delta.created_entities) { (void)pid; touched.push_back(ent.identity); }
            for (const auto& [id, ent] : delta.updated_entities) { (void)ent; touched.push_back(id); }
        }
        if (delta.update_relations) state_view.relations = delta.next_relations;
        else state_view.relations = std::move(snapshot.relations);
        state_view.branch.Swap(snapshot.branch);
        if (state_validator != nullptr) {
            receipt.error_code = (*state_validator)(state_view, &receipt.reason);
        } else {
            receipt.error_code = (*delta_validator)(state_view, touched, &receipt.reason);
        }
        if (receipt.error_code != ErrorCode::SUCCESS) return receipt.error_code;
    }
    return ErrorCode::SUCCESS;
}

ActionReceipt WorldRuntime::SubmitActionImpl(
        const ActionRequest& input_request,
        const ActionScope* scope,
        const std::shared_ptr<const DriverInput>& driver
    ) {
    ActionReceipt receipt;
    ActionDeltaCandidate delta;
    bool hit_cached = false;
    ActionReceipt cached;
    if (PrepareInstantActionDelta(
            input_request, scope, nullptr, nullptr, receipt, delta, hit_cached, cached, std::nullopt, {}, driver) != ErrorCode::SUCCESS) {
        return ActionReceipt(receipt);
    }
    if (hit_cached) {
        return ActionReceipt(cached);
    }
    ActionReceipt committed = CommitActionDeltaImpl(
        delta, input_request, RequestKind::SUBMIT_ACTION,
        "请求键已用于内容不同的即时行动", "评估期间世界已产生新的发布修订", receipt);
    MaybeAutoCompactHistory();
    return committed;
}

ActionReceipt WorldRuntime::StartLongActionImpl(
        const ActionRequest& input_request,
        const ActionScope* scope
    ) {
    ActionReceipt receipt;
    if (!address_.IsValid() || input_request.address != address_) {
        receipt.error_code = ErrorCode::ERR_WORLD_INVALID_ID;
        return ActionReceipt(receipt);
    }
    if (!input_request.actor.IsValid() || input_request.rule_id == 0 || input_request.action_id != 0) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        return ActionReceipt(receipt);
    }
    ActionRequest request = input_request;
    if (request.requested_state != ActionState::PREPARED &&
        request.requested_state != ActionState::RUNNING &&
        request.requested_state != ActionState::WAITING) {
        request.requested_state = ActionState::PREPARED;
    }
    const ActionRequest request_key = request;

    ActionSnapshot snapshot;
    ActionDeltaCandidate delta;
    std::map<PersistentIdentity, EntityState> relation_extra_entities;
    std::optional<WorldCheckpoint> postcondition_base;
    std::optional<RuleDefinition> definition;
    detail::WorldRuleEntry retained_definition;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request.request_id != 0) {
            ActionReceipt cached;
            bool conflict = false;
            if (TryGetCachedReceiptLocked(
                    request.request_id, RequestKind::START_LONG_ACTION, request_key, &cached, &conflict)) {
                if (conflict) {
                    receipt.error_code = ErrorCode::ERR_WORLD_REQUEST_CONFLICT;
                    receipt.reason = "请求键已用于内容不同的长行动启动";
                    return ActionReceipt(receipt);
                }
                return ActionReceipt(cached);
            }
        }
        if (request.expected_revision != 0 && request.expected_revision != current_revision_) {
            receipt.error_code = ErrorCode::ERR_WORLD_STALE_REVISION;
            return ActionReceipt(receipt);
        }
        if (entities_.find(request.actor) == entities_.end() ||
            (request.target.IsValid() && entities_.find(request.target) == entities_.end())) {
            receipt.error_code = ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
            return ActionReceipt(receipt);
        }
        if (request.at_time.has_value() && request.at_time.value() < current_time_) {
            receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
            return ActionReceipt(receipt);
        }
        const auto rule_it = rules_.find(request.rule_id);
        if (rule_it == rules_.end()) {
            receipt.error_code = ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
            return ActionReceipt(receipt);
        }
        retained_definition = rule_it->second;
        CaptureActionSnapshotLocked(
            *retained_definition, request, scope, nullptr,
            request.at_time.value_or(current_time_), snapshot, delta,
            relation_extra_entities, postcondition_base);
    }

    definition.emplace(*retained_definition);
    RuleEvaluationTrace trace;
    EvaluateRule(*definition, snapshot, delta.base_next_action_id,
        &relation_extra_entities, trace, delta.updated_entities);
    if (trace.error_code != ErrorCode::SUCCESS) {
        receipt.error_code = trace.error_code;
        receipt.reason = std::move(trace.reason);
        return ActionReceipt(receipt);
    }
    const auto& evaluation = trace.evaluation;
    if (evaluation.state != ActionState::PREPARED &&
        evaluation.state != ActionState::RUNNING &&
        evaluation.state != ActionState::WAITING) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        receipt.reason = "长行动启动阶段必须返回 Prepared、Running 或 Waiting";
        return ActionReceipt(receipt);
    }
    std::string reservation_error = std::string(0, '\0');
    const ErrorCode reservation_code = ValidateReservations(
        evaluation.reservation_mutations, &reservation_error);
    if (reservation_code != ErrorCode::SUCCESS) {
        receipt.error_code = reservation_code;
        receipt.reason = std::move(reservation_error);
        return ActionReceipt(receipt);
    }
    if (evaluation.resulting_time.has_value() && evaluation.resulting_time.value() < snapshot.time) {
        receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
        receipt.reason = "长行动启动结果时间早于评估时间";
        return ActionReceipt(receipt);
    }
    if (!FitsU32(evaluation.mutations.size()) || !FitsU32(evaluation.reservation_mutations.size()) ||
        evaluation.mutations.size() > std::numeric_limits<u32>::max() - evaluation.reservation_mutations.size() ||
        trace.primary_mutation_count > evaluation.mutations.size()) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "长行动启动效果数量超出事件记录范围";
        return ActionReceipt(receipt);
    }
    const std::size_t total_mutations = evaluation.mutations.size() + evaluation.reservation_mutations.size();
    for (const StateMutation& m : evaluation.mutations) delta.written_fields.emplace(m.entity, m.field_id);
    for (const StateMutation& m : evaluation.reservation_mutations) delta.written_fields.emplace(m.entity, m.field_id);

    receipt.error_code = PrepareActionDeltaPublication(
        delta, snapshot, relation_extra_entities, nullptr, nullptr, request, request_key,
        RequestKind::START_LONG_ACTION, evaluation, trace, total_mutations,
        evaluation.resulting_time.value_or(snapshot.time), &receipt);
    if (receipt.error_code != ErrorCode::SUCCESS) return ActionReceipt(receipt);
    receipt.error_code = EvaluatePostconditionsForDelta(
        *definition, snapshot, postcondition_base, delta, &receipt.reason);
    if (receipt.error_code != ErrorCode::SUCCESS) return ActionReceipt(receipt);

    return CommitActionDeltaImpl(
        delta, request_key, RequestKind::START_LONG_ACTION,
        "请求键已用于内容不同的长行动启动", "长行动评估期间世界已产生新的发布修订", receipt);
}

ActionReceipt WorldRuntime::AdvanceLongActionImpl(
        ActionId action_id,
        ActionState requested_state,
        const ActionScope* scope,
        std::optional<WorldTime> requested_time,
        u64 request_id
    ) {
    ActionReceipt receipt;
    if (!IsLongActionPhaseState(requested_state)) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        receipt.reason = "长行动推进目标状态无效";
        return ActionReceipt(receipt);
    }

    ActiveLongAction active;
    ActionRecord existing_action;
    std::optional<RuleDefinition> definition;
    detail::WorldRuleEntry retained_definition;
    ActionSnapshot snapshot;
    ActionDeltaCandidate delta;
    std::map<PersistentIdentity, EntityState> relation_extra_entities;
    std::optional<WorldCheckpoint> postcondition_base;
    ActionRequest phase_request;
    ActionRequest request_key;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request_id != 0) {
            request_key.request_id = request_id;
            request_key.action_id = action_id;
            request_key.requested_state = requested_state;
            request_key.at_time = requested_time;
            ActionReceipt cached;
            bool conflict = false;
            if (TryGetCachedReceiptLocked(
                    request_id, RequestKind::ADVANCE_LONG_ACTION, request_key, &cached, &conflict)) {
                if (conflict) {
                    receipt.error_code = ErrorCode::ERR_WORLD_REQUEST_CONFLICT;
                    receipt.reason = "请求键已用于内容不同的长行动阶段推进";
                    return ActionReceipt(receipt);
                }
                return ActionReceipt(cached);
            }
        }
        const auto active_it = active_actions_.find(action_id);
        if (active_it == active_actions_.end()) {
            receipt.error_code = ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
            return ActionReceipt(receipt);
        }
        active = active_it->second;
        if (!IsAllowedTransition(active.state, requested_state)) {
            receipt.error_code = ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
            receipt.reason = "长行动不能从当前阶段转移到目标阶段";
            return ActionReceipt(receipt);
        }
        const auto resolved = CheckActiveRule(rules_, catalog_, dispatch_, profile_, active);
        if (resolved != ErrorCode::SUCCESS) {
            receipt.error_code = resolved;
            return ActionReceipt(receipt);
        }
        retained_definition = *FindActiveRule(rules_, catalog_, dispatch_, profile_, active);
        const auto action_it = actions_.find(action_id);
        if (action_it == actions_.end()) {
            receipt.error_code = ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
            return ActionReceipt(receipt);
        }
        existing_action = action_it->second;

        phase_request = active.request;
        phase_request.request_id = request_id;
        phase_request.action_id = action_id;
        phase_request.requested_state = requested_state;
        phase_request.at_time = requested_time;
        request_key.request_id = request_id;
        request_key.action_id = action_id;
        request_key.requested_state = requested_state;
        request_key.at_time = requested_time;

        const WorldTime eval_time = requested_time.value_or(current_time_);
        if (eval_time < current_time_) {
            receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
            return ActionReceipt(receipt);
        }
        CaptureActionSnapshotLocked(
            *retained_definition, phase_request, scope, &active,
            eval_time, snapshot, delta, relation_extra_entities, postcondition_base);
        delta.expected_active_state = active.state;
    }

    definition.emplace(*retained_definition);
    RuleEvaluationTrace trace;
    EvaluateRule(*definition, snapshot, action_id,
        &relation_extra_entities, trace, delta.updated_entities);
    if (trace.error_code != ErrorCode::SUCCESS) {
        receipt.error_code = trace.error_code;
        receipt.reason = std::move(trace.reason);
        return ActionReceipt(receipt);
    }
    const auto& evaluation = trace.evaluation;
    if (evaluation.state != requested_state) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        receipt.reason = evaluation.reason.empty() ? "规则评估结果与请求的长行动阶段不一致" : evaluation.reason;
        return ActionReceipt(receipt);
    }
    if (!evaluation.reservation_mutations.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
        receipt.reason = "长行动推进阶段不能重新建立预约";
        return ActionReceipt(receipt);
    }
    if (evaluation.resulting_time.has_value() && evaluation.resulting_time.value() < snapshot.time) {
        receipt.error_code = ErrorCode::ERR_WORLD_TIME_REGRESSION;
        receipt.reason = "长行动阶段结果时间早于评估时间";
        return ActionReceipt(receipt);
    }
    if (!FitsU32(evaluation.mutations.size())) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "长行动阶段效果数量超出事件记录范围";
        return ActionReceipt(receipt);
    }

    std::size_t phase_mutation_count = evaluation.mutations.size();
    for (const StateMutation& m : evaluation.mutations) delta.written_fields.emplace(m.entity, m.field_id);

    if (IsTerminalActionState(requested_state) && requested_state != ActionState::COMPLETED &&
        !active.reservations.empty()) {
        std::vector<StateMutation> releases = std::vector<StateMutation>(0);
        std::string release_error = std::string(0, '\0');
        const ErrorCode release_code = BuildReservationRelease(
            active.reservations, &releases, &release_error);
        if (release_code != ErrorCode::SUCCESS) {
            receipt.error_code = release_code;
            receipt.reason = std::move(release_error);
            return ActionReceipt(receipt);
        }
        if (!FitsU32(releases.size()) ||
            phase_mutation_count > std::numeric_limits<u32>::max() - releases.size()) {
            receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
            receipt.reason = "长行动阶段效果与预约释放数量超出范围";
            return ActionReceipt(receipt);
        }
        const ErrorCode apply_release = ApplyMutationsToOverlay(
            snapshot.entities, delta.updated_entities, releases, &release_error);
        if (apply_release != ErrorCode::SUCCESS) {
            receipt.error_code = apply_release;
            receipt.reason = std::move(release_error);
            return ActionReceipt(receipt);
        }
        for (const StateMutation& m : releases) delta.written_fields.emplace(m.entity, m.field_id);
        phase_mutation_count += releases.size();
    }
    if (!FitsU32(phase_mutation_count)) {
        receipt.error_code = ErrorCode::ERR_WORLD_ACTION_INVALID;
        receipt.reason = "长行动阶段效果数量超出事件记录范围";
        return ActionReceipt(receipt);
    }

    receipt.error_code = PrepareActionDeltaPublication(
        delta, snapshot, relation_extra_entities, &existing_action, &active,
        phase_request, request_key, RequestKind::ADVANCE_LONG_ACTION, evaluation, trace,
        phase_mutation_count, evaluation.resulting_time.value_or(snapshot.time), &receipt);
    if (receipt.error_code != ErrorCode::SUCCESS) return ActionReceipt(receipt);
    receipt.error_code = EvaluatePostconditionsForDelta(
        *definition, snapshot, postcondition_base, delta, &receipt.reason);
    if (receipt.error_code != ErrorCode::SUCCESS) return ActionReceipt(receipt);

    return CommitActionDeltaImpl(
        delta, request_key, RequestKind::ADVANCE_LONG_ACTION,
        "请求键已用于内容不同的长行动阶段推进", "长行动阶段提交前世界或行动状态已改变", receipt);
}

bool WorldRuntime::AppendReason(std::string& destination, const std::string& reason) {
    if (reason.empty()) return true;
    const std::string_view separator = "；";
    const std::size_t separator_size = destination.empty() ? 0 : separator.size();
    if (!CanAppend(destination, separator_size) ||
        reason.size() > destination.max_size() - destination.size() - separator_size) return false;
    if (separator_size != 0) destination += separator;
    destination += reason;
    return true;
}

ErrorCode WorldRuntime::CheckHistoryPreserved(
        const WorldCheckpoint& before, const WorldCheckpoint& after, bool explicit_migration,
        std::string* error) {
    if (before.profile != WorldRuntimeProfile::RELATIONS) return ErrorCode::SUCCESS;
    const auto fail = [error](const char* reason) {
        if (error != nullptr) *error = reason;
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    };
    if (!before.relations.IsPresent() || !after.relations.IsPresent() || before.branch != after.branch ||
        before.address != after.address || before.time_domain != after.time_domain ||
        before.relations.Get()->options != after.relations.Get()->options ||
        after.revision < before.revision || after.time < before.time ||
        after.definition_version < before.definition_version || after.time_domain_version < before.time_domain_version)
        return fail("关系恢复不能替换出生链、回退版本或删除已知未来");
    return CheckHistoryPrefix(before, after, explicit_migration, error);
}

ErrorCode WorldRuntime::CheckForkSeedHistoryPreserved(
        const WorldCheckpoint& before, const WorldCheckpoint& after, std::string* error
    ) {
    if (!before.relations.IsPresent() || !after.relations.IsPresent() ||
        before.relations.Get()->options == after.relations.Get()->options)
        return CheckHistoryPreserved(before, after, false, error);
    const auto source_valid = CheckCheckpoint(before, error);
    if (source_valid != ErrorCode::SUCCESS) return source_valid;
    const auto target_valid = CheckCheckpoint(after, error);
    if (target_valid != ErrorCode::SUCCESS) return target_valid;
    const auto declarations = detail::CheckForkSeedDeclarationContinuity(before, after, error);
    if (declarations != ErrorCode::SUCCESS) return declarations;
    return CheckHistoryPrefix(before, after, false, error);
}

ErrorCode WorldRuntime::CheckHistoryPrefix(
        const WorldCheckpoint& before, const WorldCheckpoint& after, bool explicit_migration,
        std::string* error
    ) {
    if (before.profile != WorldRuntimeProfile::RELATIONS) return ErrorCode::SUCCESS;
    const auto fail = [error](const char* reason) {
        if (error != nullptr) *error = reason;
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    };
    if (!before.relations.IsPresent() || !after.relations.IsPresent() || before.branch != after.branch ||
        before.address != after.address || before.time_domain != after.time_domain ||
        after.revision < before.revision || after.time < before.time ||
        after.definition_version < before.definition_version || after.time_domain_version < before.time_domain_version)
        return fail("关系恢复不能替换出生链、回退版本或删除已知未来");
    const auto sequence_preserved = [](u64 prior, u64 next) noexcept {
        return prior == 0 ? next == 0 : next == 0 || next >= prior;
    };
    if (after.next_identity < before.next_identity ||
        !sequence_preserved(before.next_action_id, after.next_action_id) ||
        !sequence_preserved(before.next_event_id, after.next_event_id) ||
        !sequence_preserved(before.relations.Get()->next_relation_id, after.relations.Get()->next_relation_id))
        return fail("关系恢复不能回退发行序列或复活已耗尽序列");
    if (after.events.size() < before.events.size() ||
        !std::equal(before.events.begin(), before.events.end(), after.events.begin()))
        return fail("关系恢复不能改写已知发布事件");
    for (std::size_t i = before.events.size(); i < after.events.size(); ++i)
        if (before.next_event_id == 0 || after.events[i].event_id < before.next_event_id)
            return fail("新事件不能越过已耗尽序列或早于已知发行游标");
    for (const auto& [id, action] : after.actions) {
        (void)action;
        if (!before.actions.contains(id) && (before.next_action_id == 0 || id < before.next_action_id))
            return fail("新行动不能越过已耗尽序列或早于已知发行游标");
    }
    for (const auto& [identity, fact] : after.relations.Get()->facts) {
        (void)fact;
        if (!before.relations.Get()->facts.contains(identity) &&
            (before.relations.Get()->next_relation_id == 0 || identity.value < before.relations.Get()->next_relation_id))
            return fail("新关系不能越过已耗尽序列或早于已知发行游标");
    }
    for (const auto& [identity, entity] : before.entities) {
        const auto found = after.entities.find(identity);
        if (found == after.entities.end() || found->second.born != entity.born)
            return fail("关系恢复不能删除实体或改写出生来源");
    }
    for (const auto& [id, action] : before.actions) {
        const auto found = after.actions.find(id);
        if (found == after.actions.end() || found->second.phases.size() < action.phases.size() ||
            !std::equal(action.phases.begin(), action.phases.end(), found->second.phases.begin()))
            return fail("关系恢复不能改写已知行动阶段");
        const auto& current = found->second;
        if (IsTerminalActionState(action.state) && current.phases.size() != action.phases.size())
            return fail("已终止行动不能追加新的运行阶段");
        if (current.phases.size() == action.phases.size() && current != action)
            return fail("没有新阶段的行动记录必须完整保持");
        if (current.request.address != action.request.address || current.request.actor != action.request.actor ||
            current.request.target != action.request.target || current.request.rule_id != action.request.rule_id ||
            current.request.parameters != action.request.parameters || current.request.action_id != action.request.action_id ||
            current.request.expected_revision != action.request.expected_revision)
            return fail("行动续行不能改变原参与者、规则或参数");
    }
    for (const auto& [id, active] : before.active_actions) {
        const auto found = after.active_actions.find(id);
        if (found == after.active_actions.end()) continue;
        const auto& current = found->second;
        if (current.started_revision != active.started_revision || current.started_time != active.started_time ||
            current.reservations != active.reservations || current.rule_source != active.rule_source ||
            current.start_origin != active.start_origin || current.request.address != active.request.address ||
            current.request.actor != active.request.actor || current.request.target != active.request.target ||
            current.request.rule_id != active.request.rule_id || current.request.parameters != active.request.parameters ||
            current.request.expected_revision != active.request.expected_revision)
            return fail("活动行动续行不能改写已经扣除的预约或开始来源");
    }
    for (const auto& [identity, fact] : before.relations.Get()->facts) {
        const auto found = after.relations.Get()->facts.find(identity);
        if (found == after.relations.Get()->facts.end() || found->second.spec != fact.spec ||
            found->second.created != fact.created || (fact.closed && found->second.closed != fact.closed))
            return fail("关系恢复不能改写既有事实与终止来源");
    }
    for (const auto& [key, receipt] : before.receipts) {
        const auto found = after.receipts.find(key);
        if (found == after.receipts.end() || found->second != receipt)
            return fail("关系恢复不能改写既有请求回执");
    }
    for (const auto& [key, cached] : after.receipts)
        if (!before.receipts.contains(key) && cached.receipt.revision <= before.revision)
            return fail("新增请求回执必须属于新增的正式发布阶段");
    if (explicit_migration) {
        if (before.revision != after.revision || before.time != after.time || before.events != after.events ||
            before.actions != after.actions || before.active_actions != after.active_actions || before.receipts != after.receipts ||
            *before.relations.Get() != *after.relations.Get() || before.entities.size() != after.entities.size() ||
            before.next_identity != after.next_identity || before.next_action_id != after.next_action_id ||
            before.next_event_id != after.next_event_id)
            return fail("显式关系迁移只能转换已有当前字段与安装版本");
        if (before.definition_version == after.definition_version && before.time_domain_version == after.time_domain_version && before != after)
            return fail("非平凡关系迁移必须提升明确版本");
    } else if (before.revision == after.revision && before.time == after.time &&
        before.definition_version == after.definition_version && before.time_domain_version == after.time_domain_version && before != after) {
        return fail("同一关系发布边界的完整状态必须相同");
    }
    return ErrorCode::SUCCESS;
}

PublicationOrigin WorldRuntime::OriginForPublication(
        WorldRuntimeProfile profile, WorldAddress address, TimeDomainId time_domain,
        DefinitionVersion definition_version, TimeDomainVersion time_domain_version,
        EventId event_id, Revision revision, WorldTime time, WorldEventKind kind,
        PersistentIdentity entity, ActionId action_id, RuleId rule_id) noexcept {
    if (profile != WorldRuntimeProfile::RELATIONS) return {};
    return {address, event_id, revision, time, kind, entity, action_id, rule_id,
        time_domain, definition_version, time_domain_version};
}

u64 WorldRuntime::TakeSequence(u64& sequence) noexcept {
    const u64 value = sequence;
    sequence = value == std::numeric_limits<u64>::max() ? 0 : value + 1;
    return value;
}

bool WorldRuntime::ValidRuleDefinition(const RuleDefinition& rule,
        bool allow_empty_source) noexcept {
    return (rule.source.IsValid() || (allow_empty_source && rule.source.IsAbsent())) &&
        rule.evaluator && rule.budget.max_reaction_rounds != 0 &&
        rule.budget.max_derived_events != 0 &&
        (rule.composition == RuleCompositionPolicy::STRICT || rule.composition == RuleCompositionPolicy::MERGE_COMPATIBLE) &&
        std::all_of(rule.companions.begin(), rule.companions.end(), [](const auto& evaluator) { return bool(evaluator); }) &&
        std::all_of(rule.reactions.begin(), rule.reactions.end(), [](const auto& evaluator) { return bool(evaluator); }) &&
        std::all_of(rule.preconditions.begin(), rule.preconditions.end(), [](const auto& check) { return bool(check); }) &&
        std::all_of(rule.postconditions.begin(), rule.postconditions.end(), [](const auto& check) { return bool(check); });
}

ErrorCode WorldRuntime::CheckCatalogInstallation(const WorldRuntimeCatalogInstallation& supplied) noexcept {
    const bool allow_empty_source = supplied.installation.profile == WorldRuntimeProfile::SCALAR;
    const auto& defaults = supplied.installation.rules;
    const auto& historical = supplied.historical;
    const auto& limits = supplied.limits;
    if (!limits.max_entries || !limits.max_callbacks || !limits.max_source_bytes ||
        defaults.size() > limits.max_entries || historical.size() > limits.max_entries - defaults.size())
        return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    u64 callbacks = 0, bytes = 0;
    const auto measure = [&](RuleId id, const RuleDefinition& rule) {
        if (!id || !ValidRuleDefinition(rule, allow_empty_source)) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (rule.source.id.size() > limits.max_source_bytes - bytes || callbacks == limits.max_callbacks)
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        bytes += rule.source.id.size();
        ++callbacks;
        if (rule.companions.size() > limits.max_callbacks - callbacks)
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        callbacks += rule.companions.size();
        if (rule.reactions.size() > limits.max_callbacks - callbacks)
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        callbacks += rule.reactions.size();
        if (rule.preconditions.size() > limits.max_callbacks - callbacks)
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        callbacks += rule.preconditions.size();
        if (rule.postconditions.size() > limits.max_callbacks - callbacks)
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
        callbacks += rule.postconditions.size();
        return ErrorCode::SUCCESS;
    };
    const auto compare = [](RuleId left_id, const RuleDefinition& left, RuleId right_id, const RuleDefinition& right) {
        if (left_id != right_id) return ErrorCode::SUCCESS;
        if (left.source == right.source) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (left.source.id == right.source.id && left.source.version == right.source.version)
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        return ErrorCode::SUCCESS;
    };
    for (const auto& [id, rule] : defaults) {
        const auto measured = measure(id, rule);
        if (measured != ErrorCode::SUCCESS) return measured;
    }
    for (std::size_t i = 0; i < historical.size(); ++i) {
        const auto& current = historical[i];
        const auto measured = measure(current.rule_id, current.definition);
        if (measured != ErrorCode::SUCCESS) return measured;
        for (const auto& [id, rule] : defaults) {
            const auto code = compare(current.rule_id, current.definition, id, rule);
            if (code != ErrorCode::SUCCESS) return code;
        }
        for (std::size_t j = 0; j < i; ++j) {
            const auto code = compare(current.rule_id, current.definition, historical[j].rule_id, historical[j].definition);
            if (code != ErrorCode::SUCCESS) return code;
        }
    }
    return ErrorCode::SUCCESS;
}

const detail::WorldRuleEntry* WorldRuntime::FindActiveRule(
        const detail::WorldRuleBindings& defaults, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, WorldRuntimeProfile profile, const ActiveLongAction& active
    ) noexcept {
    if (profile==WorldRuntimeProfile::RELATIONS) {
        const auto pinned=catalog.in_flight.find(active.action_id);
        if (pinned!=catalog.in_flight.end() && pinned->second.first==active.request.rule_id &&
            pinned->second.second && pinned->second.second->source==active.rule_source) return &pinned->second.second;
    }
    if (profile == WorldRuntimeProfile::RELATIONS && dispatch.value == WorldActionDispatchPolicy::EXACT_ACTION)
        return FindCatalogEntry(catalog, active.request.rule_id, active.rule_source);
    const auto found = defaults.find(active.request.rule_id);
    return found == defaults.end() ? nullptr : &found->second;
}

ErrorCode WorldRuntime::CheckActiveRule(
        const detail::WorldRuleBindings& defaults, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, WorldRuntimeProfile profile, const ActiveLongAction& active
    ) noexcept {
    if (!dispatch.IsValid()) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    const auto* entry = FindActiveRule(defaults, catalog, dispatch, profile, active);
    if (!entry || !*entry) return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
    if (profile == WorldRuntimeProfile::RELATIONS && (*entry)->source != active.rule_source)
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    return ErrorCode::SUCCESS;
}

const detail::WorldRuleEntry* WorldRuntime::FindCatalogEntry(
        const detail::WorldRuleCatalog& catalog, RuleId id, const RuleImplementationSource& source
    ) noexcept {
    const auto found = catalog.entries.find(detail::WorldRuleCatalogLookup{id, source});
    return found == catalog.entries.end() ? nullptr : &found->second;
}

bool WorldRuntime::HasPublishedRuleConflict(
        const detail::WorldRuleCatalog& catalog, RuleId id, const RuleImplementationSource& source
    ) noexcept {
    return std::any_of(catalog.entries.begin(), catalog.entries.end(), [&](const auto& row) {
        const auto& key = row.first;
        return key.rule_id == id && key.source.id == source.id && key.source.version == source.version &&
            key.source.content_fingerprint != source.content_fingerprint;
    });
}

bool WorldRuntime::CatalogResolvesCheckpoint(
        const detail::WorldRuleCatalog& catalog, const WorldCheckpoint& checkpoint
    ) noexcept {
    const bool is_scalar = checkpoint.profile == WorldRuntimeProfile::SCALAR;
    const auto resolves = [&](RuleId id, const RuleImplementationSource& source) {
        if (is_scalar && source.IsAbsent()) {
            const RuleImplementationSource empty;
            const auto found = catalog.entries.lower_bound(detail::WorldRuleCatalogLookup{id, empty});
            return found != catalog.entries.end() && found->first.rule_id == id && found->second;
        }
        const auto* entry = FindCatalogEntry(catalog, id, source);
        return entry && *entry && (*entry)->source == source;
    };
    for (const auto& [id, action] : checkpoint.actions) {
        (void)id;
        if (!resolves(action.request.rule_id, action.rule_source)) return false;
        for (const auto& phase : action.phases) if (!resolves(action.request.rule_id, phase.rule_source)) return false;
    }
    for (const auto& [id, active] : checkpoint.active_actions) {
        (void)id;
        if (!resolves(active.request.rule_id, active.rule_source)) return false;
    }
    for (const auto& [id, cached] : checkpoint.receipts) {
        (void)id;
        const auto action = checkpoint.actions.find(cached.receipt.action_id);
        if (action == checkpoint.actions.end() || !resolves(action->second.request.rule_id, cached.receipt.rule_source)) return false;
    }
    return true;
}

bool WorldRuntime::CatalogMatchesBindings(
        const detail::WorldRuleCatalog& catalog, const detail::WorldRuleBindings& bindings,
        WorldRuntimeProfile profile) noexcept {
    const bool allow_empty_source = profile == WorldRuntimeProfile::SCALAR;
    for (const auto& [id, rule] : bindings) {
        if (!rule || !ValidRuleDefinition(*rule, allow_empty_source)) return false;
        const auto* entry = FindCatalogEntry(catalog, id, rule->source);
        if (!entry || *entry != rule) return false;
    }
    return true;
}

bool WorldRuntime::CatalogWithinCapacity(const detail::WorldRuleCatalog& catalog) noexcept {
    if (!catalog.max_entries || !catalog.max_callbacks || !catalog.max_source_bytes ||
        catalog.entries.size() > catalog.max_entries) return false;
    u64 bytes = 0, callbacks = 0;
    for (const auto& [key, rule] : catalog.entries) {
        if (!rule || key.source.id.size() > catalog.max_source_bytes - bytes) return false;
        bytes += key.source.id.size();
        if (callbacks == catalog.max_callbacks) return false;
        ++callbacks;
        if (rule->companions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->companions.size();
        if (rule->reactions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->reactions.size();
        if (rule->preconditions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->preconditions.size();
        if (rule->postconditions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->postconditions.size();
    }
    return true;
}

bool WorldRuntime::CatalogCanAdd(const detail::WorldRuleCatalog& catalog, const RuleDefinition& incoming) noexcept {
    if (!CatalogWithinCapacity(catalog) || catalog.entries.size() == catalog.max_entries) return false;
    u64 bytes = incoming.source.id.size();
    if (bytes > catalog.max_source_bytes || catalog.max_callbacks == 0) return false;
    u64 callbacks = 1;
    if (incoming.companions.size() > catalog.max_callbacks - callbacks) return false;
    callbacks += incoming.companions.size();
    if (incoming.reactions.size() > catalog.max_callbacks - callbacks) return false;
    callbacks += incoming.reactions.size();
    if (incoming.preconditions.size() > catalog.max_callbacks - callbacks) return false;
    callbacks += incoming.preconditions.size();
    if (incoming.postconditions.size() > catalog.max_callbacks - callbacks) return false;
    callbacks += incoming.postconditions.size();
    for (const auto& [key, rule] : catalog.entries) {
        if (key.source.id.size() > catalog.max_source_bytes - bytes) return false;
        bytes += key.source.id.size();
        if (callbacks == catalog.max_callbacks) return false;
        ++callbacks;
        if (rule->companions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->companions.size();
        if (rule->reactions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->reactions.size();
        if (rule->preconditions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->preconditions.size();
        if (rule->postconditions.size() > catalog.max_callbacks - callbacks) return false;
        callbacks += rule->postconditions.size();
    }
    return true;
}

ErrorCode WorldRuntime::MergeRuleCatalog(const detail::WorldRuleCatalog& existing,
        detail::WorldRuleCatalog& candidate, const detail::WorldRuleBindings& bindings, const WorldCheckpoint& checkpoint
    ) {
    if (!existing.enabled && !candidate.enabled) return ErrorCode::SUCCESS;
    if (existing.enabled) {
        candidate.max_entries = candidate.enabled ? std::min(existing.max_entries, candidate.max_entries) : existing.max_entries;
        candidate.max_callbacks = candidate.enabled ? std::min(existing.max_callbacks, candidate.max_callbacks) : existing.max_callbacks;
        candidate.max_source_bytes = candidate.enabled ? std::min(existing.max_source_bytes, candidate.max_source_bytes) : existing.max_source_bytes;
    }
    for (const auto& [key, entry] : candidate.entries) {
        (void)entry;
        if (!FindCatalogEntry(existing, key.rule_id, key.source) &&
            HasPublishedRuleConflict(existing, key.rule_id, key.source)) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    }
    const bool allow_empty_source = checkpoint.profile == WorldRuntimeProfile::SCALAR;
    u64 count = 0, callbacks = 0, bytes = 0;
    const auto fits = [&](const detail::WorldRuleEntry& rule) {
        if (!rule || !ValidRuleDefinition(*rule, allow_empty_source) || count == candidate.max_entries ||
            rule->source.id.size() > candidate.max_source_bytes - bytes || callbacks == candidate.max_callbacks) return false;
        ++count;
        bytes += rule->source.id.size();
        ++callbacks;
        if (rule->companions.size() > candidate.max_callbacks - callbacks) return false;
        callbacks += rule->companions.size();
        if (rule->reactions.size() > candidate.max_callbacks - callbacks) return false;
        callbacks += rule->reactions.size();
        if (rule->preconditions.size() > candidate.max_callbacks - callbacks) return false;
        callbacks += rule->preconditions.size();
        if (rule->postconditions.size() > candidate.max_callbacks - callbacks) return false;
        callbacks += rule->postconditions.size();
        return true;
    };
    if (!candidate.max_entries || !candidate.max_callbacks || !candidate.max_source_bytes)
        return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    for (const auto& [key, entry] : candidate.entries) {
        if (!entry || entry->source != key.source) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (!ValidRuleDefinition(*entry, allow_empty_source)) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (!fits(entry)) return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    }
    for (const auto& [key, entry] : existing.entries) {
        if (!entry || entry->source != key.source || !ValidRuleDefinition(*entry, allow_empty_source))
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (!FindCatalogEntry(candidate, key.rule_id, key.source) && !fits(entry))
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    }
    for (const auto& [id, entry] : bindings) {
        if (!entry || !ValidRuleDefinition(*entry, allow_empty_source)) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (!FindCatalogEntry(candidate, id, entry->source) && !FindCatalogEntry(existing, id, entry->source) && !fits(entry))
            return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    }
    for (const auto& [key, entry] : existing.entries) {
        const auto found = candidate.entries.find(key);
        if (found != candidate.entries.end() && found->second != entry) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        candidate.entries.emplace(key, entry);
    }
    for (const auto& [id, rule] : bindings) {
        if (!rule || !ValidRuleDefinition(*rule, checkpoint.profile == WorldRuntimeProfile::SCALAR))
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        const auto* known = FindCatalogEntry(candidate, id, rule->source);
        if (known && *known != rule) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        if (!known && HasPublishedRuleConflict(candidate, id, rule->source)) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        candidate.entries.emplace(detail::WorldRuleCatalogKey{id, rule->source}, rule);
    }
    candidate.enabled = true;
    if (!CatalogWithinCapacity(candidate)) return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    return CatalogMatchesBindings(candidate, bindings, checkpoint.profile) &&
        CatalogResolvesCheckpoint(candidate, checkpoint) ?
        ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
}

ErrorCode WorldRuntime::CreateWithCatalog(const WorldCheckpoint& checkpoint,
        const detail::WorldRuleBindings& bindings, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, std::unique_ptr<WorldRuntime>* output, std::string* error_message
    ) {
    if (!dispatch.IsValid()) return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    if (!output || !catalog.enabled || !CatalogMatchesBindings(catalog, bindings, checkpoint.profile) ||
        !CatalogResolvesCheckpoint(catalog, checkpoint)) return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
    const auto validation = CheckCheckpoint(checkpoint, error_message);
    if (validation != ErrorCode::SUCCESS) return validation;
    if (!CatalogWithinCapacity(catalog)) return ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    if (checkpoint.profile != WorldRuntimeProfile::SCALAR &&
        (checkpoint.profile != WorldRuntimeProfile::RELATIONS || !checkpoint.relations.IsPresent()))
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    if (checkpoint.profile == WorldRuntimeProfile::SCALAR &&
        dispatch.value != WorldActionDispatchPolicy::DEFAULT_MATCH)
        return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
    auto candidate = checkpoint.profile == WorldRuntimeProfile::RELATIONS
        ? std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
            checkpoint.definition_version, checkpoint.time_domain_version, checkpoint.relations.Get()->options)
        : std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
            checkpoint.definition_version, checkpoint.time_domain_version);
    auto defaults = bindings;
    auto definitions = catalog;
    candidate->rules_.swap(defaults);
    candidate->catalog_.Swap(definitions);
    candidate->dispatch_ = dispatch;
    const auto code = candidate->RestoreCheckpoint(checkpoint, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    output->swap(candidate);
    return ErrorCode::SUCCESS;
}

bool WorldRuntime::MatchesCheckpointLocked(const WorldCheckpoint& before) const {
    // 不导出第二份检查点；低身份游标的失败变化也必须使旧候选失效。
    return before.schema_version == (profile_ == WorldRuntimeProfile::SCALAR ? kWorldCheckpointSchemaVersion :
            kRelationsWorldCheckpointSchemaVersion) && before.profile == profile_ && before.relations == relations_ && before.branch == branch_ &&
        before.address == address_ &&
        before.time_domain == time_domain_ && before.definition_version == definition_version_ &&
        before.time_domain_version == time_domain_version_ && before.revision == current_revision_ &&
        before.time == current_time_ && before.next_identity == next_identity_ &&
        before.next_action_id == next_action_id_ && before.next_event_id == next_event_id_ &&
        before.history_floor_revision == history_floor_revision_ &&
        before.history_floor_action_id == history_floor_action_id_ &&
        before.entities == entities_ && before.actions == actions_ &&
        before.active_actions == active_actions_ && before.receipts == receipts_ && before.events == events_;
}

ErrorCode WorldRuntime::PrepareActionDeltaPublication(
        WorldRuntime::ActionDeltaCandidate& delta,
        const ActionSnapshot& snapshot,
        const std::map<PersistentIdentity, EntityState>& relation_extra_entities,
        const ActionRecord* existing_action,
        const ActiveLongAction* base_active,
        const ActionRequest& input_request,
        const ActionRequest& request_key,
        RequestKind kind,
        const ActionEvaluation& evaluation,
        const RuleEvaluationTrace& trace,
        std::size_t mutation_count,
        WorldTime committed_time,
        ActionReceipt* receipt
    ) const {
    const bool fresh = kind != RequestKind::ADVANCE_LONG_ACTION;
    const auto fail = [receipt](ErrorCode code, const char* reason) {
        receipt->reason = reason;
        return code;
    };
    const std::size_t created_count = evaluation.created_entities.size();
    if (delta.base_revision == std::numeric_limits<Revision>::max() ||
        created_count > std::numeric_limits<Revision>::max() - delta.base_revision - 1) {
        return ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
    }
    if (delta.base_next_event_id == 0 || (fresh && delta.base_next_action_id == 0)) {
        return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
    }
    if (!FitsU32(mutation_count) || !FitsU32(evaluation.relation_effects.size()) || !FitsU32(created_count)) {
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "行动记录、事件或效果数量超出容器范围");
    }
    u64 next_action_cursor = delta.base_next_action_id;
    u64 next_event_cursor = delta.base_next_event_id;
    u64 next_identity_cursor = delta.base_next_identity;
    delta.created_entities.clear();
    delta.created_events.clear();
    if (created_count != 0) {
        delta.created_entities.reserve(created_count);
        delta.created_events.reserve(created_count);
        for (std::size_t i = 0; i < created_count; ++i) {
            const auto& item = evaluation.created_entities[i];
            if (next_event_cursor == 0) {
                return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
            }
            if (item.identity.value >= next_identity_cursor) {
                next_identity_cursor = item.identity.value == std::numeric_limits<u64>::max()
                    ? 0 : (item.identity.value + 1);
            }
            const EventId birth_event_id = TakeSequence(next_event_cursor);
            const Revision birth_revision = delta.base_revision + static_cast<Revision>(i) + 1;
            const WorldTime birth_time = snapshot.time;
            const PublicationOrigin birth_origin = OriginForPublication(
                profile_, address_, time_domain_, definition_version_, time_domain_version_,
                birth_event_id, birth_revision, birth_time, WorldEventKind::ENTITY_CREATED, item.identity);
            EntityState ent;
            ent.identity = item.identity;
            ent.fields = item.fields;
            ent.born = birth_origin;
            const PartitionId pid = item.partition_id != 0 ? item.partition_id : DefaultPartitionFor(item.identity);
            for (const auto& [fid, val] : ent.fields) {
                (void)val;
                delta.written_fields.emplace(ent.identity, fid);
            }
            delta.created_entities.emplace_back(pid, std::move(ent));
            delta.created_events.push_back(WorldEvent{
                .event_id = birth_event_id,
                .kind = WorldEventKind::ENTITY_CREATED,
                .address = address_,
                .revision = birth_revision,
                .time = birth_time,
                .action_id = 0,
                .rule_id = 0,
                .mutation_count = 0,
                .origin = birth_origin,
                .entity_identity = profile_ == WorldRuntimeProfile::RELATIONS ? item.identity : PersistentIdentity{}
            });
        }
        if (next_event_cursor == 0) {
            return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        }
    }
    delta.next_identity = next_identity_cursor;

    const ActionId action_id = fresh ? TakeSequence(next_action_cursor) : input_request.action_id;
    ActionRequest recorded_request = input_request;
    if (kind != RequestKind::SUBMIT_ACTION) {
        recorded_request.action_id = action_id;
        recorded_request.requested_state = evaluation.state;
    }
    const Revision revision = delta.base_revision + static_cast<Revision>(created_count) + 1;

    std::vector<RelationChange> changes(0);
    if (profile_ == WorldRuntimeProfile::RELATIONS && (!snapshot.relations.IsPresent() || !trace.rule_source.IsValid())) {
        return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系配置或规则来源缺失");
    }
    if (profile_ == WorldRuntimeProfile::RELATIONS && !evaluation.relation_effects.empty()) {
        const std::map<PersistentIdentity, EntityState>* rel_entities = &snapshot.entities;
        std::map<PersistentIdentity, EntityState> combined_rel_entities;
        if (!relation_extra_entities.empty() || !delta.created_entities.empty()) {
            for (const auto& [eid, ent] : relation_extra_entities) combined_rel_entities[eid].identity = ent.identity;
            for (const auto& [eid, ent] : snapshot.entities) combined_rel_entities[eid].identity = ent.identity;
            for (const auto& [partition, ent] : delta.created_entities) {
                (void)partition;
                combined_rel_entities[ent.identity].identity = ent.identity;
            }
            rel_entities = &combined_rel_entities;
        }
        RelationState final_relations;
        const auto code = RelationModel::PrepareEffects(
            *snapshot.relations.Get(), *rel_entities,
            {address_, revision, committed_time, action_id, recorded_request.rule_id},
            evaluation.relation_effects, &final_relations, &receipt->reason);
        if (code != ErrorCode::SUCCESS) return code;
        u64 next_id = snapshot.relations.Get()->next_relation_id;
        changes.reserve(evaluation.relation_effects.size());
        for (const auto& effect : evaluation.relation_effects) {
            changes.push_back({effect.kind, effect.kind == RelationEffectKind::CREATE
                ? RelationIdentity{TakeSequence(next_id)} : effect.identity});
        }
        RelationSection section(final_relations);
        delta.next_relations.Swap(section);
        delta.update_relations = true;
    } else if (!evaluation.relation_effects.empty()) {
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "标量profile不接纳关系效果");
    }

    const EventId event_id = TakeSequence(next_event_cursor);
    const u32 relation_count = static_cast<u32>(evaluation.relation_effects.size());
    const bool effects_applied = mutation_count != 0 || relation_count != 0 || created_count != 0;
    const auto origin = OriginForPublication(
        profile_, address_, time_domain_, definition_version_, time_domain_version_,
        event_id, revision, committed_time, WorldEventKind::ACTION_COMMITTED,
        {}, action_id, recorded_request.rule_id);
    const ActionPhaseRecord phase{
        .state = evaluation.state, .revision = revision, .time = committed_time,
        .effects_applied = effects_applied, .reason = evaluation.reason,
        .reaction_rounds = trace.reaction_rounds, .derived_event_count = trace.derived_event_count,
        .rule_source = trace.rule_source, .relation_effect_count = relation_count,
        .relation_changes = changes, .relation_contributions = trace.relation_contributions,
        .origin = origin
    };

    if (fresh) {
        ActionRecord record{
            .action_id = action_id, .request = recorded_request, .state = evaluation.state,
            .revision = revision, .time = committed_time, .effects_applied = effects_applied,
            .reason = evaluation.reason, .reaction_rounds = trace.reaction_rounds,
            .derived_event_count = trace.derived_event_count, .rule_source = trace.rule_source,
            .relation_effect_count = relation_count, .relation_changes = changes,
            .relation_contributions = trace.relation_contributions, .origin = origin
        };
        if (!AppendPhaseRecord(record.phases, phase)) {
            return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "行动阶段历史已达容器范围");
        }
        delta.action_record = std::move(record);
    } else {
        if (existing_action == nullptr || base_active == nullptr) {
            return ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
        }
        ActionRecord record = *existing_action;
        record.request = recorded_request;
        record.state = evaluation.state;
        record.revision = revision;
        record.time = committed_time;
        record.effects_applied = effects_applied;
        record.reason = evaluation.reason;
        record.reaction_rounds = trace.reaction_rounds;
        record.derived_event_count = trace.derived_event_count;
        record.rule_source = trace.rule_source;
        record.relation_effect_count = relation_count;
        record.relation_changes = changes;
        record.relation_contributions = trace.relation_contributions;
        record.origin = origin;
        if (!AppendPhaseRecord(record.phases, phase)) {
            return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "行动阶段历史已达容器范围");
        }
        delta.action_record = std::move(record);
        if (IsTerminalActionState(evaluation.state)) {
            delta.erase_active_action = true;
            delta.active_action.reset();
        } else {
            ActiveLongAction updated_active = *base_active;
            updated_active.state = evaluation.state;
            updated_active.request = recorded_request;
            delta.active_action = std::move(updated_active);
        }
    }
    if (kind == RequestKind::START_LONG_ACTION) {
        delta.active_action = ActiveLongAction{
            .action_id = action_id, .request = recorded_request, .state = evaluation.state,
            .started_revision = revision, .started_time = committed_time,
            .reservations = evaluation.reservation_mutations,
            .rule_source = trace.rule_source, .start_origin = origin
        };
    }

    delta.kind = kind;
    delta.fresh = fresh;
    delta.new_revision = revision;
    delta.new_time = committed_time;
    delta.action_id = action_id;
    delta.next_action_id = next_action_cursor;
    delta.next_event_id = next_event_cursor;
    delta.committed_event = WorldEvent{
        .event_id = event_id, .kind = WorldEventKind::ACTION_COMMITTED,
        .address = address_, .revision = revision, .time = committed_time,
        .action_id = action_id, .rule_id = recorded_request.rule_id,
        .mutation_count = static_cast<u32>(mutation_count), .reaction_rounds = trace.reaction_rounds,
        .derived_event_count = trace.derived_event_count, .relation_effect_count = relation_count,
        .origin = origin
    };

    receipt->action_id = action_id;
    receipt->revision = revision;
    receipt->time = committed_time;
    receipt->state = evaluation.state;
    receipt->effects_applied = effects_applied;
    receipt->reason = evaluation.reason;
    receipt->reaction_rounds = trace.reaction_rounds;
    receipt->derived_event_count = trace.derived_event_count;
    receipt->rule_source = trace.rule_source;
    receipt->relation_effect_count = relation_count;
    receipt->relation_changes = changes;
    receipt->relation_contributions = trace.relation_contributions;
    receipt->origin = origin;
    if (request_key.request_id != 0) {
        delta.cached_receipt = CachedRequestReceipt{.kind = kind, .request = request_key, .receipt = *receipt};
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::PrepareActionAdoptionLocked(
        WorldRuntime::ActionDeltaCandidate& delta,
        std::string* error_message
    ) {
    EnsurePartitionIndexSyncedLocked();
    if (!CanAdvanceRevisionLocked() ||
        delta.created_events.size() > std::numeric_limits<Revision>::max() - current_revision_ - 1) {
        return ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
    }
    if (!CanAllocateEventIdLocked() || (delta.fresh && next_action_id_ == 0)) {
        return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
    }
    if (!CanAppend(events_, 1 + delta.created_events.size()) ||
        (!delta.created_entities.empty() && !CanAppend(entities_, delta.created_entities.size())) ||
        (delta.fresh && !CanAppend(actions_)) ||
        (delta.kind == RequestKind::START_LONG_ACTION && !CanAppend(active_actions_)) ||
        (delta.cached_receipt.has_value() && !CanAppend(receipts_))) {
        if (error_message != nullptr) *error_message = "行动记录、事件或效果数量超出容器范围";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    if (delta.fresh) {
        if (actions_.find(delta.action_id) != actions_.end()) {
            if (error_message != nullptr) *error_message = "候选行动身份已被占用";
            return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        }
        if (delta.kind == RequestKind::START_LONG_ACTION &&
            active_actions_.find(delta.action_id) != active_actions_.end()) {
            return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
        }
    } else {
        if (actions_.find(delta.action_id) == actions_.end() ||
            active_actions_.find(delta.action_id) == active_actions_.end()) {
            return ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
        }
    }
    if (delta.cached_receipt.has_value() &&
        receipts_.find(delta.cached_receipt->request.request_id) != receipts_.end()) {
        return ErrorCode::ERR_WORLD_REQUEST_CONFLICT;
    }
    for (const auto& [pid, ent] : delta.created_entities) {
        (void)pid;
        if (entities_.find(ent.identity) != entities_.end()) {
            if (error_message != nullptr) *error_message = "新建实体持久身份已被占用";
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }
    }
    for (const auto& [id, ent] : delta.updated_entities) {
        (void)ent;
        if (entities_.find(id) == entities_.end()) {
            if (error_message != nullptr) *error_message = "状态效果目标实体不存在";
            return ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
        }
    }

    delta.new_entity_nodes.clear();
    delta.new_entity_part_nodes.clear();
    delta.existing_part_updates.clear();
    delta.new_part_nodes.clear();
    delta.existing_part_rev_ids.clear();
    delta.new_part_rev_nodes.clear();
    delta.existing_ent_rev_ids.clear();
    delta.new_ent_rev_nodes.clear();
    delta.existing_field_rev_keys.clear();
    delta.new_field_rev_nodes.clear();
    delta.occ_writes = TransactionContext{};
    delta.occ_writes.tx_id = delta.action_id != 0 ? delta.action_id : 1;
    delta.occ_writes.state = TransactionState::TX_STATE_PENDING;

    if (!delta.created_entities.empty()) {
        std::map<PersistentIdentity, EntityState> tmp_ent;
        std::map<PersistentIdentity, PartitionId> tmp_ep;
        delta.new_entity_nodes.reserve(delta.created_entities.size());
        delta.new_entity_part_nodes.reserve(delta.created_entities.size());
        for (const auto& [pid, ent] : delta.created_entities) {
            tmp_ent.emplace(ent.identity, ent);
            delta.new_entity_nodes.push_back(tmp_ent.extract(ent.identity));
            tmp_ep.emplace(ent.identity, pid);
            delta.new_entity_part_nodes.push_back(tmp_ep.extract(ent.identity));
        }
    }

    std::map<PartitionId, std::vector<const EntityState*>> by_part;
    for (const auto& [pid, ent] : delta.created_entities) {
        by_part[pid].push_back(&ent);
    }
    for (const auto& [id, ent] : delta.updated_entities) {
        by_part[PartitionOfLocked(id)].push_back(&ent);
    }
    {
        std::map<PartitionId, WorldPartitionChunk> tmp_part;
        std::map<PartitionId, Revision> tmp_part_rev;
        for (auto& [pid, ents] : by_part) {
            auto chunk = UpsertPartitionBatch(FindPartitionLocked(pid), pid, delta.new_revision, ents);
            if (partitions_.find(pid) != partitions_.end()) {
                delta.existing_part_updates.emplace_back(pid, std::move(chunk));
            } else {
                tmp_part.emplace(pid, std::move(chunk));
                delta.new_part_nodes.push_back(tmp_part.extract(pid));
            }
            if (partition_write_revisions_.find(pid) != partition_write_revisions_.end()) {
                delta.existing_part_rev_ids.push_back(pid);
            } else {
                tmp_part_rev.emplace(pid, delta.new_revision);
                delta.new_part_rev_nodes.push_back(tmp_part_rev.extract(pid));
            }
        }
    }
    {
        std::map<PersistentIdentity, Revision> tmp_er;
        for (const auto& [pid, ent] : delta.created_entities) {
            (void)pid;
            OCCTransactionEngine::RecordWrite(delta.occ_writes, ent.identity.value, 0);
            tmp_er.emplace(ent.identity, delta.new_revision);
            delta.new_ent_rev_nodes.push_back(tmp_er.extract(ent.identity));
        }
        for (const auto& [id, ent] : delta.updated_entities) {
            (void)ent;
            OCCTransactionEngine::RecordWrite(delta.occ_writes, id.value, 0);
            if (entity_write_revisions_.find(id) != entity_write_revisions_.end()) {
                delta.existing_ent_rev_ids.push_back(id);
            } else {
                tmp_er.emplace(id, delta.new_revision);
                delta.new_ent_rev_nodes.push_back(tmp_er.extract(id));
            }
        }
    }
    {
        std::map<std::pair<PersistentIdentity, u32>, Revision> tmp_fr;
        for (const auto& key : delta.written_fields) {
            OCCTransactionEngine::RecordWrite(delta.occ_writes, key.first.value, key.second);
            if (field_write_revisions_.find(key) != field_write_revisions_.end()) {
                delta.existing_field_rev_keys.push_back(key);
            } else {
                tmp_fr.emplace(key, delta.new_revision);
                delta.new_field_rev_nodes.push_back(tmp_fr.extract(key));
            }
        }
    }
    if (delta.action_record.has_value()) {
        std::map<ActionId, ActionRecord> tmp_act;
        tmp_act.emplace(delta.action_id, *delta.action_record);
        delta.action_node = tmp_act.extract(delta.action_id);
    }
    if (delta.active_action.has_value()) {
        std::map<ActionId, ActiveLongAction> tmp_active;
        tmp_active.emplace(delta.action_id, *delta.active_action);
        delta.active_node = tmp_active.extract(delta.action_id);
    }
    if (delta.cached_receipt.has_value()) {
        std::map<u64, CachedRequestReceipt> tmp_rcpt;
        tmp_rcpt.emplace(delta.cached_receipt->request.request_id, *delta.cached_receipt);
        delta.receipt_node = tmp_rcpt.extract(delta.cached_receipt->request.request_id);
    }
    detail::EnsureAppendCapacity(events_, 1 + delta.created_events.size());
    return ErrorCode::SUCCESS;
}

void WorldRuntime::AdoptActionDeltaLocked(WorldRuntime::ActionDeltaCandidate& delta) noexcept {
    for (auto& node : delta.new_entity_nodes) {
        entities_.insert(std::move(node));
    }
    for (auto& node : delta.new_entity_part_nodes) {
        entity_partitions_.insert(std::move(node));
    }
    for (auto& [id, ent] : delta.updated_entities) {
        entities_.find(id)->second.fields.swap(ent.fields);
    }
    for (auto& [pid, chunk] : delta.existing_part_updates) {
        partitions_.find(pid)->second.swap(chunk);
    }
    for (auto& node : delta.new_part_nodes) {
        partitions_.insert(std::move(node));
    }
    for (const PartitionId pid : delta.existing_part_rev_ids) {
        partition_write_revisions_.find(pid)->second = delta.new_revision;
    }
    for (auto& node : delta.new_part_rev_nodes) {
        partition_write_revisions_.insert(std::move(node));
    }
    for (const PersistentIdentity id : delta.existing_ent_rev_ids) {
        entity_write_revisions_.find(id)->second = delta.new_revision;
    }
    for (auto& node : delta.new_ent_rev_nodes) {
        entity_write_revisions_.insert(std::move(node));
    }
    for (const auto& key : delta.existing_field_rev_keys) {
        field_write_revisions_.find(key)->second = delta.new_revision;
    }
    for (auto& node : delta.new_field_rev_nodes) {
        field_write_revisions_.insert(std::move(node));
    }
    if (delta.action_node) {
        if (!delta.fresh) actions_.erase(delta.action_id);
        actions_.insert(std::move(delta.action_node));
    }
    if (delta.erase_active_action) {
        active_actions_.erase(delta.action_id);
        catalog_.in_flight.erase(delta.action_id);
    } else if (delta.active_node) {
        if (!delta.fresh) active_actions_.erase(delta.action_id);
        active_actions_.insert(std::move(delta.active_node));
    }
    if (delta.receipt_node) {
        receipts_.insert(std::move(delta.receipt_node));
    }
    if (delta.update_relations) {
        relations_.Swap(delta.next_relations);
    }
    for (const auto& ev : delta.created_events) {
        events_.push_back(ev);
    }
    events_.push_back(delta.committed_event);

    checkpoint_installed_ = true;
    current_revision_ = delta.new_revision;
    current_time_ = delta.new_time;
    next_identity_ = delta.next_identity;
    next_action_id_ = delta.next_action_id;
    next_event_id_ = delta.next_event_id;
    ++mutation_seq_;
    ++metrics_.incremental_commits;
    if (delta.used_full_world_snapshot) ++metrics_.full_world_copies;
    metrics_.entities_copied_for_snapshots += delta.copied_entities_for_snapshot;
    metrics_.partition_chunk_updates +=
        delta.existing_part_updates.size() + delta.new_part_nodes.size();
    if (!delta.updated_entities.empty() || !delta.created_entities.empty()) {
        occ_write_history_.RecordCommit(delta.new_revision, delta.occ_writes.write_bloom);
    }
}

bool WorldRuntime::AppendPhaseRecord(std::vector<ActionPhaseRecord>& phases, const ActionPhaseRecord& phase) {
    if (!CanAppend(phases)) return false;
    // 预留后复制已有与新增阶段；MSVC Debug 的移动构造代理分配不能作为异常边界。
    std::vector<ActionPhaseRecord> candidate(0);
    candidate.reserve(phases.size() + 1);
    candidate.insert(candidate.end(), phases.begin(), phases.end());
    candidate.push_back(phase);
    phases.swap(candidate);
    return true;
}

WorldCheckpoint WorldRuntime::ExportCheckpointLocked() const { return ExportCheckpointLocked(nullptr); }

WorldCheckpoint WorldRuntime::ExportCheckpointLocked(const WorldCheckpoint* since) const {
    WorldCheckpoint checkpoint;
    checkpoint.profile = profile_;
    checkpoint.schema_version = profile_ == WorldRuntimeProfile::SCALAR ? kWorldCheckpointSchemaVersion :
        kRelationsWorldCheckpointSchemaVersion;
    checkpoint.relations = relations_;
    checkpoint.branch = branch_;
    checkpoint.address = address_;
    checkpoint.time_domain = time_domain_;
    checkpoint.definition_version = definition_version_;
    checkpoint.time_domain_version = time_domain_version_;
    checkpoint.revision = current_revision_;
    checkpoint.time = current_time_;
    checkpoint.next_identity = next_identity_;
    checkpoint.next_action_id = next_action_id_;
    checkpoint.next_event_id = next_event_id_;
    checkpoint.active_actions = active_actions_;
    if (since) {
        // Published terminal actions, request receipts and events are immutable within one binding and retention interval.
        checkpoint.actions.insert(actions_.lower_bound(since->next_action_id), actions_.end());
        for (const auto& [id, action] : since->active_actions) {
            (void)action;
            if (const auto it = actions_.find(id); it != actions_.end()) checkpoint.actions.insert(*it);
        }
        // Only the first phase carries its request key in the action record.
        // Later phases can have independent keys, including several in one boundary.
        const bool advanced = std::any_of(checkpoint.actions.begin(), checkpoint.actions.end(),
            [&](const auto& entry) {
                const auto& [id, action] = entry;
                return action.revision > since->revision &&
                    (id < since->next_action_id || action.phases.size() != 1);
            });
        if (advanced) {
            for (const auto& [id, cached] : receipts_)
                if (cached.receipt.revision > since->revision) checkpoint.receipts.emplace(id, cached);
        } else {
            for (const auto& [id, action] : checkpoint.actions) {
                if (id < since->next_action_id || !action.request.request_id) continue;
                const auto it = receipts_.find(action.request.request_id);
                if (it != receipts_.end() && it->second.receipt.revision > since->revision)
                    checkpoint.receipts.insert(*it);
            }
        }
        const auto first = std::lower_bound(events_.begin(), events_.end(), since->next_event_id,
            [](const WorldEvent& event, EventId id) { return event.event_id < id; });
        checkpoint.events.assign(first, events_.end());
    } else {
        checkpoint.entities = entities_;
        checkpoint.actions = actions_;
        checkpoint.receipts = receipts_;
        checkpoint.events = events_;
    }
    checkpoint.history_floor_revision = history_floor_revision_;
    checkpoint.history_floor_action_id = history_floor_action_id_;
    return checkpoint;
}

ErrorCode WorldRuntime::CompactHistoryBefore(
        Revision floor_rev,
        std::span<const ActionId> pinned_actions,
        HistoryCompactionReceipt* out,
        std::span<const RuleId> pinned_rule_ids) {
    return CompactHistoryBeforeImpl(floor_rev, pinned_actions, out, pinned_rule_ids, std::nullopt);
}

ErrorCode WorldRuntime::CompactScheduledHistoryBefore(
        Revision floor_rev, std::span<const RuleId> scheduled_rule_ids, HistoryCompactionReceipt* out) {
    return CompactHistoryBeforeImpl(floor_rev, {}, out, {}, scheduled_rule_ids);
}

ErrorCode WorldRuntime::CompactHistoryBeforeImpl(
        Revision floor_rev,
        std::span<const ActionId> pinned_actions,
        HistoryCompactionReceipt* out,
        std::span<const RuleId> pinned_rule_ids,
        std::optional<std::span<const RuleId>> scheduled_rule_ids) {
    std::lock_guard<std::mutex> lock(mutex_);
    const Revision effective_floor = (std::min)(floor_rev, current_revision_);
    std::set<ActionId> keep_actions(pinned_actions.begin(), pinned_actions.end());
    std::set<RuleId> keep_rules(pinned_rule_ids.begin(), pinned_rule_ids.end());

    // A later phase may have its own request key even when the initial request had none.
    if (scheduled_rule_ids) {
        for (const auto& [id, cached] : receipts_) {
            (void)id;
            keep_actions.insert(keep_actions.end(), cached.receipt.action_id);
        }
    }

    for (const auto& [aid, active] : active_actions_) {
        (void)active;
        keep_actions.insert(aid);
    }

    std::size_t fork_prefix_events = 0;
    if (profile_ == WorldRuntimeProfile::RELATIONS) {
        if (relations_.IsPresent() && relations_.Get() != nullptr) {
            for (const auto& [rid, fact] : relations_.Get()->facts) {
                (void)rid;
                if (fact.created.action_id != 0) keep_actions.insert(fact.created.action_id);
                if (fact.closed && fact.closed->action_id != 0) keep_actions.insert(fact.closed->action_id);
            }
        }
        if (branch_.IsPresent() && branch_.Get() != nullptr) {
            for (const auto& fork : branch_.Get()->forks) {
                if (fork.event_prefix > fork_prefix_events) {
                    fork_prefix_events = static_cast<std::size_t>(fork.event_prefix);
                }
            }
        }
    }
    if (fork_prefix_events > events_.size()) fork_prefix_events = events_.size();

    for (std::size_t i = 0; i < fork_prefix_events; ++i) {
        if (events_[i].kind == WorldEventKind::ACTION_COMMITTED && events_[i].action_id != 0) {
            keep_actions.insert(events_[i].action_id);
        }
    }
    if (!events_.empty() && events_.back().kind == WorldEventKind::ACTION_COMMITTED &&
        events_.back().action_id != 0) {
        keep_actions.insert(events_.back().action_id);
    }

    for (const auto& [aid, action] : actions_) {
        if (keep_rules.contains(action.request.rule_id) || action.revision >= effective_floor ||
            (scheduled_rule_ids && (action.request.request_id != 0 ||
                std::find(scheduled_rule_ids->begin(), scheduled_rule_ids->end(), action.request.rule_id) == scheduled_rule_ids->end()))) {
            keep_actions.insert(aid);
            continue;
        }
        for (const auto& phase : action.phases) {
            if (phase.revision >= effective_floor) {
                keep_actions.insert(aid);
                break;
            }
        }
    }

    std::set<EventId> keep_events;
    std::set<Revision> keep_revisions;
    for (std::size_t i = 0; i < fork_prefix_events; ++i) {
        keep_events.insert(events_[i].event_id);
    }
    if (!events_.empty()) {
        keep_events.insert(events_.back().event_id);
    }
    for (const auto& [eid, entity] : entities_) {
        (void)eid;
        if (entity.born.IsValid() && entity.born.event_id != 0) {
            keep_events.insert(entity.born.event_id);
        }
    }
    for (const auto& ev : events_) {
        if (ev.revision >= effective_floor) {
            keep_events.insert(ev.event_id);
        }
    }
    for (const ActionId aid : keep_actions) {
        const auto ait = actions_.find(aid);
        if (ait == actions_.end()) continue;
        const auto& action = ait->second;
        for (const auto& phase : action.phases) {
            if (phase.origin.event_id != 0) keep_events.insert(phase.origin.event_id);
            keep_revisions.insert(phase.revision);
        }
        if (action.request.expected_revision != 0 &&
            action.request.expected_revision + 1 < action.phases.front().revision) {
            for (Revision r = action.request.expected_revision + 1; r < action.phases.front().revision; ++r) {
                keep_revisions.insert(r);
            }
        }
    }
    for (const auto& ev : events_) {
        if (keep_revisions.contains(ev.revision)) {
            keep_events.insert(ev.event_id);
        }
    }

    std::size_t compacted_actions = 0;
    ActionId max_compacted_action = history_floor_action_id_;
    for (auto it = actions_.begin(); it != actions_.end();) {
        if (!keep_actions.contains(it->first)) {
            if (it->first >= max_compacted_action) {
                max_compacted_action = it->first + 1;
            }
            it = actions_.erase(it);
            ++compacted_actions;
        } else {
            ++it;
        }
    }

    std::size_t compacted_receipts = 0;
    for (auto it = receipts_.begin(); it != receipts_.end();) {
        if (!keep_actions.contains(it->second.receipt.action_id)) {
            it = receipts_.erase(it);
            ++compacted_receipts;
        } else {
            ++it;
        }
    }

    std::vector<WorldEvent> retained_events;
    retained_events.reserve(events_.size());
    std::size_t compacted_events = 0;
    for (auto& ev : events_) {
        if (keep_events.contains(ev.event_id)) {
            retained_events.push_back(std::move(ev));
        } else {
            ++compacted_events;
        }
    }
    events_.swap(retained_events);

    if (effective_floor > history_floor_revision_) {
        history_floor_revision_ = effective_floor;
    }
    if (max_compacted_action > history_floor_action_id_) {
        history_floor_action_id_ = max_compacted_action;
    }
    if (out != nullptr) {
        out->history_floor_revision = history_floor_revision_;
        out->history_floor_action_id = history_floor_action_id_;
        out->compacted_actions = compacted_actions;
        out->compacted_events = compacted_events;
        out->compacted_receipts = compacted_receipts;
        out->retained_actions = actions_.size();
        out->retained_events = events_.size();
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::ValidateCheckpoint(
        const WorldCheckpoint& checkpoint,
        WorldAddress expected_address,
        TimeDomainId expected_time_domain,
        DefinitionVersion expected_definition_version,
        TimeDomainVersion expected_time_domain_version,
        std::string* error_message
    ) {
    const auto fail = [error_message](
        ErrorCode code,
        const char* message
    ) {
        if (error_message != nullptr) *error_message = message;
        return code;
    };

    if ((checkpoint.profile == WorldRuntimeProfile::SCALAR &&
         (checkpoint.schema_version != kWorldCheckpointSchemaVersion ||
          !IsScalarCheckpointRepresentation(checkpoint))) ||
        (checkpoint.profile == WorldRuntimeProfile::RELATIONS &&
         (checkpoint.schema_version != kRelationsWorldCheckpointSchemaVersion || !checkpoint.relations.IsPresent() ||
          !checkpoint.branch.IsPresent())) ||
        (checkpoint.profile != WorldRuntimeProfile::SCALAR && checkpoint.profile != WorldRuntimeProfile::RELATIONS)) {
        return fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "检查点版本不是当前运行时支持的版本"
        );
    }
    if (!checkpoint.address.IsValid() || checkpoint.address != expected_address ||
        checkpoint.time_domain == 0 || checkpoint.time_domain != expected_time_domain) {
        return fail(
            ErrorCode::ERR_WORLD_INVALID_ID,
            "检查点世界地址或时间域与运行时不匹配"
        );
    }
    if (checkpoint.definition_version == 0 ||
        checkpoint.time_domain_version == 0 ||
        checkpoint.definition_version != expected_definition_version ||
        checkpoint.time_domain_version != expected_time_domain_version) {
        return fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "检查点世界定义版本或时间域版本不匹配"
        );
    }
    if (checkpoint.next_identity == 0) {
        return fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点的下一个持久身份不能为零"
        );
    }

    for (const auto& [identity, entity] : checkpoint.entities) {
        if (!identity.IsValid() || entity.identity != identity) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点实体键与持久身份不一致"
            );
        }
        for (const auto& [field_id, value] : entity.fields) {
            (void)field_id;
            if (!value.IsPresent() || (value.Kind() == PropertyValueKind::REAL &&
                !std::isfinite(std::get<f64>(value.StorageValue())))) {
                return fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点实体包含未定义或非有限字段值"
                );
            }
        }
    }

    const auto valid_action_state = [](ActionState state) noexcept {
        const auto value = static_cast<u8>(state);
        // PROPOSED仅属于未结算请求，不能作为已发布行动或阶段结果。
        return value >= static_cast<u8>(ActionState::PREPARED) &&
               value <= static_cast<u8>(ActionState::FAILED);
    };
    for (const auto& [action_id, action] : checkpoint.actions) {
        if (action_id == 0 || action.action_id != action_id ||
            !action.request.address.IsValid() ||
            action.request.address != checkpoint.address ||
            (!action.request.actor.IsValid() && !action.request.WorldOrigin()) || action.request.rule_id == 0 ||
            !valid_action_state(action.state) || action.revision == 0 ||
            action.revision > checkpoint.revision || action.phases.empty()) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点行动记录缺少有效身份、阶段或修订"
            );
        }
        const ActionPhaseRecord& latest = action.phases.back();
        if (latest.state != action.state || latest.revision != action.revision ||
            latest.time != action.time ||
            latest.effects_applied != action.effects_applied ||
            latest.reason != action.reason ||
            latest.reaction_rounds != action.reaction_rounds ||
            latest.derived_event_count != action.derived_event_count) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点行动当前阶段与阶段历史末项不一致"
            );
        }
        const bool long_action = action.request.action_id != 0;
        if (!long_action && action.request.requested_state != ActionState::PROPOSED) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点即时行动请求不是正式提议状态");
        }
        const auto initial_state = action.phases.front().state;
        if ((!long_action && action.phases.size() != 1) ||
            (long_action && initial_state != ActionState::PREPARED &&
             initial_state != ActionState::RUNNING && initial_state != ActionState::WAITING)) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点即时行动必须单阶段，长行动必须从合法启动状态开始");
        }
        Revision previous_phase_revision = 0;
        ActionState previous_phase_state = initial_state;
        for (const ActionPhaseRecord& phase : action.phases) {
            if (!valid_action_state(phase.state) || phase.revision == 0 ||
                phase.revision <= previous_phase_revision ||
                phase.revision > checkpoint.revision ||
                (previous_phase_revision != 0 && !IsAllowedTransition(previous_phase_state, phase.state))) {
                return fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点行动阶段的修订顺序或状态转移无效"
                );
            }
            previous_phase_revision = phase.revision;
            previous_phase_state = phase.state;
        }
        if (action.request.expected_revision != 0 &&
            action.request.expected_revision != action.phases.front().revision - 1) {
            bool spawned_prefix = action.request.expected_revision < action.phases.front().revision - 1;
            if (spawned_prefix) {
                for (Revision rev = action.request.expected_revision + 1; rev < action.phases.front().revision; ++rev) {
                    const auto ev = std::find_if(checkpoint.events.begin(), checkpoint.events.end(),
                        [rev](const WorldEvent& item) { return item.revision == rev; });
                    if (ev == checkpoint.events.end() || ev->kind != WorldEventKind::ENTITY_CREATED ||
                        ev->time > action.phases.front().time ||
                        (action.request.at_time && ev->time != *action.request.at_time)) {
                        spawned_prefix = false;
                        break;
                    }
                }
            }
            if (!spawned_prefix) {
                return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点行动请求修订与实际启动边界不一致");
            }
        }
        if (action.request.action_id != 0 && action.request.action_id != action_id) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点长行动请求身份与行动记录不一致"
            );
        }
        // 即时行动的请求身份仍为零；长行动的当前请求必须绑定当前阶段，
        // 非终态必须保留待办，不能恢复成再也无法推进或释放的预约。
        if (action.request.action_id != 0 &&
            (action.request.requested_state != action.state ||
             (!IsTerminalActionState(action.state) &&
              checkpoint.active_actions.find(action_id) == checkpoint.active_actions.end()))) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                        "检查点长行动当前请求、阶段或活动记录不一致");
        }
    }

    for (const auto& [action_id, active] : checkpoint.active_actions) {
        if (action_id == 0 || active.action_id != action_id ||
            checkpoint.actions.find(action_id) == checkpoint.actions.end() ||
            !active.request.address.IsValid() ||
            active.request.address != checkpoint.address ||
            !active.request.actor.IsValid() || active.request.rule_id == 0 ||
            active.request.action_id != action_id ||
            (active.state != ActionState::PREPARED &&
             active.state != ActionState::RUNNING &&
             active.state != ActionState::WAITING) ||
            active.request.requested_state != active.state ||
            active.started_revision == 0 ||
            active.started_revision > checkpoint.revision ||
            active.started_time > checkpoint.time) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点活动长行动缺少有效阶段或预约来源"
            );
        }
        const ActionRecord& action = checkpoint.actions.at(action_id);
        // 预约已在启动阶段扣除。完成记录不能重新附带旧待办，否则后续
        // 取消会重复退款；阶段、完整请求和首阶段必须对应同一真实采用。
        if (action.state != active.state || action.request != active.request ||
            active.started_revision != action.phases.front().revision ||
            active.started_time != action.phases.front().time) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                        "检查点活动长行动与当前行动或启动历史不一致");
        }
        const ErrorCode reservation_code = ValidateReservations(
            active.reservations,
            error_message
        );
        if (reservation_code != ErrorCode::SUCCESS) return reservation_code;
        for (const StateMutation& reservation : active.reservations) {
            if (!reservation.entity.IsValid() ||
                checkpoint.entities.find(reservation.entity) == checkpoint.entities.end()) {
                return fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点预约目标实体不存在"
                );
            }
        }
    }

    const auto valid_request_kind = [](RequestKind kind) noexcept {
        const auto value = static_cast<u8>(kind);
        return value >= static_cast<u8>(RequestKind::SUBMIT_ACTION) &&
               value <= static_cast<u8>(RequestKind::ADVANCE_LONG_ACTION);
    };
    std::set<Revision> cached_publications;
    for (const auto& [request_id, cached] : checkpoint.receipts) {
        if (request_id == 0 || cached.request.request_id != request_id ||
            !valid_request_kind(cached.kind) || !cached.receipt.Succeeded() ||
            cached.receipt.revision == 0 ||
            cached.receipt.revision > checkpoint.revision ||
            checkpoint.actions.find(cached.receipt.action_id) == checkpoint.actions.end()) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点请求回执无法关联到已记录行动"
            );
        }
        if (cached.kind != RequestKind::ADVANCE_LONG_ACTION &&
            cached.request.address != checkpoint.address) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点请求回执的世界地址无效"
            );
        }
        if (cached.kind == RequestKind::ADVANCE_LONG_ACTION &&
            (cached.request.address != WorldAddress{} || cached.request.actor != PersistentIdentity{} ||
             cached.request.target != PersistentIdentity{} || cached.request.rule_id != 0 ||
             cached.request.expected_revision != 0 || !cached.request.parameters.empty() ||
             cached.request.action_id != cached.receipt.action_id)) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点阶段请求键包含不一致的身份"
            );
        }
        const auto& action = checkpoint.actions.at(cached.receipt.action_id);
        const auto phase = std::find_if(action.phases.begin(), action.phases.end(), [&](const auto& value) {
            return value.revision == cached.receipt.revision && value.time == cached.receipt.time;
        });
        const auto& receipt = cached.receipt;
        if (phase == action.phases.end() || !cached_publications.insert(receipt.revision).second ||
            receipt.state != phase->state || receipt.effects_applied != phase->effects_applied ||
            receipt.reason != phase->reason || receipt.reaction_rounds != phase->reaction_rounds ||
            receipt.derived_event_count != phase->derived_event_count || receipt.rule_source != phase->rule_source ||
            receipt.relation_effect_count != phase->relation_effect_count || receipt.relation_changes != phase->relation_changes ||
            receipt.relation_contributions != phase->relation_contributions || receipt.origin != phase->origin ||
            (cached.request.at_time && *cached.request.at_time > phase->time))
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缓存回执必须唯一对应实际历史阶段");
        if (cached.kind == RequestKind::SUBMIT_ACTION) {
            if (action.request.action_id != 0 || cached.request != action.request)
                return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "即时缓存请求与实际行动输入不一致");
        } else if (cached.kind == RequestKind::START_LONG_ACTION) {
            const auto& request = cached.request;
            if (action.request.action_id == 0 || phase != action.phases.begin() || request.action_id != 0 ||
                request.actor != action.request.actor || request.target != action.request.target ||
                request.rule_id != action.request.rule_id || request.parameters != action.request.parameters ||
                request.expected_revision != action.request.expected_revision ||
                (request.requested_state != ActionState::PREPARED && request.requested_state != ActionState::RUNNING &&
                 request.requested_state != ActionState::WAITING) ||
                (action.phases.size() == 1 && (request.request_id != action.request.request_id || request.at_time != action.request.at_time)))
                return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "启动缓存请求必须对应实际长行动首阶段");
        } else if (action.request.action_id == 0 || phase == action.phases.begin() ||
            cached.request.requested_state != phase->state ||
            !IsAllowedTransition((phase - 1)->state, cached.request.requested_state) ||
            (cached.request.at_time && *cached.request.at_time < (phase - 1)->time)) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "推进缓存请求必须对应实际长行动后续阶段");
        }
    }

    EventId previous_event_id = 0;
    Revision previous_event_revision = 0;
    WorldTime previous_event_time = std::numeric_limits<WorldTime>::min();
    // 每次正式发布都记录该边界的完整时刻，非空历史末项必须等于当前时刻。
    // 仅检查事件单调会允许恢复到最后事件之前，再推进产生倒序事件。
    for (const WorldEvent& event : checkpoint.events) {
        const auto kind = static_cast<u8>(event.kind);
        if (event.event_id == 0 || event.event_id <= previous_event_id ||
            kind < static_cast<u8>(WorldEventKind::ENTITY_CREATED) ||
            kind > static_cast<u8>(WorldEventKind::TIME_ADVANCED) ||
            event.address != checkpoint.address || event.revision == 0 ||
            event.revision <= previous_event_revision ||
            event.revision > checkpoint.revision || event.time < previous_event_time || event.time > checkpoint.time ||
            (event.kind == WorldEventKind::ACTION_COMMITTED &&
             (event.action_id == 0 || event.rule_id == 0)) ||
            (event.kind != WorldEventKind::ACTION_COMMITTED &&
             (event.action_id != 0 || event.rule_id != 0))) {
            return fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点事件序列的身份、修订或时间顺序无效"
            );
        }
        previous_event_id = event.event_id;
        previous_event_revision = event.revision;
        previous_event_time = event.time;
    }
    if ((checkpoint.revision == 0 && !checkpoint.events.empty()) ||
        (checkpoint.revision != 0 && checkpoint.events.empty()) ||
        (!checkpoint.events.empty() && (previous_event_revision != checkpoint.revision || previous_event_time != checkpoint.time)) ||
        (checkpoint.next_event_id != 0 &&
         (!checkpoint.events.empty() && checkpoint.next_event_id <= previous_event_id))) {
        return fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点事件序列与当前修订、时间或下一个事件身份不一致"
        );
    }
    // 请求时刻可早于规则实际发布，但不能早于请求所处的完整世界边界。
    // 事件修订已严格排序；长行动的当前请求对应末阶段，启动缓存对应首阶段。
    const auto valid_request_time = [&checkpoint](const ActionRequest& request,
        ActionId action_id, Revision revision, WorldTime published_time) {
        if (!request.at_time) return true;
        const auto event = std::lower_bound(checkpoint.events.begin(), checkpoint.events.end(), revision,
            [](const WorldEvent& value, Revision requested_revision) {
                return value.revision < requested_revision;
            });
        return event != checkpoint.events.end() && event->revision == revision &&
            event->kind == WorldEventKind::ACTION_COMMITTED && event->action_id == action_id &&
            event->time == published_time && *request.at_time <= published_time &&
            (event == checkpoint.events.begin() || *request.at_time >= (event - 1)->time);
    };
    for (const auto& [action_id, action] : checkpoint.actions) {
        if (!valid_request_time(action.request, action_id, action.revision, action.time)) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点行动请求时刻超出实际世界发布边界");
        }
    }
    for (const auto& [request_id, cached] : checkpoint.receipts) {
        (void)request_id;
        if (!valid_request_time(cached.request, cached.receipt.action_id,
            cached.receipt.revision, cached.receipt.time)) {
            return fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点缓存请求时刻超出实际世界发布边界");
        }
    }
    if (checkpoint.next_action_id != 0) {
        for (const auto& [action_id, action] : checkpoint.actions) {
            (void)action;
            if (checkpoint.next_action_id <= action_id) {
                return fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点下一个行动身份早于已记录行动"
                );
            }
        }
    }
    if (checkpoint.profile == WorldRuntimeProfile::RELATIONS)
        return ValidateRelationCheckpoint(checkpoint, error_message);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::ValidateRelationCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message
    ) {
    const auto fail = [error_message](const char* reason) {
        if (error_message) *error_message = reason;
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    };
    const auto& relations = *checkpoint.relations.Get();
    const auto origin_code = BranchOriginModel::Validate(*checkpoint.branch.Get(), checkpoint.address,
        checkpoint.time_domain, checkpoint.definition_version, checkpoint.time_domain_version,
        checkpoint.revision, checkpoint.time, checkpoint.events.size(),
        [&checkpoint](std::size_t index) -> const PublicationOrigin& { return checkpoint.events[index].origin; }, error_message);
    if (origin_code != ErrorCode::SUCCESS) return origin_code;
    const auto find_event = [&checkpoint](EventId id) -> const WorldEvent* {
        const auto found = std::lower_bound(checkpoint.events.begin(), checkpoint.events.end(), id,
            [](const WorldEvent& event, EventId value) { return event.event_id < value; });
        return found != checkpoint.events.end() && found->event_id == id ? &*found : nullptr;
    };
    for (const auto& event : checkpoint.events) {
        const auto& origin = event.origin;
        if (origin.event_id != event.event_id || origin.revision != event.revision || origin.time != event.time ||
            origin.kind != event.kind || origin.entity != event.entity_identity || origin.action_id != event.action_id ||
            origin.rule_id != event.rule_id) return fail("事件实际发布值与不可变来源不符");
        if (event.kind == WorldEventKind::ENTITY_CREATED) {
            const auto entity = checkpoint.entities.find(event.entity_identity);
            if (entity == checkpoint.entities.end() || entity->second.born != origin)
                return fail("实体出生事件没有对应的确切实体");
        } else if (event.entity_identity.IsValid()) return fail("非实体事件不能携带出生实体");
    }
    for (const auto& [identity, entity] : checkpoint.entities) {
        const auto& born = entity.born;
        const auto* event = find_event(born.event_id);
        if (!born.IsValid() || born.kind != WorldEventKind::ENTITY_CREATED || born.entity != identity ||
            event == nullptr || event->origin != born || event->entity_identity != identity)
            return fail("实体身份缺少真实唯一出生事件");
    }
    const auto existed_before = [&checkpoint](PersistentIdentity identity, Revision publication) {
        const auto found = checkpoint.entities.find(identity);
        return found != checkpoint.entities.end() && found->second.born.revision < publication;
    };
    const auto model = RelationModel::ValidateState(relations, checkpoint.entities, checkpoint.address,
        checkpoint.revision, checkpoint.time, error_message);
    if (model != ErrorCode::SUCCESS) return model;
    const auto same_metadata = [](const auto& value, const ActionPhaseRecord& phase) {
        return value.rule_source == phase.rule_source && value.relation_effect_count == phase.relation_effect_count &&
            value.relation_changes == phase.relation_changes && value.relation_contributions == phase.relation_contributions &&
            value.origin == phase.origin;
    };
    const auto find_phase = [&checkpoint](const RelationSettlement& source) -> const ActionPhaseRecord* {
        if (!source.address.IsValid() || source.address.world_id != checkpoint.address.world_id) return nullptr;
        const auto found = checkpoint.actions.find(source.action_id);
        if (found == checkpoint.actions.end() || found->second.action_id != source.action_id ||
            found->second.request.rule_id != source.rule_id) return nullptr;
        for (const auto& phase : found->second.phases) {
            if (phase.revision == source.revision && phase.time == source.time && phase.origin.address == source.address) return &phase;
        }
        return nullptr;
    };
    for (const auto& [identity, fact] : relations.facts) {
        for (const auto& endpoint : fact.spec.endpoints)
            if (!existed_before(endpoint.entity, fact.created.revision))
                return fail("历史关系端点必须在创建发布之前已经存在");
        const auto linked = [&](const RelationSettlement& source, RelationEffectKind kind) {
            const auto* phase = find_phase(source);
            if (phase == nullptr || phase->relation_effect_count == 0) return false;
            std::size_t count = 0;
            for (const auto& change : phase->relation_changes)
                if (change.identity == identity && change.kind == kind) ++count;
            return kind == RelationEffectKind::CREATE ? count == 1 : count != 0;
        };
        if (!linked(fact.created, RelationEffectKind::CREATE) ||
            (fact.closed && !linked(*fact.closed, RelationEffectKind::CLOSE)))
            return fail("关系事实来源没有对应的真实历史阶段效果");
    }
    for (const auto& [action_id, action] : checkpoint.actions) {
        const auto& initial = action.phases.front();
        if ((!action.request.WorldOrigin() && !existed_before(action.request.actor, initial.revision)) ||
            (action.request.target.IsValid() && !existed_before(action.request.target, initial.revision)))
            return fail("历史行动参与者必须在启动发布之前已经存在");
        if (!same_metadata(action, action.phases.back())) return fail("行动顶层关系元数据与最新阶段不符");
        WorldTime previous_time = std::numeric_limits<WorldTime>::min();
        for (const auto& phase : action.phases) {
            if (!phase.rule_source.IsValid() ||
                (action.request.action_id != 0 && phase.rule_source != initial.rule_source) ||
                phase.time < previous_time || phase.time > checkpoint.time ||
                phase.relation_effect_count != phase.relation_changes.size() ||
                phase.relation_effect_count > relations.options.limits.max_effects_per_settlement ||
                (phase.relation_effect_count != 0 && (!phase.effects_applied || IsRejectedState(phase.state))))
                return fail("关系行动阶段来源、时间或原效果计数无效");
            previous_time = phase.time;
            const auto* published = find_event(phase.origin.event_id);
            if (published == nullptr || published->kind != WorldEventKind::ACTION_COMMITTED ||
                published->origin != phase.origin || phase.origin.action_id != action_id ||
                phase.origin.rule_id != action.request.rule_id || phase.origin.revision != phase.revision ||
                phase.origin.time != phase.time) return fail("行动阶段缺少确切的不可变发布来源");
            u32 covered = 0, previous_round = 0;
            bool saw_primary = false;
            std::optional<RelationContribution> previous;
            for (const auto& contribution : phase.relation_contributions) {
                const auto role = contribution.role;
                if ((role != RelationEvaluatorRole::PRIMARY && role != RelationEvaluatorRole::COMPANION &&
                     role != RelationEvaluatorRole::REACTION) || contribution.effect_count == 0 ||
                    contribution.effect_begin != covered || covered > phase.relation_effect_count ||
                    contribution.effect_count > phase.relation_effect_count - covered ||
                    contribution.round < previous_round || contribution.round > phase.reaction_rounds ||
                    ((role == RelationEvaluatorRole::REACTION) != (contribution.round != 0)) ||
                    (role == RelationEvaluatorRole::PRIMARY && (saw_primary || contribution.evaluator_index != 0 || covered != 0)) ||
                    (previous && previous->round == contribution.round && previous->role == role &&
                     previous->evaluator_index >= contribution.evaluator_index))
                    return fail("关系贡献角色、轮次或效果区间不构成实际连续覆盖");
                if (role == RelationEvaluatorRole::PRIMARY) saw_primary = true;
                covered += contribution.effect_count;
                previous_round = contribution.round;
                previous = contribution;
            }
            if (covered != phase.relation_effect_count) return fail("关系贡献未覆盖全部原效果");
            for (std::size_t i = 0; i < phase.relation_changes.size(); ++i) {
                const auto& change = phase.relation_changes[i];
                const auto found = relations.facts.find(change.identity);
                if (found == relations.facts.end()) return fail("历史阶段效果指向不存在的关系事实");
                const RelationSettlement expected{phase.origin.address, phase.revision, phase.time, action_id, action.request.rule_id};
                if (change.kind == RelationEffectKind::CREATE) {
                    if (found->second.created != expected) return fail("创建效果与事实来源不符");
                    for (std::size_t j = 0; j < i; ++j)
                        if (phase.relation_changes[j] == change) return fail("创建效果身份重复");
                } else if (change.kind == RelationEffectKind::CLOSE) {
                    if (!found->second.closed || *found->second.closed != expected)
                        return fail("关闭效果与终止事实来源不符");
                } else return fail("历史阶段关系效果种类未定义");
            }
            // ValidateCheckpoint 已核对事件修订严格递增，按来源找到的 published 是该修订的唯一事件。
            if (published->relation_effect_count != phase.relation_effect_count ||
                published->reaction_rounds != phase.reaction_rounds ||
                published->derived_event_count != phase.derived_event_count)
                return fail("行动关系阶段与实际已采用事件不符");
        }
    }
    for (const auto& event : checkpoint.events) {
        if (event.kind != WorldEventKind::ACTION_COMMITTED) {
            if (event.relation_effect_count != 0) return fail("非行动事件携带关系效果计数");
            continue;
        }
        if (!find_phase({event.origin.address, event.revision, event.time, event.action_id, event.rule_id}))
            return fail("ACTION事件没有对应历史阶段");
    }
    for (const auto& [id, active] : checkpoint.active_actions) {
        const auto& phases = checkpoint.actions.at(id).phases;
        if (!active.rule_source.IsValid() || active.start_origin != phases.front().origin)
            return fail("活动行动缺少稳定实现来源或真实开始来源");
        for (const auto& phase : phases)
            if (phase.rule_source != active.rule_source) return fail("活动行动历史阶段引用不同实现来源");
    }
    for (const auto& [id, cached] : checkpoint.receipts) {
        (void)id;
        const auto& receipt = cached.receipt;
        const auto& action = checkpoint.actions.at(receipt.action_id);
        const auto* phase = find_phase({receipt.origin.address, receipt.revision, receipt.time,
            receipt.action_id, action.request.rule_id});
        if (!phase || !same_metadata(receipt, *phase) || receipt.state != phase->state ||
            receipt.effects_applied != phase->effects_applied || receipt.reason != phase->reason ||
            receipt.reaction_rounds != phase->reaction_rounds || receipt.derived_event_count != phase->derived_event_count)
            return fail("缓存关系回执不对应确切历史阶段");
    }
    return ErrorCode::SUCCESS;
}

EventId WorldRuntime::AllocateEventIdLocked() noexcept {
    const EventId allocated = next_event_id_;
    next_event_id_ = allocated == std::numeric_limits<EventId>::max()
        ? 0
        : allocated + 1;
    return allocated;
}

bool WorldRuntime::TryGetCachedReceiptLocked(
        u64 request_id,
        RequestKind kind,
        const ActionRequest& request,
        ActionReceipt* cached,
        bool* conflict
    ) const {
    if (conflict != nullptr) *conflict = false;
    if (request_id == 0) return false;
    const auto it = receipts_.find(request_id);
    if (it == receipts_.end()) return false;
    if (it->second.kind != kind || !(it->second.request == request)) {
        if (conflict != nullptr) *conflict = true;
        return true;
    }
    if (cached != nullptr) *cached = it->second.receipt;
    return true;
}

bool WorldRuntime::IsRejectedState(ActionState state) noexcept {
    return state == ActionState::REJECTED ||
           state == ActionState::FAILED ||
           state == ActionState::EXPIRED;
}

bool WorldRuntime::IsTerminalActionState(ActionState state) noexcept {
    return state == ActionState::COMPLETED ||
           state == ActionState::CANCELLED ||
           state == ActionState::INTERRUPTED ||
           state == ActionState::EXPIRED ||
           state == ActionState::FAILED ||
           state == ActionState::REJECTED;
}

bool WorldRuntime::IsLongActionPhaseState(ActionState state) noexcept {
    return state == ActionState::RUNNING ||
           state == ActionState::WAITING ||
           state == ActionState::COMPLETED ||
           state == ActionState::CANCELLED ||
           state == ActionState::INTERRUPTED ||
           state == ActionState::EXPIRED ||
           state == ActionState::FAILED;
}

bool WorldRuntime::IsAllowedTransition(
        ActionState from,
        ActionState to
    ) noexcept {
    switch (from) {
        case ActionState::PREPARED:
            return to == ActionState::RUNNING ||
                   to == ActionState::WAITING ||
                   to == ActionState::CANCELLED ||
                   to == ActionState::EXPIRED ||
                   to == ActionState::FAILED;
        case ActionState::RUNNING:
            return to == ActionState::WAITING ||
                   to == ActionState::COMPLETED ||
                   to == ActionState::CANCELLED ||
                   to == ActionState::INTERRUPTED ||
                   to == ActionState::EXPIRED ||
                   to == ActionState::FAILED;
        case ActionState::WAITING:
            return to == ActionState::RUNNING ||
                   to == ActionState::CANCELLED ||
                   to == ActionState::EXPIRED ||
                   to == ActionState::FAILED;
        default:
            return false;
    }
}

ErrorCode WorldRuntime::ValidateReservations(
        const std::vector<StateMutation>& reservations,
        std::string* error_message
    ) {
    for (const StateMutation& reservation : reservations) {
        if (reservation.operation != MutationOp::ADD ||
            !reservation.value.IsNumeric()) {
            if (error_message != nullptr) {
                *error_message = "资源预约必须是数值 ADD 效果";
            }
            return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
        }
        const auto& value = reservation.value.StorageValue();
        if (std::holds_alternative<i64>(value)) {
            if (std::get<i64>(value) >= 0) {
                if (error_message != nullptr) {
                    *error_message = "资源预约必须从可用量中扣除负的数值效果";
                }
                return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
            }
        } else if (std::holds_alternative<f64>(value)) {
            const f64 amount = std::get<f64>(value);
            if (!std::isfinite(amount) || amount >= 0.0) {
                if (error_message != nullptr) {
                    *error_message = "实数资源预约必须是有限的负值";
                }
                return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
            }
        } else {
            // 无符号整数没有可表示的负 ADD，避免把正数误解为扣费。
            if (error_message != nullptr) {
                *error_message = "无符号资源字段不能直接表示预约扣除";
            }
            return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
        }
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::BuildReservationRelease(
        const std::vector<StateMutation>& reservations,
        std::vector<StateMutation>* releases,
        std::string* error_message
    ) {
    if (releases == nullptr) return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
    const ErrorCode validation = ValidateReservations(reservations, error_message);
    if (validation != ErrorCode::SUCCESS) return validation;
    if (reservations.size() > releases->max_size()) {
        if (error_message != nullptr) *error_message = "资源预约释放数量超出容器范围";
        return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
    }
    releases->clear();
    releases->reserve(reservations.size());
    for (const StateMutation& reservation : reservations) {
        StateMutation release = reservation;
        const auto& value = reservation.value.StorageValue();
        if (std::holds_alternative<i64>(value)) {
            const i64 amount = std::get<i64>(value);
            if (amount == std::numeric_limits<i64>::min()) {
                if (error_message != nullptr) *error_message = "资源预约逆效果发生有符号数溢出";
                return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
            }
            release.value = PropertyValue(-amount);
        } else if (std::holds_alternative<f64>(value)) {
            const f64 amount = std::get<f64>(value);
            const f64 inverse = -amount;
            if (!std::isfinite(inverse)) {
                if (error_message != nullptr) *error_message = "资源预约逆效果产生非有限实数";
                return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
            }
            release.value = PropertyValue(inverse);
        } else {
            if (error_message != nullptr) *error_message = "资源预约逆效果类型不受支持";
            return ErrorCode::ERR_WORLD_RESERVATION_CONFLICT;
        }
        releases->push_back(std::move(release));
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::MergeMutationList(
        const std::vector<StateMutation>& source,
        std::size_t source_index,
        RuleCompositionPolicy policy,
        std::vector<StateMutation>* destination,
        std::map<std::pair<PersistentIdentity, u32>, WorldRuntime::MutationOrigin>* origins,
        std::string* error_message
    ) {
    if (destination == nullptr || origins == nullptr) {
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    const auto can_append_mutation = [destination] {
        return destination->size() < std::numeric_limits<u32>::max() && CanAppend(*destination);
    };
    const auto capacity_error = [error_message] {
        if (error_message != nullptr) *error_message = "同轮效果数量或来源索引超出范围";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    };

    for (const StateMutation& mutation : source) {
        const auto key = std::make_pair(mutation.entity, mutation.field_id);
        const auto origin_it = origins->find(key);
        if (origin_it == origins->end()) {
            if (!can_append_mutation() || !CanAppend(*origins)) return capacity_error();
            const std::size_t destination_index = destination->size();
            destination->push_back(mutation);
            origins->emplace(key, MutationOrigin{
                .source_index = source_index,
                .mutation_index = destination_index,
                .operation = mutation.operation
            });
            continue;
        }

        // 同一个评估器可以按声明顺序对同一字段产生多个效果；其顺序
        // 由该评估器负责。跨评估器的效果必须满足显式组合政策。
        if (origin_it->second.source_index == source_index) {
            if (!can_append_mutation()) return capacity_error();
            destination->push_back(mutation);
            continue;
        }

        const StateMutation& prior = destination->at(origin_it->second.mutation_index);
        const bool same_assignment =
            prior.operation == MutationOp::SET &&
            mutation.operation == MutationOp::SET &&
            prior.value == mutation.value;
        const bool additive_pair =
            prior.operation == MutationOp::ADD &&
            mutation.operation == MutationOp::ADD;
        if (policy == RuleCompositionPolicy::MERGE_COMPATIBLE &&
            (same_assignment || additive_pair)) {
            if (additive_pair) {
                if (!can_append_mutation()) return capacity_error();
                destination->push_back(mutation);
            }
            continue;
        }

        if (error_message != nullptr) {
            *error_message = "多个规则对同一字段提出了未声明的冲突效果";
        }
        return ErrorCode::ERR_WORLD_RULE_CONFLICT;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::MergeEvaluations(
        const std::vector<ActionEvaluation>& evaluations,
        RuleCompositionPolicy policy,
        ActionEvaluation* merged,
        std::string* error_message
    ) {
    if (evaluations.empty() || merged == nullptr) {
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }

    *merged = ActionEvaluation{};
    bool has_non_rejected_state = false;
    bool has_rejected_state = false;
    ActionState selected_state = ActionState::FAILED;
    ActionState rejected_state = ActionState::REJECTED;
    std::map<std::pair<PersistentIdentity, u32>, MutationOrigin> mutation_origins;
    std::map<std::pair<PersistentIdentity, u32>, MutationOrigin> reservation_origins;
    std::set<PersistentIdentity> created_ids;

    for (std::size_t i = 0; i < evaluations.size(); ++i) {
        const ActionEvaluation& evaluation = evaluations[i];
        if (evaluation.state == ActionState::PROPOSED) {
            if (error_message != nullptr) {
                *error_message = "规则评估器返回了未结算的 Proposed 状态";
            }
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }

        if (IsRejectedState(evaluation.state)) {
            if (!evaluation.mutations.empty() ||
                !evaluation.reservation_mutations.empty() || !evaluation.relation_effects.empty() ||
                !evaluation.created_entities.empty()) {
                if (error_message != nullptr) {
                    *error_message = "拒绝、失败或过期的规则结果不能携带状态效果";
                }
                return ErrorCode::ERR_WORLD_ACTION_INVALID;
            }
            if (!has_rejected_state) {
                rejected_state = evaluation.state;
                has_rejected_state = true;
            } else if (rejected_state != evaluation.state) {
                if (error_message != nullptr) {
                    *error_message = "同轮规则返回了不同的终止拒绝状态";
                }
                return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
            }
        } else {
            if (!has_non_rejected_state) {
                selected_state = evaluation.state;
                has_non_rejected_state = true;
            } else if (selected_state != evaluation.state) {
                if (error_message != nullptr) {
                    *error_message = "同轮规则返回了不一致的行动阶段";
                }
                return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
            }
        }

        if (evaluation.resulting_time.has_value()) {
            if (merged->resulting_time.has_value() &&
                merged->resulting_time.value() != evaluation.resulting_time.value()) {
                if (error_message != nullptr) {
                    *error_message = "同轮规则提出了不同的结果时间";
                }
                return ErrorCode::ERR_WORLD_RULE_CONFLICT;
            }
            merged->resulting_time = evaluation.resulting_time;
        }

        if (!AppendReason(merged->reason, evaluation.reason))
            return ErrorCode::ERR_WORLD_ACTION_INVALID;

        const ErrorCode mutation_code = MergeMutationList(
            evaluation.mutations,
            i,
            policy,
            &merged->mutations,
            &mutation_origins,
            error_message
        );
        if (mutation_code != ErrorCode::SUCCESS) return mutation_code;

        const ErrorCode reservation_code = MergeMutationList(
            evaluation.reservation_mutations,
            i,
            policy,
            &merged->reservation_mutations,
            &reservation_origins,
            error_message
        );
        if (reservation_code != ErrorCode::SUCCESS) return reservation_code;
        if (!FitsU32(evaluation.relation_effects.size()) ||
            merged->relation_effects.size() > std::numeric_limits<u32>::max() - evaluation.relation_effects.size() ||
            !CanAppend(merged->relation_effects, evaluation.relation_effects.size()))
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        merged->relation_effects.insert(merged->relation_effects.end(),
            evaluation.relation_effects.begin(), evaluation.relation_effects.end());

        if (!evaluation.created_entities.empty()) {
            if (!FitsU32(evaluation.created_entities.size()) ||
                merged->created_entities.size() > std::numeric_limits<u32>::max() - evaluation.created_entities.size() ||
                !CanAppend(merged->created_entities, evaluation.created_entities.size()))
                return ErrorCode::ERR_WORLD_ACTION_INVALID;
            for (const auto& created : evaluation.created_entities) {
                if (!created.identity.IsValid()) {
                    if (error_message != nullptr) *error_message = "新建实体缺少有效持久身份";
                    return ErrorCode::ERR_WORLD_ACTION_INVALID;
                }
                if (!ValidFieldMap(created.fields)) {
                    if (error_message != nullptr) *error_message = "新建实体初始字段包含无效值";
                    return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
                }
                if (!created_ids.insert(created.identity).second) {
                    if (error_message != nullptr) *error_message = "同轮规则尝试创建相同持久身份的实体";
                    return ErrorCode::ERR_WORLD_RULE_CONFLICT;
                }
                merged->created_entities.push_back(created);
            }
        }
    }

    if (has_rejected_state) {
        // 任一同轮规则拒绝时，整个候选结果不产生效果；这样不会把
        // 另一个规则已经形成的候选变化误当成部分成功。
        merged->state = rejected_state;
        merged->mutations.clear();
        merged->reservation_mutations.clear();
        merged->relation_effects.clear();
        merged->created_entities.clear();
        merged->resulting_time.reset();
        return ErrorCode::SUCCESS;
    }
    if (!has_non_rejected_state) {
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    merged->state = selected_state;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::PrepareEvaluationRelations(
        const ActionSnapshot& base, const std::map<PersistentIdentity, EntityState>& entities,
        ActionId action_id, WorldTime time, const std::vector<RelationEffect>& effects,
        RelationSection* output, std::string* error
    ) {
    if (base.profile == WorldRuntimeProfile::SCALAR) {
        return effects.empty() ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
    if (!base.relations.IsPresent()) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    if (action_id == 0) return ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
    if (base.revision == std::numeric_limits<Revision>::max()) return ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
    RelationState prepared;
    const RelationSettlement settlement{base.address, base.revision + 1, time, action_id, base.request.rule_id};
    const auto code = RelationModel::PrepareEffects(*base.relations.Get(), entities, settlement, effects, &prepared, error);
    if (code != ErrorCode::SUCCESS) return code;
    RelationSection section(prepared);
    output->Swap(section);
    return ErrorCode::SUCCESS;
}

bool WorldRuntime::AppendContributions(
        const std::vector<ActionEvaluation>& results, bool reaction, u32 round, u32 effect_begin,
        std::vector<RelationContribution>* contributions
    ) {
    if (!FitsU32(results.size())) return false;
    for (std::size_t index = 0; index < results.size(); ++index) {
        const auto count = results[index].relation_effects.size();
        if (!FitsU32(count) || count > std::numeric_limits<u32>::max() - effect_begin) return false;
        if (count != 0) {
            if (!CanAppend(*contributions)) return false;
            contributions->push_back({reaction ? RelationEvaluatorRole::REACTION :
                (index == 0 ? RelationEvaluatorRole::PRIMARY : RelationEvaluatorRole::COMPANION),
                static_cast<u32>(reaction || index == 0 ? index : index - 1), round, effect_begin,
                static_cast<u32>(count)});
            effect_begin += static_cast<u32>(count);
        }
    }
    return true;
}

void WorldRuntime::EvaluateRule(
        const RuleDefinition& definition,
        const ActionSnapshot& base_snapshot,
        ActionId action_id,
        const std::map<PersistentIdentity, EntityState>* relation_extra_entities,
        RuleEvaluationTrace& trace,
        std::map<PersistentIdentity, EntityState>& touched_entities) {
    if (base_snapshot.profile == WorldRuntimeProfile::RELATIONS) trace.rule_source = definition.source;
    const auto fail = [&trace](ErrorCode code, const std::string& message) {
        trace.error_code = code;
        trace.reason = message;
    };
    try {
        for (const auto& check : definition.preconditions) {
            std::string reason;
            const auto code = check(base_snapshot, &reason);
            if (code != ErrorCode::SUCCESS) return fail(code, reason);
        }
    } catch (const std::bad_alloc&) { throw; }
    catch (...) { return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "规则资格检查异常"); }
    std::vector<RuleEvaluator> primary_evaluators(0);
    if (!CanAppend(primary_evaluators) || definition.companions.size() > primary_evaluators.max_size() - 1)
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "同轮评估器数量超出容器范围");
    primary_evaluators.reserve(1 + definition.companions.size());
    primary_evaluators.push_back(definition.evaluator);
    primary_evaluators.insert(primary_evaluators.end(), definition.companions.begin(), definition.companions.end());
    std::vector<ActionEvaluation> primary_results(0);
    primary_results.reserve(primary_evaluators.size());
    try {
        for (const auto& evaluator : primary_evaluators) {
            const auto result = evaluator(base_snapshot);
            primary_results.push_back(result);
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "规则评估器抛出异常，候选状态未采用");
    }
    std::string error(0, '\0');
    auto& aggregate = trace.evaluation;
    auto code = MergeEvaluations(primary_results, definition.composition, &aggregate, &error);
    if (code != ErrorCode::SUCCESS) return fail(code, error);
    if (IsRejectedState(aggregate.state)) {
        touched_entities.clear();
        return;
    }
    if (aggregate.resulting_time && *aggregate.resulting_time < base_snapshot.time)
        return fail(ErrorCode::ERR_WORLD_TIME_REGRESSION, "行动结果时间早于其评估时间");
    if (!AppendContributions(primary_results, false, 0, 0, &trace.relation_contributions))
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "关系贡献范围超出记录额度");

    std::map<PersistentIdentity, EntityState> overlay;
    u64 cursor_next_identity = base_snapshot.next_identity;
    std::set<PersistentIdentity> spawned_identities;
    for (auto& created : aggregate.created_entities) {
        if (base_snapshot.entities.contains(created.identity) ||
            (relation_extra_entities != nullptr && relation_extra_entities->contains(created.identity))) {
            return fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "新建实体身份与既有世界实体冲突");
        }
        if (created.identity.value >= cursor_next_identity) {
            cursor_next_identity = created.identity.value == std::numeric_limits<u64>::max()
                ? 0 : (created.identity.value + 1);
        }
        spawned_identities.insert(created.identity);
        EntityState ent;
        ent.identity = created.identity;
        ent.fields.swap(created.fields);
        overlay.emplace(created.identity, std::move(ent));
    }

    if (!FitsU32(aggregate.reservation_mutations.size()) ||
        aggregate.mutations.size() > std::numeric_limits<u32>::max() - aggregate.reservation_mutations.size() ||
        !CanAppend(aggregate.mutations, aggregate.reservation_mutations.size()))
        return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "同轮效果和预约数量超出容器范围");
    trace.primary_mutation_count = static_cast<u32>(aggregate.mutations.size());
    code = ApplyMutationsToOverlay(base_snapshot.entities, overlay, aggregate.mutations, &error);
    if (code != ErrorCode::SUCCESS) return fail(code, error);
    if (!aggregate.reservation_mutations.empty()) {
        code = ApplyMutationsToOverlay(base_snapshot.entities, overlay, aggregate.reservation_mutations, &error);
        if (code != ErrorCode::SUCCESS) return fail(code, error);
    }

    RelationSection candidate_relations;
    if (aggregate.relation_effects.empty()) {
        if (!definition.reactions.empty()) candidate_relations = base_snapshot.relations;
    } else {
        const std::map<PersistentIdentity, EntityState>* rel_entities = &base_snapshot.entities;
        std::map<PersistentIdentity, EntityState> combined_rel;
        if ((relation_extra_entities != nullptr && !relation_extra_entities->empty()) || !aggregate.created_entities.empty()) {
            for (const auto& [id, ent] : base_snapshot.entities) combined_rel[id].identity = ent.identity;
            if (relation_extra_entities != nullptr) {
                for (const auto& [id, ent] : *relation_extra_entities) combined_rel[id].identity = ent.identity;
            }
            for (const auto& [id, ent] : overlay) combined_rel[id].identity = ent.identity;
            rel_entities = &combined_rel;
        }
        code = PrepareEvaluationRelations(base_snapshot, *rel_entities, action_id,
            aggregate.resulting_time.value_or(base_snapshot.time), aggregate.relation_effects, &candidate_relations, &error);
        if (code != ErrorCode::SUCCESS) return fail(code, error);
    }

    if (!definition.reactions.empty()) {
        ActionSnapshot reaction_snapshot = base_snapshot;
        for (const auto& [id, ent] : overlay) {
            reaction_snapshot.entities[id] = ent;
        }
        reaction_snapshot.relations = candidate_relations;
        reaction_snapshot.time = aggregate.resulting_time.value_or(base_snapshot.time);
        reaction_snapshot.next_identity = cursor_next_identity;

        std::map<PersistentIdentity, EntityState> reaction_rel_entities;
        if (base_snapshot.profile == WorldRuntimeProfile::RELATIONS &&
            relation_extra_entities != nullptr && !relation_extra_entities->empty()) {
            reaction_rel_entities = *relation_extra_entities;
            for (const auto& [id, ent] : reaction_snapshot.entities) {
                reaction_rel_entities[id] = ent;
            }
        }

        while (true) {
            std::vector<ActionEvaluation> results(0);
            results.reserve(definition.reactions.size());
            try {
                for (const auto& evaluator : definition.reactions) {
                    const auto result = evaluator(reaction_snapshot);
                    results.push_back(result);
                }
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "反应规则评估器抛出异常，候选状态未采用");
            }
            ActionEvaluation reaction;
            error.clear();
            code = MergeEvaluations(results, definition.composition, &reaction, &error);
            if (code != ErrorCode::SUCCESS) return fail(code, error);
            if (!reaction.reservation_mutations.empty())
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "即时反应不能携带资源预约效果");
            if (IsRejectedState(reaction.state)) break;
            if (reaction.resulting_time && *reaction.resulting_time < reaction_snapshot.time)
                return fail(ErrorCode::ERR_WORLD_TIME_REGRESSION, "反应结果时间早于反应评估时间");
            const WorldTime new_time = reaction.resulting_time.value_or(reaction_snapshot.time);
            if (reaction.mutations.empty() && reaction.relation_effects.empty() &&
                reaction.created_entities.empty() && new_time == reaction_snapshot.time) break;

            // 同一轮重复关闭可解释为多个提案，跨轮已关闭或本结算创建的事实不能再次关闭。
            for (const auto& effect : reaction.relation_effects) {
                if (effect.kind != RelationEffectKind::CLOSE) continue;
                if (!base_snapshot.relations.IsPresent() || !candidate_relations.IsPresent())
                    return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "标量世界不接纳关系效果");
                const auto original = base_snapshot.relations.Get()->facts.find(effect.identity);
                const auto current = candidate_relations.Get()->facts.find(effect.identity);
                if (original == base_snapshot.relations.Get()->facts.end() ||
                    current == candidate_relations.Get()->facts.end() || current->second.closed.has_value())
                    return fail(ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT, "反应不能关闭暂身份或已关闭事实");
            }

            std::map<PersistentIdentity, EntityState> round_overlay;
            u64 next_cursor_after_round = cursor_next_identity;
            for (auto& created : reaction.created_entities) {
                if (reaction_snapshot.entities.contains(created.identity) ||
                    spawned_identities.contains(created.identity) ||
                    (relation_extra_entities != nullptr && relation_extra_entities->contains(created.identity))) {
                    return fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "反应新建实体身份与既有实体冲突");
                }
                if (created.identity.value >= next_cursor_after_round) {
                    next_cursor_after_round = created.identity.value == std::numeric_limits<u64>::max()
                        ? 0 : (created.identity.value + 1);
                }
                EntityState ent;
                ent.identity = created.identity;
                ent.fields.swap(created.fields);
                round_overlay.emplace(created.identity, std::move(ent));
            }
            code = ApplyMutationsToOverlay(reaction_snapshot.entities, round_overlay, reaction.mutations, &error);
            if (code != ErrorCode::SUCCESS) return fail(code, error);

            bool entities_changed = !reaction.created_entities.empty();
            if (!entities_changed) {
                for (const auto& [id, next_ent] : round_overlay) {
                    const auto prev_it = reaction_snapshot.entities.find(id);
                    if (prev_it == reaction_snapshot.entities.end() || !(prev_it->second == next_ent)) {
                        entities_changed = true;
                        break;
                    }
                }
            }

            if (!FitsU32(reaction.relation_effects.size()) ||
                aggregate.relation_effects.size() > std::numeric_limits<u32>::max() - reaction.relation_effects.size() ||
                !CanAppend(aggregate.relation_effects, reaction.relation_effects.size()) ||
                !FitsU32(reaction.created_entities.size()) ||
                aggregate.created_entities.size() > std::numeric_limits<u32>::max() - reaction.created_entities.size() ||
                !CanAppend(aggregate.created_entities, reaction.created_entities.size()))
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "即时反应关系或新建实体数量超出容器范围");

            std::vector<RelationEffect> all_relations;
            RelationSection next_relations;
            if (base_snapshot.profile == WorldRuntimeProfile::RELATIONS || !reaction.relation_effects.empty()) {
                all_relations = aggregate.relation_effects;
                all_relations.insert(all_relations.end(), reaction.relation_effects.begin(), reaction.relation_effects.end());
                std::map<PersistentIdentity, EntityState> round_rel_view;
                const std::map<PersistentIdentity, EntityState>* rel_ent = &reaction_snapshot.entities;
                if (!reaction_rel_entities.empty() || !reaction.created_entities.empty()) {
                    round_rel_view = !reaction_rel_entities.empty() ? reaction_rel_entities : reaction_snapshot.entities;
                    for (const auto& [id, ent] : round_overlay) round_rel_view[id] = ent;
                    rel_ent = &round_rel_view;
                }
                code = PrepareEvaluationRelations(base_snapshot, *rel_ent, action_id, new_time,
                    all_relations, &next_relations, &error);
                if (code != ErrorCode::SUCCESS) return fail(code, error);
            }

            // 比较真实数据和时刻；同值SET、ADD(0)不是已接受的效果轮次。
            if (!entities_changed && next_relations == candidate_relations && new_time == reaction_snapshot.time) break;
            if (trace.reaction_rounds >= definition.budget.max_reaction_rounds)
                return fail(ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED, "即时反应轮次超过声明额度");
            u64 derived = static_cast<u64>(reaction.mutations.size()) + reaction.relation_effects.size() + reaction.created_entities.size();
            if (derived == 0 && new_time > reaction_snapshot.time) derived = 1;
            if (derived > definition.budget.max_derived_events ||
                trace.derived_event_count > definition.budget.max_derived_events - derived)
                return fail(ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED, "即时派生工作超过声明额度");
            if (!FitsU32(reaction.mutations.size()) ||
                aggregate.mutations.size() > std::numeric_limits<u32>::max() - reaction.mutations.size() ||
                !CanAppend(aggregate.mutations, reaction.mutations.size()))
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "即时反应效果数量超出容器范围");
            if (!AppendContributions(results, true, trace.reaction_rounds + 1,
                    static_cast<u32>(aggregate.relation_effects.size()), &trace.relation_contributions))
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "反应贡献范围超出记录额度");
            aggregate.mutations.insert(aggregate.mutations.end(), reaction.mutations.begin(), reaction.mutations.end());
            for (const auto& created : reaction.created_entities) {
                spawned_identities.insert(created.identity);
                aggregate.created_entities.push_back(created);
            }
            cursor_next_identity = next_cursor_after_round;
            aggregate.relation_effects.swap(all_relations);
            if (reaction.resulting_time) aggregate.resulting_time = reaction.resulting_time;
            if (!AppendReason(aggregate.reason, reaction.reason))
                return fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "即时反应原因文本超出容器范围");
            for (auto& [id, ent] : round_overlay) {
                reaction_snapshot.entities[id] = ent;
                if (!reaction_rel_entities.empty()) reaction_rel_entities[id] = ent;
                overlay[id] = std::move(ent);
            }
            candidate_relations.Swap(next_relations);
            reaction_snapshot.relations = candidate_relations;
            reaction_snapshot.time = new_time;
            reaction_snapshot.next_identity = cursor_next_identity;
            ++trace.reaction_rounds;
            trace.derived_event_count += static_cast<u32>(derived);
        }
    }
    if (!aggregate.created_entities.empty()) {
        for (auto& created : aggregate.created_entities) {
            if (const auto oit = overlay.find(created.identity); oit != overlay.end()) {
                created.fields.swap(oit->second.fields);
                overlay.erase(oit);
            }
        }
    }
    touched_entities.swap(overlay);
}

ErrorCode WorldRuntime::CheckRuleOutcome(const RuleDefinition& definition,
        const ActionSnapshot& before, const WorldCheckpoint& candidate, std::string* error) {
    try {
        for (const auto& check : definition.postconditions) {
            const auto code = check(before, candidate, error);
            if (code != ErrorCode::SUCCESS) return code;
        }
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) { throw; }
    catch (...) {
        if (error) *error = "规则后果检查异常";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }
}

void WorldRuntime::CopyFilteredEntitiesLocked(const SnapshotEntityFilter& filter, std::map<PersistentIdentity, EntityState>& out) const {
    EnsurePartitionIndexSyncedLocked();
    if (cached_excluded_fields_ != filter.exclude_matching_fields) {
        auto fields = filter.exclude_matching_fields;
        filtered_partitions_.clear();
        cached_excluded_fields_.swap(fields);
    }
    for (const auto& [id, source] : partitions_) {
        if (!source) continue;
        auto& cached = filtered_partitions_[id];
        if (cached.source.lock() != source) {
            FilteredPartition next{source, {}};
            source->ForEachEntity([&](const EntityState& entity) {
                if (filter.exclude_matching_fields.empty()) {
                    next.selected.push_back(&entity);
                    return;
                }
                for (const auto& [field, expected] : filter.exclude_matching_fields) {
                    const auto found = entity.fields.find(field);
                    if (found == entity.fields.end() || found->second != expected) {
                        next.selected.push_back(&entity);
                        break;
                    }
                }
            });
            cached = std::move(next);
        }
        for (const auto* entity : cached.selected)
            out.emplace_hint(out.end(), entity->identity, *entity);
    }
    if (filtered_partitions_.size() > partitions_.size()) {
        std::erase_if(filtered_partitions_, [&](const auto& entry) { return !partitions_.contains(entry.first); });
    }
    if (const auto* state = relations_.Get()) {
        for (const auto& [id, fact] : state->facts) {
            (void)id;
            for (const auto& endpoint : fact.spec.endpoints) {
                if (out.contains(endpoint.entity)) continue;
                if (const auto it = entities_.find(endpoint.entity); it != entities_.end())
                    out.emplace(it->first, it->second);
            }
        }
    }
}

WorldSnapshot WorldRuntime::SnapshotLocked(const SnapshotEntityFilter* filter) const {
    WorldSnapshot snapshot;
    snapshot.address = address_;
    snapshot.time_domain = time_domain_;
    snapshot.revision = current_revision_;
    snapshot.time = current_time_;
    if (filter) CopyFilteredEntitiesLocked(*filter, snapshot.entities);
    else snapshot.entities = entities_;
    snapshot.profile = profile_;
    snapshot.relations = relations_;
    snapshot.branch = branch_;
    return snapshot;
}

bool WorldRuntime::ValidFieldMap(const std::map<u32, PropertyValue>& fields) noexcept {
    for (const auto& [field_id, value] : fields) {
        (void)field_id;
        if (!value.IsPresent() || (value.Kind() == PropertyValueKind::REAL &&
            !std::isfinite(std::get<f64>(value.StorageValue())))) {
            return false;
        }
    }
    return true;
}

bool WorldRuntime::ValueAtLeast(
        const PropertyValue& actual,
        const PropertyValue& minimum
    ) noexcept {
    if (!actual.IsNumeric() || !minimum.IsNumeric()) return false;
    const auto& lhs = actual.StorageValue();
    const auto& rhs = minimum.StorageValue();
    if (std::holds_alternative<i64>(lhs) && std::holds_alternative<i64>(rhs)) {
        return std::get<i64>(lhs) >= std::get<i64>(rhs);
    }
    if (std::holds_alternative<u64>(lhs) && std::holds_alternative<u64>(rhs)) {
        return std::get<u64>(lhs) >= std::get<u64>(rhs);
    }
    if (std::holds_alternative<f64>(lhs) && std::holds_alternative<f64>(rhs)) {
        const f64 l = std::get<f64>(lhs);
        const f64 r = std::get<f64>(rhs);
        return std::isfinite(l) && std::isfinite(r) && l >= r;
    }
    if (std::holds_alternative<i64>(lhs) && std::holds_alternative<u64>(rhs)) {
        const i64 l = std::get<i64>(lhs);
        return l >= 0 && static_cast<u64>(l) >= std::get<u64>(rhs);
    }
    if (std::holds_alternative<u64>(lhs) && std::holds_alternative<i64>(rhs)) {
        const i64 r = std::get<i64>(rhs);
        return r < 0 || std::get<u64>(lhs) >= static_cast<u64>(r);
    }
    return false;
}

ErrorCode WorldRuntime::ApplySingleMutation(
        EntityState& entity,
        u32 field_id,
        MutationOp op,
        const PropertyValue& value,
        std::string* error_message
    ) {
    if (!value.IsPresent() || (value.Kind() == PropertyValueKind::REAL &&
        !std::isfinite(std::get<f64>(value.StorageValue())))) {
        if (error_message != nullptr) *error_message = "状态效果使用了未定义值";
        return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    }

    auto& fields = entity.fields;
    if (op==MutationOp::REMOVE) {
        const auto current=fields.find(field_id);
        if (current==fields.end() || current->second!=value) {
            if (error_message) *error_message="移除属性时对象状态已改变";
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }
        fields.erase(current);
        return ErrorCode::SUCCESS;
    }
    if (op == MutationOp::SET) {
        fields[field_id] = value;
        return ErrorCode::SUCCESS;
    }
    if (op != MutationOp::ADD) {
        if (error_message != nullptr) *error_message = "状态效果操作码未定义";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    }

    const auto field_it = fields.find(field_id);
    if (field_it == fields.end()) {
        if (error_message != nullptr) *error_message = "累加效果要求目标字段已经存在";
        return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
    }

    PropertyValue& current = field_it->second;
    const auto& lhs = current.StorageValue();
    const auto& rhs = value.StorageValue();
    if (std::holds_alternative<i64>(lhs) && std::holds_alternative<i64>(rhs)) {
        const i64 left = std::get<i64>(lhs);
        const i64 right = std::get<i64>(rhs);
        if ((right > 0 && left > std::numeric_limits<i64>::max() - right) ||
            (right < 0 && left < std::numeric_limits<i64>::min() - right)) {
            if (error_message != nullptr) *error_message = "有符号数值累加溢出";
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }
        current = PropertyValue(left + right);
    } else if (std::holds_alternative<u64>(lhs) && std::holds_alternative<u64>(rhs)) {
        const u64 left = std::get<u64>(lhs);
        const u64 right = std::get<u64>(rhs);
        if (left > std::numeric_limits<u64>::max() - right) {
            if (error_message != nullptr) *error_message = "无符号数值累加溢出";
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }
        current = PropertyValue(left + right);
    } else if (std::holds_alternative<f64>(lhs) && std::holds_alternative<f64>(rhs)) {
        const f64 result = std::get<f64>(lhs) + std::get<f64>(rhs);
        if (!std::isfinite(result)) {
            if (error_message != nullptr) *error_message = "实数累加产生非有限值";
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }
        current = PropertyValue(result);
    } else {
        if (error_message != nullptr) *error_message = "累加效果的左右值类型不一致或不是数值";
        return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::ApplyMutationsToOverlay(
        const std::map<PersistentIdentity, EntityState>& base,
        std::map<PersistentIdentity, EntityState>& overlay,
        const std::vector<StateMutation>& mutations,
        std::string* error_message
    ) {
    for (const StateMutation& mutation : mutations) {
        if (!mutation.entity.IsValid()) {
            if (error_message != nullptr) *error_message = "状态效果缺少有效持久身份";
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
        auto oit = overlay.find(mutation.entity);
        if (oit == overlay.end()) {
            const auto bit = base.find(mutation.entity);
            if (bit == base.end()) {
                if (error_message != nullptr) *error_message = "状态效果目标实体不存在";
                return ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
            }
            oit = overlay.emplace(mutation.entity, bit->second).first;
        }
        const auto code = ApplySingleMutation(
            oit->second, mutation.field_id, mutation.operation, mutation.value, error_message);
        if (code != ErrorCode::SUCCESS) return code;
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldRuntime::ApplyMutations(
        std::map<PersistentIdentity, EntityState>& candidate,
        const std::vector<StateMutation>& mutations,
        std::string* error_message
    ) {
    for (const StateMutation& mutation : mutations) {
        if (!mutation.entity.IsValid()) {
            if (error_message != nullptr) *error_message = "状态效果缺少有效持久身份";
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
        const auto entity_it = candidate.find(mutation.entity);
        if (entity_it == candidate.end()) {
            if (error_message != nullptr) *error_message = "状态效果目标实体不存在";
            return ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
        }
        const auto code = ApplySingleMutation(
            entity_it->second, mutation.field_id, mutation.operation, mutation.value, error_message);
        if (code != ErrorCode::SUCCESS) return code;
    }
    return ErrorCode::SUCCESS;
}

void WorldRuntime::EnsurePartitionIndexSyncedLocked() const {
    if (partition_sync_generation_ == binding_generation_) return;
    std::map<PersistentIdentity, PartitionId> rebuilt_ep;
    std::map<PartitionId, WorldPartitionChunk> rebuilt_parts;
    std::map<PartitionId, Revision> rebuilt_part_revs;
    std::map<PersistentIdentity, Revision> rebuilt_ent_revs;
    std::map<std::pair<PersistentIdentity, u32>, Revision> rebuilt_field_revs;

    struct GroupedPartition {
        std::map<u64, std::map<u64, std::map<PersistentIdentity, EntityState>>> groups;
        std::size_t count = 0;
    };
    std::map<PartitionId, GroupedPartition> grouped;
    for (const auto& [identity, entity] : entities_) {
        const auto old_part_it = entity_partitions_.find(identity);
        const PartitionId pid = (old_part_it != entity_partitions_.end() && old_part_it->second != 0)
            ? old_part_it->second
            : DefaultPartitionFor(identity);
        rebuilt_ep.emplace(identity, pid);
        const u64 page_index = identity.value >> kPartitionPageShift;
        const u64 group_index = page_index >> kPartitionGroupShift;
        auto& gp = grouped[pid];
        gp.groups[group_index][page_index].emplace(identity, entity);
        ++gp.count;
        rebuilt_part_revs[pid] = current_revision_;
        rebuilt_ent_revs[identity] = current_revision_;
        for (const auto& [field_id, val] : entity.fields) {
            (void)val;
            rebuilt_field_revs[std::make_pair(identity, field_id)] = current_revision_;
        }
    }
    for (auto& [pid, gp] : grouped) {
        auto bucket = std::make_shared<WorldPartitionBucket>();
        bucket->partition_id = pid;
        bucket->revision = current_revision_;
        bucket->version = 1;
        bucket->entity_count = gp.count;
        for (auto& [group_index, pages] : gp.groups) {
            auto group = std::make_shared<WorldPartitionPageGroup>();
            for (auto& [page_index, ents] : pages) {
                auto page = std::make_shared<WorldPartitionPage>();
                page->entities.swap(ents);
                group->pages.emplace(page_index, std::move(page));
            }
            bucket->groups.emplace(group_index, std::move(group));
        }
        rebuilt_parts.emplace(pid, std::move(bucket));
    }

    entity_partitions_.swap(rebuilt_ep);
    partitions_.swap(rebuilt_parts);
    partition_write_revisions_.swap(rebuilt_part_revs);
    entity_write_revisions_.swap(rebuilt_ent_revs);
    field_write_revisions_.swap(rebuilt_field_revs);
    partition_sync_generation_ = binding_generation_;
}

PartitionId WorldRuntime::PartitionOfLocked(PersistentIdentity identity) const noexcept {
    if (!identity.IsValid()) return 0;
    if (const auto it = entity_partitions_.find(identity); it != entity_partitions_.end()) {
        return it->second;
    }
    return entities_.find(identity) != entities_.end() ? DefaultPartitionFor(identity) : 0;
}

EntityReceipt WorldRuntime::CreateEntityInPartitionImpl(
        std::optional<PartitionId> explicit_partition,
        PersistentIdentity requested_identity,
        const std::map<u32, PropertyValue>& initial_fields
    ) {
    EntityReceipt receipt;
    if (!address_.IsValid()) {
        receipt.error_code = ErrorCode::ERR_WORLD_INVALID_ID;
        return receipt;
    }
    if (!ValidFieldMap(initial_fields)) {
        receipt.error_code = ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
        return receipt;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    try {
        EnsurePartitionIndexSyncedLocked();
        if (!CanAdvanceRevisionLocked()) {
            receipt.error_code = ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
            return receipt;
        }
        if (!CanAllocateEventIdLocked()) {
            receipt.error_code = ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
            return receipt;
        }

        PersistentIdentity identity = requested_identity;
        u64 next_identity_after = next_identity_;
        if (!identity.IsValid()) {
            if (next_identity_after == 0) {
                receipt.error_code = ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
                return receipt;
            }
            identity = PersistentIdentity{TakeSequence(next_identity_after)};
        } else if (identity.value >= next_identity_after) {
            next_identity_after = identity.value == std::numeric_limits<u64>::max()
                ? 0 : (identity.value + 1);
        }

        if (entities_.find(identity) != entities_.end()) {
            receipt.error_code = ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
            return receipt;
        }
        if (entities_.size() >= entities_.max_size() || !CanAppend(events_)) {
            receipt.error_code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
            return receipt;
        }

        const PartitionId partition_id = explicit_partition.value_or(DefaultPartitionFor(identity));
        const Revision new_revision = current_revision_ + 1;
        u64 next_event_after = next_event_id_;
        const EventId event_id = TakeSequence(next_event_after);
        const PublicationOrigin origin = OriginForPublication(
            profile_, address_, time_domain_, definition_version_, time_domain_version_,
            event_id, new_revision, current_time_, WorldEventKind::ENTITY_CREATED, identity);

        EntityState entity;
        entity.identity = identity;
        entity.fields = initial_fields;
        entity.born = origin;

        const WorldEvent event{
            .event_id = event_id,
            .kind = WorldEventKind::ENTITY_CREATED,
            .address = address_,
            .revision = new_revision,
            .time = current_time_,
            .action_id = 0,
            .rule_id = 0,
            .mutation_count = 0,
            .origin = origin,
            .entity_identity = profile_ == WorldRuntimeProfile::RELATIONS ? identity : PersistentIdentity{}
        };

        std::map<PersistentIdentity, EntityState> staged_entities;
        staged_entities.emplace(identity, entity);
        auto entity_node = staged_entities.extract(identity);

        std::map<PersistentIdentity, PartitionId> staged_part_idx;
        staged_part_idx.emplace(identity, partition_id);
        auto part_idx_node = staged_part_idx.extract(identity);

        WorldPartitionChunk next_chunk = detail::PartitionUpsertEntity(
            FindPartitionLocked(partition_id), partition_id, new_revision, entity);
        const auto part_it = partitions_.find(partition_id);
        std::map<PartitionId, WorldPartitionChunk> staged_part;
        std::map<PartitionId, WorldPartitionChunk>::node_type part_node;
        if (part_it == partitions_.end()) {
            staged_part.emplace(partition_id, next_chunk);
            part_node = staged_part.extract(partition_id);
        }

        const auto pr_it = partition_write_revisions_.find(partition_id);
        std::map<PartitionId, Revision> staged_pr;
        std::map<PartitionId, Revision>::node_type pr_node;
        if (pr_it == partition_write_revisions_.end()) {
            staged_pr.emplace(partition_id, new_revision);
            pr_node = staged_pr.extract(partition_id);
        }

        std::map<PersistentIdentity, Revision> staged_er;
        staged_er.emplace(identity, new_revision);
        auto er_node = staged_er.extract(identity);

        std::vector<std::map<std::pair<PersistentIdentity, u32>, Revision>::node_type> fr_nodes(0);
        {
            std::map<std::pair<PersistentIdentity, u32>, Revision> staged_fr;
            fr_nodes.reserve(initial_fields.size());
            for (const auto& [field_id, val] : initial_fields) {
                (void)val;
                const auto key = std::make_pair(identity, field_id);
                staged_fr.emplace(key, new_revision);
                fr_nodes.push_back(staged_fr.extract(key));
            }
        }

        TransactionContext occ_write{};
        occ_write.tx_id = 1;
        occ_write.state = TransactionState::TX_STATE_PENDING;
        OCCTransactionEngine::RecordWrite(occ_write, identity.value, 0);
        for (const auto& [field_id, val] : initial_fields) {
            (void)val;
            OCCTransactionEngine::RecordWrite(occ_write, identity.value, field_id);
        }

        detail::EnsureAppendCapacity(events_, 1);

        entities_.insert(std::move(entity_node));
        entity_partitions_.insert(std::move(part_idx_node));
        if (part_it != partitions_.end()) {
            part_it->second.swap(next_chunk);
        } else {
            partitions_.insert(std::move(part_node));
        }
        if (pr_it != partition_write_revisions_.end()) {
            pr_it->second = new_revision;
        } else {
            partition_write_revisions_.insert(std::move(pr_node));
        }
        entity_write_revisions_.insert(std::move(er_node));
        for (auto& fr_node : fr_nodes) field_write_revisions_.insert(std::move(fr_node));
        events_.push_back(event);
        current_revision_ = new_revision;
        next_identity_ = next_identity_after;
        next_event_id_ = next_event_after;
        checkpoint_installed_ = true;
        ++mutation_seq_;
        ++metrics_.incremental_commits;
        ++metrics_.partition_chunk_updates;
        occ_write_history_.RecordCommit(new_revision, occ_write.write_bloom);

        receipt.error_code = ErrorCode::SUCCESS;
        receipt.identity = identity;
        receipt.revision = new_revision;
        receipt.origin = origin;
        return receipt;
    } catch (const std::bad_alloc&) {
        receipt.error_code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        return receipt;
    }
}

} // namespace worldloom::kernel
