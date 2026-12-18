#include <worldloom/kernel/world_persistence.hpp>

namespace worldloom::kernel {

ErrorCode WorldCheckpointCodec::Encode(
        const WorldCheckpoint& checkpoint,
        std::vector<u8>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点编码输出不能为空",
            error_message
        );
    }
    const bool relations = checkpoint.schema_version == kRelationsWorldCheckpointSchemaVersion &&
        checkpoint.profile == WorldRuntimeProfile::RELATIONS;
    if (checkpoint.schema_version != kWorldCheckpointSchemaVersion && !relations) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "检查点版本不是当前编码器支持的版本",
            error_message
        );
    }
    if (checkpoint.definition_version == 0 ||
        checkpoint.time_domain_version == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "检查点定义版本或时间域版本不能为零",
            error_message
        );
    }
    if (!relations && !WorldRuntime::IsScalarCheckpointRepresentation(checkpoint)) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "schema2不能保存关系及来源扩展", error_message);
    }

    try {
        if (relations) {
            const auto code = WorldRuntime::CheckCheckpoint(checkpoint, error_message);
            if (code != ErrorCode::SUCCESS) return code;
        }
        ByteWriter payload(relations ? static_cast<std::size_t>(kWorldCheckpointMaxPayloadBytes) :
            std::numeric_limits<std::size_t>::max());
        if ((relations && !payload.PutU8(static_cast<u8>(checkpoint.profile))) ||
            !WriteCheckpointPayload(checkpoint, &payload) ||
            (relations && !WriteRelationExtension(checkpoint, &payload))) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点字段或集合无法编码",
                error_message
            );
        }
        if (checkpoint.history_floor_revision != 0 || checkpoint.history_floor_action_id != 0) {
            constexpr u32 kHistoryFloorMagic = 0x48464C31u; // "HFL1"
            if (!payload.PutU32(kHistoryFloorMagic) ||
                !payload.PutU64(checkpoint.history_floor_revision) ||
                !payload.PutU64(checkpoint.history_floor_action_id)) {
                return Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点历史下界扩展无法编码",
                    error_message
                );
            }
        }
        if (payload.bytes.size() > kWorldCheckpointMaxPayloadBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点载荷超过允许大小",
                error_message
            );
        }

        ByteWriter encoded(relations ? static_cast<std::size_t>(kWorldCheckpointMaxPayloadBytes) +
            kWorldCheckpointHeaderBytes : std::numeric_limits<std::size_t>::max());
        if (!encoded.PutU32(kWorldCheckpointMagic) ||
            !encoded.PutU32(checkpoint.schema_version) ||
            !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
            !encoded.PutU64(Checksum(payload.bytes)) ||
            !encoded.PutBytes(payload.bytes)) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点外层头部无法编码",
                error_message
            );
        }
        if (relations) output->swap(encoded.bytes);
        else *output = std::move(encoded.bytes);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Fail(
            ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "检查点编码分配失败",
            error_message
        );
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点编码准备失败",
            error_message
        );
    }
}

ErrorCode WorldCheckpointCodec::Decode(
        std::span<const u8> input,
        WorldCheckpoint* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点解码输出不能为空",
            error_message
        );
    }
    try {
        if (input.size() < kWorldCheckpointHeaderBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点头部不完整",
                error_message
            );
        }

        u32 version = 0;
        u64 payload_bytes = 0;
        u64 checksum = 0;
        const auto header_code = ReadHeader(input.first(kWorldCheckpointHeaderBytes),
            &version, &payload_bytes, &checksum, error_message);
        if (header_code != ErrorCode::SUCCESS) return header_code;
        if (payload_bytes != static_cast<u64>(input.size() - kWorldCheckpointHeaderBytes)) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点载荷长度与头部不一致",
                error_message
            );
        }
        const auto payload = input.subspan(kWorldCheckpointHeaderBytes);
        if (Checksum(payload) != checksum) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点校验值不匹配",
                error_message
            );
        }

        WorldCheckpoint decoded;
        decoded.schema_version = version;
        const bool relations = version == kRelationsWorldCheckpointSchemaVersion;
        ByteReader reader(payload, relations);
        u8 profile = 0;
        if ((relations && (!reader.ReadU8(&profile) || profile != static_cast<u8>(WorldRuntimeProfile::RELATIONS))) ||
            !ReadCheckpointPayload(&reader, &decoded) ||
            (relations && !ReadRelationExtension(&reader, &decoded))) {
            return Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点载荷字段缺失、重复或包含尾部数据",
                error_message
            );
        }
        if (!reader.Done()) {
            constexpr u32 kHistoryFloorMagic = 0x48464C31u; // "HFL1"
            u32 ext_magic = 0;
            u64 floor_rev = 0;
            u64 floor_action = 0;
            if (reader.Remaining() != 20 || !reader.ReadU32(&ext_magic) || ext_magic != kHistoryFloorMagic ||
                !reader.ReadU64(&floor_rev) || !reader.ReadU64(&floor_action) || !reader.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "检查点载荷字段缺失、重复或包含尾部数据",
                    error_message
                );
            }
            decoded.history_floor_revision = floor_rev;
            decoded.history_floor_action_id = floor_action;
        }
        if (relations) {
            decoded.profile = WorldRuntimeProfile::RELATIONS;
            const auto code = WorldRuntime::CheckCheckpoint(decoded, error_message);
            if (code != ErrorCode::SUCCESS) return code;
        }
        output->Swap(decoded);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Fail(
            ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "检查点解码分配失败",
            error_message
        );
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点解码准备失败",
            error_message
        );
    }
}

ErrorCode WorldCheckpointCodec::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

ErrorCode WorldCheckpointCodec::ReadHeader(
        std::span<const u8> input, u32* version, u64* payload_bytes,
        u64* checksum, std::string* error_message
    ) {
    ByteReader header(input);
    u32 magic = 0;
    if (!header.ReadU32(&magic) || !header.ReadU32(version) ||
        !header.ReadU64(payload_bytes) || !header.ReadU64(checksum) || !header.Done()) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点头部字段无法读取", error_message);
    }
    if (magic != kWorldCheckpointMagic) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点魔数不匹配", error_message);
    }
    if (*version != kWorldCheckpointSchemaVersion && *version != kRelationsWorldCheckpointSchemaVersion) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "检查点版本尚未支持", error_message);
    }
    if (*payload_bytes > kWorldCheckpointMaxPayloadBytes) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点载荷长度与头部不一致", error_message);
    }
    return ErrorCode::SUCCESS;
}

u64 WorldCheckpointCodec::Checksum(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (const u8 byte : bytes) {
        result ^= static_cast<u64>(byte);
        result *= 1099511628211ull;
    }
    return result;
}

i64 WorldCheckpointCodec::DecodeSigned(u64 bits) noexcept {
    i64 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool WorldCheckpointCodec::PutCount(std::size_t count, WorldCheckpointCodec::ByteWriter* writer) {
    return writer != nullptr &&
           static_cast<u64>(count) <= kWorldCheckpointMaxCollectionItems &&
           writer->PutU64(static_cast<u64>(count));
}

bool WorldCheckpointCodec::WriteProperty(
        const PropertyValue& value,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    if (writer == nullptr) return false;
    const auto& storage = value.StorageValue();
    if (std::holds_alternative<std::monostate>(storage)) return writer->PutU8(0);
    if (std::holds_alternative<bool>(storage)) {
        return writer->PutU8(1) && writer->PutU8(std::get<bool>(storage) ? 1 : 0);
    }
    if (std::holds_alternative<i64>(storage)) {
        return writer->PutU8(2) && writer->PutU64(static_cast<u64>(std::get<i64>(storage)));
    }
    if (std::holds_alternative<u64>(storage)) {
        return writer->PutU8(3) && writer->PutU64(std::get<u64>(storage));
    }
    if (std::holds_alternative<f64>(storage)) {
        u64 bits = 0;
        const f64 number = std::get<f64>(storage);
        std::memcpy(&bits, &number, sizeof(bits));
        return writer->PutU8(4) && writer->PutU64(bits);
    }
    return writer->PutU8(5) && writer->PutString(std::get<std::string>(storage));
}

bool WorldCheckpointCodec::ReadProperty(
        WorldCheckpointCodec::ByteReader* reader,
        PropertyValue* value
    ) {
    if (reader == nullptr || value == nullptr) return false;
    u8 kind = 0;
    if (!reader->ReadU8(&kind)) return false;
    switch (kind) {
        case 0:
            *value = PropertyValue{};
            return true;
        case 1: {
            u8 boolean = 0;
            if (!reader->ReadU8(&boolean) || boolean > 1) return false;
            *value = PropertyValue(boolean != 0);
            return true;
        }
        case 2: {
            i64 number = 0;
            if (!reader->ReadI64(&number)) return false;
            *value = PropertyValue(number);
            return true;
        }
        case 3: {
            u64 number = 0;
            if (!reader->ReadU64(&number)) return false;
            *value = PropertyValue(number);
            return true;
        }
        case 4: {
            f64 number = 0.0;
            if (!reader->ReadF64(&number)) return false;
            *value = PropertyValue(number);
            return true;
        }
        case 5: {
            std::string text(0, '\0');
            if (!reader->ReadString(&text)) return false;
            // 同步复制传值，避免 Debug 字符串的 noexcept 移动代理分配终止。
            *value = PropertyValue(text);
            return true;
        }
        default:
            return false;
    }
}

bool WorldCheckpointCodec::WriteRequest(
        const ActionRequest& request,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    if (writer == nullptr) return false;
    return writer->PutU64(request.address.world_id) &&
           writer->PutU64(request.address.branch_id) &&
           writer->PutU64(request.actor.value) &&
           writer->PutU64(request.target.value) &&
           writer->PutU64(request.rule_id) &&
           writer->PutU64(request.request_id) &&
           writer->PutU64(request.expected_revision) &&
           writer->PutU8(request.at_time.has_value() ? 1 : 0) &&
           (!request.at_time.has_value() || writer->PutU64(static_cast<u64>(*request.at_time))) &&
           writer->PutString(request.parameters) &&
           writer->PutU64(request.action_id) &&
           writer->PutU8(static_cast<u8>(request.requested_state));
}

bool WorldCheckpointCodec::ReadRequest(
        WorldCheckpointCodec::ByteReader* reader,
        ActionRequest* request
    ) {
    if (reader == nullptr || request == nullptr) return false;
    u64 world_id = 0;
    u64 branch_id = 0;
    u64 actor = 0;
    u64 target = 0;
    u64 rule_id = 0;
    u64 request_id = 0;
    u64 expected_revision = 0;
    u8 has_time = 0;
    u64 encoded_time = 0;
    u8 state = 0;
    if (!reader->ReadU64(&world_id) || !reader->ReadU64(&branch_id) ||
        !reader->ReadU64(&actor) || !reader->ReadU64(&target) ||
        !reader->ReadU64(&rule_id) || !reader->ReadU64(&request_id) ||
        !reader->ReadU64(&expected_revision) || !reader->ReadU8(&has_time) ||
        has_time > 1 || (has_time != 0 && !reader->ReadU64(&encoded_time)) ||
        !reader->ReadString(&request->parameters) ||
        !reader->ReadU64(&request->action_id) || !reader->ReadU8(&state)) {
        return false;
    }
    request->address = WorldAddress{.world_id = world_id, .branch_id = branch_id};
    request->actor = PersistentIdentity{actor};
    request->target = PersistentIdentity{target};
    request->rule_id = rule_id;
    request->request_id = request_id;
    request->expected_revision = expected_revision;
    request->at_time.reset();
    if (has_time != 0) {
        request->at_time = DecodeSigned(encoded_time);
    }
    request->requested_state = static_cast<ActionState>(state);
    return true;
}

bool WorldCheckpointCodec::WriteMutation(
        const StateMutation& mutation,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    return writer != nullptr &&
           writer->PutU64(mutation.entity.value) &&
           writer->PutU32(mutation.field_id) &&
           writer->PutU8(static_cast<u8>(mutation.operation)) &&
           WriteProperty(mutation.value, writer);
}

bool WorldCheckpointCodec::ReadMutation(
        WorldCheckpointCodec::ByteReader* reader,
        StateMutation* mutation
    ) {
    if (reader == nullptr || mutation == nullptr) return false;
    u64 identity = 0;
    u32 field_id = 0;
    u8 operation = 0;
    if (!reader->ReadU64(&identity) || !reader->ReadU32(&field_id) ||
        !reader->ReadU8(&operation) || !ReadProperty(reader, &mutation->value)) {
        return false;
    }
    mutation->entity = PersistentIdentity{identity};
    mutation->field_id = field_id;
    mutation->operation = static_cast<MutationOp>(operation);
    return true;
}

bool WorldCheckpointCodec::WritePhase(
        const ActionPhaseRecord& phase,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    return writer != nullptr &&
           writer->PutU8(static_cast<u8>(phase.state)) &&
           writer->PutU64(phase.revision) &&
           writer->PutU64(static_cast<u64>(phase.time)) &&
           writer->PutU8(phase.effects_applied ? 1 : 0) &&
           writer->PutString(phase.reason) &&
           writer->PutU32(phase.reaction_rounds) &&
           writer->PutU32(phase.derived_event_count);
}

bool WorldCheckpointCodec::ReadPhase(
        WorldCheckpointCodec::ByteReader* reader,
        ActionPhaseRecord* phase
    ) {
    if (reader == nullptr || phase == nullptr) return false;
    u8 state = 0;
    u64 revision = 0;
    u64 encoded_time = 0;
    u8 effects = 0;
    if (!reader->ReadU8(&state) || !reader->ReadU64(&revision) ||
        !reader->ReadU64(&encoded_time) || !reader->ReadU8(&effects) ||
        effects > 1 || !reader->ReadString(&phase->reason) ||
        !reader->ReadU32(&phase->reaction_rounds) ||
        !reader->ReadU32(&phase->derived_event_count)) {
        return false;
    }
    phase->state = static_cast<ActionState>(state);
    phase->revision = revision;
    phase->time = DecodeSigned(encoded_time);
    phase->effects_applied = effects != 0;
    return true;
}

bool WorldCheckpointCodec::WriteReceipt(
        const ActionReceipt& receipt,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    return writer != nullptr &&
           writer->PutU32(static_cast<u32>(receipt.error_code)) &&
           writer->PutU64(receipt.action_id) &&
           writer->PutU64(receipt.revision) &&
           writer->PutU64(static_cast<u64>(receipt.time)) &&
           writer->PutU8(static_cast<u8>(receipt.state)) &&
           writer->PutU8(receipt.effects_applied ? 1 : 0) &&
           writer->PutString(receipt.reason) &&
           writer->PutU32(receipt.reaction_rounds) &&
           writer->PutU32(receipt.derived_event_count);
}

bool WorldCheckpointCodec::ReadReceipt(
        WorldCheckpointCodec::ByteReader* reader,
        ActionReceipt* receipt
    ) {
    if (reader == nullptr || receipt == nullptr) return false;
    u32 error_code = 0;
    u64 encoded_time = 0;
    u8 state = 0;
    u8 effects = 0;
    if (!reader->ReadU32(&error_code) || !reader->ReadU64(&receipt->action_id) ||
        !reader->ReadU64(&receipt->revision) || !reader->ReadU64(&encoded_time) ||
        !reader->ReadU8(&state) || !reader->ReadU8(&effects) || effects > 1 ||
        !reader->ReadString(&receipt->reason) ||
        !reader->ReadU32(&receipt->reaction_rounds) ||
        !reader->ReadU32(&receipt->derived_event_count)) {
        return false;
    }
    receipt->error_code = static_cast<ErrorCode>(error_code);
    receipt->time = DecodeSigned(encoded_time);
    receipt->state = static_cast<ActionState>(state);
    receipt->effects_applied = effects != 0;
    return true;
}

bool WorldCheckpointCodec::ReadBool(WorldCheckpointCodec::ByteReader* reader, bool* value) {
    u8 flag = 0;
    if (!reader->ReadU8(&flag) || flag > 1) return false;
    *value = flag != 0;
    return true;
}

bool WorldCheckpointCodec::WriteOrigin(const PublicationOrigin& value, WorldCheckpointCodec::ByteWriter* writer) {
    return WriteAddress(value.address, writer) && writer->PutU64(value.event_id) &&
        writer->PutU64(value.revision) && writer->PutU64(static_cast<u64>(value.time)) &&
        writer->PutU8(static_cast<u8>(value.kind)) && writer->PutU64(value.entity.value) &&
        writer->PutU64(value.action_id) && writer->PutU64(value.rule_id) && writer->PutU32(value.time_domain) &&
        writer->PutU64(value.definition_version) && writer->PutU64(value.time_domain_version);
}

bool WorldCheckpointCodec::ReadOrigin(WorldCheckpointCodec::ByteReader* reader, PublicationOrigin* value) {
    u8 kind = 0;
    if (!ReadAddress(reader, &value->address) || !reader->ReadU64(&value->event_id) ||
        !reader->ReadU64(&value->revision) || !reader->ReadI64(&value->time) || !reader->ReadU8(&kind) ||
        !reader->ReadU64(&value->entity.value) || !reader->ReadU64(&value->action_id) ||
        !reader->ReadU64(&value->rule_id) || !reader->ReadU32(&value->time_domain) ||
        !reader->ReadU64(&value->definition_version) || !reader->ReadU64(&value->time_domain_version)) return false;
    value->kind = static_cast<WorldEventKind>(kind);
    return true;
}

bool WorldCheckpointCodec::WriteSpec(const RelationFactSpec& value, WorldCheckpointCodec::ByteWriter* writer) {
    if (!writer->PutU64(value.type.type_id) || !writer->PutU64(value.type.version) ||
        !PutCount(value.endpoints.size(), writer)) return false;
    for (const auto& endpoint : value.endpoints)
        if (!writer->PutU64(endpoint.role_id) || !writer->PutU64(endpoint.entity.value)) return false;
    if (!PutCount(value.attributes.size(), writer)) return false;
    for (const auto& [id, property] : value.attributes)
        if (!writer->PutU32(id) || !WriteProperty(property, writer)) return false;
    return writer->PutU64(static_cast<u64>(value.begin)) && writer->PutU8(value.planned_end ? 1 : 0) &&
        (!value.planned_end || writer->PutU64(static_cast<u64>(*value.planned_end)));
}

bool WorldCheckpointCodec::ReadSpec(WorldCheckpointCodec::ByteReader* reader, RelationFactSpec* value) {
    std::size_t count = 0;
    if (!reader->ReadU64(&value->type.type_id) || !reader->ReadU64(&value->type.version) ||
        !reader->ReadCount(&count, 16)) return false;
    value->endpoints.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        RelationEndpoint endpoint;
        if (!reader->ReadU64(&endpoint.role_id) || !reader->ReadU64(&endpoint.entity.value)) return false;
        value->endpoints.push_back(endpoint);
    }
    if (!reader->ReadCount(&count, 5)) return false;
    std::optional<u64> previous;
    for (std::size_t i = 0; i < count; ++i) {
        u32 id = 0;
        PropertyValue property;
        if (!reader->ReadU32(&id) || !reader->AcceptKey(id, &previous) || !ReadProperty(reader, &property) ||
            !value->attributes.emplace(id, property).second) return false;
    }
    bool present = false;
    WorldTime end = 0;
    if (!reader->ReadI64(&value->begin) || !ReadBool(reader, &present) ||
        (present && !reader->ReadI64(&end))) return false;
    if (present) value->planned_end = end;
    return true;
}

bool WorldCheckpointCodec::WriteRelationOptions(const RelationOptions& value, WorldCheckpointCodec::ByteWriter* writer) {
    const auto& limits = value.limits;
    if (!writer->PutU32(limits.schema_version) || !WriteSource(limits.source, writer) ||
        !writer->PutU32(limits.max_type_declarations) || !writer->PutU32(limits.max_roles_per_type) ||
        !writer->PutU32(limits.max_facts) || !writer->PutU32(limits.max_endpoints_per_fact) ||
        !writer->PutU32(limits.max_attributes_per_fact) || !writer->PutU32(limits.max_effects_per_settlement) ||
        !PutCount(value.types.size(), writer)) return false;
    for (const auto& [key, type] : value.types) {
        if (!writer->PutU64(key.type_id) || !writer->PutU64(key.version) || !writer->PutString(type.meaning) ||
            !WriteSource(type.source, writer) || !writer->PutU8(type.allow_entity_across_roles ? 1 : 0) ||
            !PutCount(type.roles.size(), writer)) return false;
        for (const auto& role : type.roles)
            if (!writer->PutU64(role.role_id) || !writer->PutString(role.meaning) || !writer->PutU32(role.min_count) ||
                !writer->PutU32(role.max_count) || !writer->PutU8(role.unique ? 1 : 0)) return false;
        if (!PutCount(type.attributes.size(), writer)) return false;
        for (const auto& [id, attribute] : type.attributes)
            if (!writer->PutU32(id) || !writer->PutU8(static_cast<u8>(attribute.kind)) ||
                !writer->PutU8(attribute.required ? 1 : 0) || !writer->PutString(attribute.meaning) ||
                !writer->PutString(attribute.unit)) return false;
    }
    return true;
}

bool WorldCheckpointCodec::ReadRelationOptions(WorldCheckpointCodec::ByteReader* reader, RelationOptions* value) {
    auto& limits = value->limits;
    std::size_t count = 0;
    if (!reader->ReadU32(&limits.schema_version) || !ReadSource(reader, &limits.source) ||
        !reader->ReadU32(&limits.max_type_declarations) || !reader->ReadU32(&limits.max_roles_per_type) ||
        !reader->ReadU32(&limits.max_facts) || !reader->ReadU32(&limits.max_endpoints_per_fact) ||
        !reader->ReadU32(&limits.max_attributes_per_fact) || !reader->ReadU32(&limits.max_effects_per_settlement) ||
        !reader->ReadCount(&count, 65)) return false;
    RelationTypeKey previous{};
    for (std::size_t i = 0; i < count; ++i) {
        RelationTypeDefinition type;
        std::size_t nested_count = 0;
        if (!reader->ReadU64(&type.key.type_id) || !reader->ReadU64(&type.key.version) || type.key <= previous ||
            !reader->ReadString(&type.meaning) || !ReadSource(reader, &type.source) ||
            !ReadBool(reader, &type.allow_entity_across_roles) || !reader->ReadCount(&nested_count, 25)) return false;
        previous = type.key;
        type.roles.reserve(nested_count);
        for (std::size_t j = 0; j < nested_count; ++j) {
            RelationRoleDefinition role;
            if (!reader->ReadU64(&role.role_id) || !reader->ReadString(&role.meaning) ||
                !reader->ReadU32(&role.min_count) || !reader->ReadU32(&role.max_count) || !ReadBool(reader, &role.unique)) return false;
            type.roles.push_back(role);
        }
        if (!reader->ReadCount(&nested_count, 22)) return false;
        std::optional<u64> previous_attribute;
        for (std::size_t j = 0; j < nested_count; ++j) {
            RelationAttributeDefinition attribute;
            u8 kind = 0;
            if (!reader->ReadU32(&attribute.attribute_id) || !reader->AcceptKey(attribute.attribute_id, &previous_attribute) ||
                !reader->ReadU8(&kind) || !ReadBool(reader, &attribute.required) ||
                !reader->ReadString(&attribute.meaning) || !reader->ReadString(&attribute.unit)) return false;
            attribute.kind = static_cast<PropertyValueKind>(kind);
            if (!type.attributes.emplace(attribute.attribute_id, attribute).second) return false;
        }
        if (!value->types.emplace(type.key, type).second) return false;
    }
    return true;
}

bool WorldCheckpointCodec::WriteRelationExtension(const WorldCheckpoint& value, WorldCheckpointCodec::ByteWriter* writer) {
    if (!PutCount(value.entities.size(), writer)) return false;
    for (const auto& [id, entity] : value.entities)
        if (!writer->PutU64(id.value) || !WriteOrigin(entity.born, writer)) return false;
    if (!PutCount(value.actions.size(), writer)) return false;
    for (const auto& [id, action] : value.actions) {
        if (!writer->PutU64(id) || !WriteMetadata(action, writer) || !PutCount(action.phases.size(), writer)) return false;
        for (const auto& phase : action.phases)
            if (!writer->PutU64(phase.revision) || !WriteMetadata(phase, writer)) return false;
    }
    if (!PutCount(value.active_actions.size(), writer)) return false;
    for (const auto& [id, active] : value.active_actions)
        if (!writer->PutU64(id) || !WriteSource(active.rule_source, writer) || !WriteOrigin(active.start_origin, writer)) return false;
    if (!PutCount(value.receipts.size(), writer)) return false;
    for (const auto& [id, cached] : value.receipts)
        if (!writer->PutU64(id) || !WriteMetadata(cached.receipt, writer)) return false;
    if (!PutCount(value.events.size(), writer)) return false;
    for (const auto& event : value.events)
        if (!writer->PutU64(event.event_id) || !writer->PutU64(event.entity_identity.value) ||
            !writer->PutU32(event.relation_effect_count) || !WriteOrigin(event.origin, writer)) return false;
    const auto& relations = *value.relations.Get();
    if (!writer->PutU8(1) || !WriteRelationOptions(relations.options, writer) ||
        !writer->PutU64(relations.next_relation_id) || !PutCount(relations.facts.size(), writer)) return false;
    for (const auto& [id, fact] : relations.facts)
        if (!writer->PutU64(id.value) || !WriteSpec(fact.spec, writer) || !WriteSettlement(fact.created, writer) ||
            !writer->PutU8(fact.closed ? 1 : 0) || (fact.closed && !WriteSettlement(*fact.closed, writer))) return false;
    const auto& branch = *value.branch.Get();
    if (!writer->PutU8(1) || !writer->PutU32(branch.proof_version) || !WriteAddress(branch.root_address, writer) ||
        !PutCount(branch.forks.size(), writer)) return false;
    for (const auto& edge : branch.forks)
        if (!WriteAddress(edge.parent, writer) || !WriteAddress(edge.child, writer) ||
            !writer->PutU64(edge.revision) || !writer->PutU64(static_cast<u64>(edge.time)) ||
            !writer->PutU32(edge.time_domain) || !writer->PutU64(edge.definition_version) ||
            !writer->PutU64(edge.time_domain_version) || !writer->PutU64(edge.event_prefix) || !WriteOrigin(edge.anchor, writer)) return false;
    return true;
}

bool WorldCheckpointCodec::ReadRelationExtension(WorldCheckpointCodec::ByteReader* reader, WorldCheckpoint* value) {
    u64 key = 0;
    if (!ReadMatchedCount(reader, value->entities.size(), 93)) return false;
    for (auto& [id, entity] : value->entities)
        if (!reader->ReadU64(&key) || key != id.value || !ReadOrigin(reader, &entity.born)) return false;
    if (!ReadMatchedCount(reader, value->actions.size(), 145)) return false;
    for (auto& [id, action] : value->actions) {
        if (!reader->ReadU64(&key) || key != id || !ReadMetadata(reader, &action) ||
            !ReadMatchedCount(reader, action.phases.size(), 137)) return false;
        for (auto& phase : action.phases)
            if (!reader->ReadU64(&key) || key != phase.revision || !ReadMetadata(reader, &phase)) return false;
    }
    if (!ReadMatchedCount(reader, value->active_actions.size(), 117)) return false;
    for (auto& [id, active] : value->active_actions)
        if (!reader->ReadU64(&key) || key != id || !ReadSource(reader, &active.rule_source) ||
            !ReadOrigin(reader, &active.start_origin)) return false;
    if (!ReadMatchedCount(reader, value->receipts.size(), 137)) return false;
    for (auto& [id, cached] : value->receipts)
        if (!reader->ReadU64(&key) || key != id || !ReadMetadata(reader, &cached.receipt)) return false;
    if (!ReadMatchedCount(reader, value->events.size(), 105)) return false;
    for (auto& event : value->events)
        if (!reader->ReadU64(&key) || key != event.event_id || !reader->ReadU64(&event.entity_identity.value) ||
            !reader->ReadU32(&event.relation_effect_count) || !ReadOrigin(reader, &event.origin)) return false;
    bool present = false;
    RelationState relations;
    std::size_t count = 0;
    if (!ReadBool(reader, &present) || !present || !ReadRelationOptions(reader, &relations.options) ||
        !reader->ReadU64(&relations.next_relation_id) || !reader->ReadCount(&count, 98)) return false;
    std::optional<u64> previous_fact;
    for (std::size_t i = 0; i < count; ++i) {
        RelationIdentity id;
        RelationFact fact;
        if (!reader->ReadU64(&id.value) || !reader->AcceptKey(id.value, &previous_fact) || !ReadSpec(reader, &fact.spec) ||
            !ReadSettlement(reader, &fact.created) || !ReadBool(reader, &present)) return false;
        if (present) {
            RelationSettlement closed;
            if (!ReadSettlement(reader, &closed)) return false;
            fact.closed = closed;
        }
        if (!relations.facts.emplace(id, fact).second) return false;
    }
    BranchOriginState branch;
    if (!ReadBool(reader, &present) || !present || !reader->ReadU32(&branch.proof_version) ||
        !ReadAddress(reader, &branch.root_address) || !reader->ReadCount(&count, 161) || count > kMaxBranchAncestorForks) return false;
    branch.forks.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        BranchForkBoundary edge;
        if (!ReadAddress(reader, &edge.parent) || !ReadAddress(reader, &edge.child) || !reader->ReadU64(&edge.revision) ||
            !reader->ReadI64(&edge.time) || !reader->ReadU32(&edge.time_domain) ||
            !reader->ReadU64(&edge.definition_version) || !reader->ReadU64(&edge.time_domain_version) ||
            !reader->ReadU64(&edge.event_prefix) || !ReadOrigin(reader, &edge.anchor)) return false;
        branch.forks.push_back(edge);
    }
    RelationSection relation_section(relations);
    BranchOriginSection branch_section(branch);
    value->relations.Swap(relation_section);
    value->branch.Swap(branch_section);
    return true;
}

bool WorldCheckpointCodec::WriteCheckpointPayload(
        const WorldCheckpoint& checkpoint,
        WorldCheckpointCodec::ByteWriter* writer
    ) {
    if (writer == nullptr ||
        !writer->PutU64(checkpoint.address.world_id) ||
        !writer->PutU64(checkpoint.address.branch_id) ||
        !writer->PutU32(checkpoint.time_domain) ||
        !writer->PutU64(checkpoint.definition_version) ||
        !writer->PutU64(checkpoint.time_domain_version) ||
        !writer->PutU64(checkpoint.revision) ||
        !writer->PutU64(static_cast<u64>(checkpoint.time)) ||
        !writer->PutU64(checkpoint.next_identity) ||
        !writer->PutU64(checkpoint.next_action_id) ||
        !writer->PutU64(checkpoint.next_event_id) ||
        !PutCount(checkpoint.entities.size(), writer)) {
        return false;
    }
    for (const auto& [identity, entity] : checkpoint.entities) {
        if (!writer->PutU64(identity.value) ||
            !PutCount(entity.fields.size(), writer)) {
            return false;
        }
        for (const auto& [field_id, value] : entity.fields) {
            if (!writer->PutU32(field_id) || !WriteProperty(value, writer)) return false;
        }
    }

    if (!PutCount(checkpoint.actions.size(), writer)) return false;
    for (const auto& [action_id, action] : checkpoint.actions) {
        if (!writer->PutU64(action_id) || !WriteRequest(action.request, writer) ||
            !writer->PutU8(static_cast<u8>(action.state)) ||
            !writer->PutU64(action.revision) ||
            !writer->PutU64(static_cast<u64>(action.time)) ||
            !writer->PutU8(action.effects_applied ? 1 : 0) ||
            !writer->PutString(action.reason) ||
            !writer->PutU32(action.reaction_rounds) ||
            !writer->PutU32(action.derived_event_count) ||
            !PutCount(action.phases.size(), writer)) {
            return false;
        }
        for (const ActionPhaseRecord& phase : action.phases) {
            if (!WritePhase(phase, writer)) return false;
        }
    }

    if (!PutCount(checkpoint.active_actions.size(), writer)) return false;
    for (const auto& [action_id, active] : checkpoint.active_actions) {
        if (!writer->PutU64(action_id) || !WriteRequest(active.request, writer) ||
            !writer->PutU8(static_cast<u8>(active.state)) ||
            !writer->PutU64(active.started_revision) ||
            !writer->PutU64(static_cast<u64>(active.started_time)) ||
            !PutCount(active.reservations.size(), writer)) {
            return false;
        }
        for (const StateMutation& reservation : active.reservations) {
            if (!WriteMutation(reservation, writer)) return false;
        }
    }

    if (!PutCount(checkpoint.receipts.size(), writer)) return false;
    for (const auto& [request_id, cached] : checkpoint.receipts) {
        if (!writer->PutU64(request_id) ||
            !writer->PutU8(static_cast<u8>(cached.kind)) ||
            !WriteRequest(cached.request, writer) ||
            !WriteReceipt(cached.receipt, writer)) {
            return false;
        }
    }

    if (!PutCount(checkpoint.events.size(), writer)) return false;
    for (const WorldEvent& event : checkpoint.events) {
        if (!writer->PutU64(event.event_id) ||
            !writer->PutU8(static_cast<u8>(event.kind)) ||
            !writer->PutU64(event.address.world_id) ||
            !writer->PutU64(event.address.branch_id) ||
            !writer->PutU64(event.revision) ||
            !writer->PutU64(static_cast<u64>(event.time)) ||
            !writer->PutU64(event.action_id) ||
            !writer->PutU64(event.rule_id) ||
            !writer->PutU32(event.mutation_count) ||
            !writer->PutU32(event.reaction_rounds) ||
            !writer->PutU32(event.derived_event_count)) {
            return false;
        }
    }
    return true;
}

bool WorldCheckpointCodec::ReadCheckpointPayload(
        WorldCheckpointCodec::ByteReader* reader,
        WorldCheckpoint* checkpoint
    ) {
    if (reader == nullptr || checkpoint == nullptr ||
        !reader->ReadU64(&checkpoint->address.world_id) ||
        !reader->ReadU64(&checkpoint->address.branch_id) ||
        !reader->ReadU32(&checkpoint->time_domain) ||
        !reader->ReadU64(&checkpoint->definition_version) ||
        !reader->ReadU64(&checkpoint->time_domain_version) ||
        !reader->ReadU64(&checkpoint->revision)) {
        return false;
    }
    u64 encoded_time = 0;
    if (!reader->ReadU64(&encoded_time) ||
        !reader->ReadU64(&checkpoint->next_identity) ||
        !reader->ReadU64(&checkpoint->next_action_id) ||
        !reader->ReadU64(&checkpoint->next_event_id)) {
        return false;
    }
    checkpoint->time = DecodeSigned(encoded_time);

    std::size_t entity_count = 0;
    if (!reader->ReadCount(&entity_count, 16)) return false;
    std::optional<u64> previous_entity;
    for (std::size_t i = 0; i < entity_count; ++i) {
        u64 identity_value = 0;
        std::size_t field_count = 0;
        if (!reader->ReadU64(&identity_value) || !reader->AcceptKey(identity_value, &previous_entity) ||
            !reader->ReadCount(&field_count, 5)) return false;
        EntityState entity;
        entity.identity = PersistentIdentity{identity_value};
        std::optional<u64> previous_field;
        for (std::size_t field_index = 0; field_index < field_count; ++field_index) {
            u32 field_id = 0;
            PropertyValue value;
            if (!reader->ReadU32(&field_id) || !reader->AcceptKey(field_id, &previous_field) || !ReadProperty(reader, &value) ||
                !entity.fields.emplace(field_id, std::move(value)).second) {
                return false;
            }
        }
        if (!checkpoint->entities.emplace(entity.identity, std::move(entity)).second) return false;
    }

    std::size_t action_count = 0;
    if (!reader->ReadCount(&action_count, 124)) return false;
    std::optional<u64> previous_action;
    for (std::size_t i = 0; i < action_count; ++i) {
        u64 action_id = 0;
        ActionRecord action;
        u8 state = 0;
        u64 encoded_action_time = 0;
        u8 effects = 0;
        std::size_t phase_count = 0;
        if (!reader->ReadU64(&action_id) || !reader->AcceptKey(action_id, &previous_action) || !ReadRequest(reader, &action.request) ||
            !reader->ReadU8(&state) || !reader->ReadU64(&action.revision) ||
            !reader->ReadU64(&encoded_action_time) || !reader->ReadU8(&effects) ||
            effects > 1 || !reader->ReadString(&action.reason) ||
            !reader->ReadU32(&action.reaction_rounds) ||
            !reader->ReadU32(&action.derived_event_count) ||
            !reader->ReadCount(&phase_count, 34)) {
            return false;
        }
        action.action_id = action_id;
        action.state = static_cast<ActionState>(state);
        action.time = DecodeSigned(encoded_action_time);
        action.effects_applied = effects != 0;
        // 已知完整阶段数量，预留后复制，既不搬移旧拥有型阶段，也不依赖 noexcept 移动。
        action.phases.reserve(phase_count);
        for (std::size_t phase_index = 0; phase_index < phase_count; ++phase_index) {
            ActionPhaseRecord phase;
            if (!ReadPhase(reader, &phase)) return false;
            action.phases.push_back(phase);
        }
        if (!checkpoint->actions.emplace(action_id, action).second) return false;
    }

    std::size_t active_count = 0;
    if (!reader->ReadCount(&active_count, 107)) return false;
    std::optional<u64> previous_active;
    for (std::size_t i = 0; i < active_count; ++i) {
        u64 action_id = 0;
        ActiveLongAction active;
        u8 state = 0;
        u64 encoded_started_time = 0;
        std::size_t reservation_count = 0;
        if (!reader->ReadU64(&action_id) || !reader->AcceptKey(action_id, &previous_active) || !ReadRequest(reader, &active.request) ||
            !reader->ReadU8(&state) || !reader->ReadU64(&active.started_revision) ||
            !reader->ReadU64(&encoded_started_time) ||
            !reader->ReadCount(&reservation_count, 14)) {
            return false;
        }
        active.action_id = action_id;
        active.state = static_cast<ActionState>(state);
        active.started_time = DecodeSigned(encoded_started_time);
        for (std::size_t reservation_index = 0; reservation_index < reservation_count; ++reservation_index) {
            StateMutation reservation;
            if (!ReadMutation(reader, &reservation)) return false;
            active.reservations.push_back(std::move(reservation));
        }
        if (!checkpoint->active_actions.emplace(action_id, active).second) return false;
    }

    std::size_t receipt_count = 0;
    if (!reader->ReadCount(&receipt_count, 129)) return false;
    std::optional<u64> previous_receipt;
    for (std::size_t i = 0; i < receipt_count; ++i) {
        u64 request_id = 0;
        CachedRequestReceipt cached;
        u8 kind = 0;
        if (!reader->ReadU64(&request_id) || !reader->AcceptKey(request_id, &previous_receipt) || !reader->ReadU8(&kind) ||
            !ReadRequest(reader, &cached.request) ||
            !ReadReceipt(reader, &cached.receipt)) {
            return false;
        }
        cached.kind = static_cast<RequestKind>(kind);
        if (!checkpoint->receipts.emplace(request_id, cached).second) return false;
    }

    std::size_t event_count = 0;
    if (!reader->ReadCount(&event_count, 69)) return false;
    checkpoint->events.reserve(event_count);
    for (std::size_t i = 0; i < event_count; ++i) {
        WorldEvent event;
        u8 kind = 0;
        u64 world_id = 0;
        u64 branch_id = 0;
        u64 encoded_event_time = 0;
        if (!reader->ReadU64(&event.event_id) || !reader->ReadU8(&kind) ||
            !reader->ReadU64(&world_id) || !reader->ReadU64(&branch_id) ||
            !reader->ReadU64(&event.revision) || !reader->ReadU64(&encoded_event_time) ||
            !reader->ReadU64(&event.action_id) || !reader->ReadU64(&event.rule_id) ||
            !reader->ReadU32(&event.mutation_count) ||
            !reader->ReadU32(&event.reaction_rounds) ||
            !reader->ReadU32(&event.derived_event_count)) {
            return false;
        }
        event.kind = static_cast<WorldEventKind>(kind);
        event.address = WorldAddress{.world_id = world_id, .branch_id = branch_id};
        event.time = DecodeSigned(encoded_event_time);
        checkpoint->events.push_back(std::move(event));
    }
    return true;
}

CheckpointPersistReceipt WorldPersistenceStore::Save(
        const WorldRuntime& runtime,
        const WorldPersistenceStore::WriteCallback& writer,
        std::vector<u8>* encoded_output) {
    CheckpointPersistReceipt receipt;
    const WorldCheckpoint checkpoint = runtime.ExportCheckpoint();
    std::vector<u8> encoded(0);
    const ErrorCode encode_code = WorldCheckpointCodec::Encode(
        checkpoint,
        &encoded,
        nullptr
    );
    receipt.revision = checkpoint.revision;
    if (encode_code != ErrorCode::SUCCESS) {
        receipt.error_code = encode_code;
        return receipt;
    }
    receipt.encoded = true;
    receipt.bytes = encoded.size();
    if (encoded_output != nullptr) {
        // 独立复制成功才交付，容器赋值的分配失败不能清空旧编码输出。
        std::vector<u8> prepared(encoded);
        encoded_output->swap(prepared);
    }
    if (!writer) {
        receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        return receipt;
    }
    try {
        const ErrorCode write_code = writer(
            std::span<const u8>(encoded.data(), encoded.size())
        );
        if (write_code != ErrorCode::SUCCESS) {
            receipt.error_code = write_code;
            return receipt;
        }
    } catch (...) {
        receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        return receipt;
    }
    receipt.persisted = true;
    receipt.error_code = ErrorCode::SUCCESS;
    return receipt;
}

CheckpointPersistReceipt WorldPersistenceStore::SaveToStream(
        const WorldRuntime& runtime,
        std::ostream& stream,
        std::vector<u8>* encoded_output) {
    return Save(
        runtime,
        [&stream](std::span<const u8> bytes) {
            if (!bytes.empty()) {
                stream.write(
                    reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size())
                );
            }
            return stream.good()
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        },
        encoded_output
    );
}

CheckpointPersistReceipt WorldPersistenceStore::SaveToFile(
        const WorldRuntime& runtime,
        const std::string& path,
        std::vector<u8>* encoded_output,
        const WorldPersistenceStore::ReplaceCallback& replace_callback,
        const WorldPersistenceStore::FlushCallback& flush_callback,
        const WorldPersistenceStore::DirectorySyncCallback& dir_sync_callback,
        const WorldPersistenceStore::LockAcquireCallback& lock_acquire_callback,
        const WorldPersistenceStore::LockReleaseCallback& lock_release_callback) {
    CheckpointPersistReceipt receipt;
    if (path.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        return receipt;
    }
    LockScope scope;
    scope.acquire = &lock_acquire_callback;
    scope.release = &lock_release_callback;
    scope.lock_path = path + ".lock";
    if (!scope.Acquire(&receipt)) return receipt;

    const auto result = worldloom::core::WriteFileAtomically(path,
        [&](std::ostream& stream) {
            const auto stream_receipt = SaveToStream(runtime, stream, encoded_output);
            // 只复制编码和流写入信息，不能覆盖外层已取得的锁标记。
            receipt.revision = stream_receipt.revision;
            receipt.bytes = stream_receipt.bytes;
            receipt.encoded = stream_receipt.encoded;
            receipt.persisted = stream_receipt.persisted;
            return stream_receipt.error_code == ErrorCode::SUCCESS && stream_receipt.persisted;
        }, ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
        replace_callback, flush_callback, dir_sync_callback);
    receipt.error_code = result.error_code;
    receipt.synced_file = result.synced_file;
    receipt.synced_dir = result.synced_dir;
    // 沿用既有 persisted 语义：流写入得到确认，但写入/替换失败撤销确认；
    // 文件同步与目标替换分别由同步字段、replaced 和错误码确认。
    if (result.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED) {
        receipt.persisted = false;
    }
    scope.Release(&receipt);
    return receipt;
}

ErrorCode WorldPersistenceStore::Restore(
        WorldRuntime& runtime,
        std::span<const u8> encoded,
        std::string* error_message) {
    WorldCheckpoint checkpoint;
    const ErrorCode decode_code = WorldCheckpointCodec::Decode(
        encoded,
        &checkpoint,
        error_message
    );
    if (decode_code != ErrorCode::SUCCESS) return decode_code;
    return runtime.RestoreCheckpoint(checkpoint, error_message);
}

ErrorCode WorldPersistenceStore::CreateFromBytes(
        std::span<const u8> encoded,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        WorldCheckpoint checkpoint;
        const auto decoded = WorldCheckpointCodec::Decode(encoded, &checkpoint, error_message);
        if (decoded != ErrorCode::SUCCESS) return decoded;
        return WorldRuntime::CreateFromCheckpoint(checkpoint, installation, output, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "检查点新实例恢复准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldPersistenceStore::RestoreFromStream(
        WorldRuntime& runtime,
        std::istream& stream,
        std::string* error_message) {
    try {
        std::vector<u8> encoded(0);
        const auto code = ReadEncoded(stream, &encoded, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        return Restore(runtime, encoded, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "检查点读取失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldPersistenceStore::RestoreFromFile(
        WorldRuntime& runtime,
        const std::string& path,
        std::string* error_message) {
    try {
        std::ifstream stream(worldloom::core::PlatformPath(path), std::ios::binary);
        if (!stream.is_open()) {
            if (error_message != nullptr) *error_message = "检查点文件无法打开";
            return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        }
        return RestoreFromStream(runtime, stream, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "检查点文件读取失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldPersistenceStore::CreateFromStream(
        std::istream& stream,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        std::vector<u8> encoded(0);
        const auto code = ReadEncoded(stream, &encoded, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        return CreateFromBytes(encoded, installation, output, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "检查点新实例读取准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldPersistenceStore::CreateFromFile(
        const std::string& path,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message) {
    if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    try {
        std::ifstream stream(worldloom::core::PlatformPath(path), std::ios::binary);
        if (!stream.is_open()) {
            if (error_message != nullptr) *error_message = "检查点文件无法打开";
            return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        }
        return CreateFromStream(stream, installation, output, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "检查点新实例文件读取准备失败";
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
}

ErrorCode WorldPersistenceStore::ReadEncoded(
        std::istream& stream, std::vector<u8>* output, std::string* error_message,
        u64 max_document_bytes) {
    if (!stream.good()) return WorldCheckpointCodec::Fail(
        ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "检查点读取流失败", error_message);
    std::array<u8, kWorldCheckpointHeaderBytes> header{};
    const auto header_count = static_cast<std::size_t>(std::min<u64>(header.size(), max_document_bytes));
    stream.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header_count));
    if (header_count != header.size() || !stream.good() ||
        stream.gcount() != static_cast<std::streamsize>(header.size())) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点头部不完整", error_message);
    }
    u32 version = 0;
    u64 remaining = 0;
    u64 checksum = 0;
    const auto header_code = WorldCheckpointCodec::ReadHeader(header,
        &version, &remaining, &checksum, error_message);
    if (header_code != ErrorCode::SUCCESS) return header_code;
    if (remaining > max_document_bytes - kWorldCheckpointHeaderBytes)
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点超过读取字节额度", error_message);

    std::vector<u8> encoded(header.begin(), header.end());
    std::array<u8, 4096> chunk{};
    constexpr std::size_t max_document = static_cast<std::size_t>(kWorldCheckpointMaxPayloadBytes) +
        kWorldCheckpointHeaderBytes;
    while (remaining != 0) {
        const auto count = static_cast<std::size_t>(std::min<u64>(remaining, chunk.size()));
        stream.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(count));
        if (!stream.good() || stream.gcount() != static_cast<std::streamsize>(count)) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "检查点载荷读取不完整", error_message);
        }
        // 只随真实读入字节增长，几何扩容也不超过文档额度。
        const auto required = encoded.size() + count;
        if (required > encoded.capacity()) {
            encoded.reserve(std::min(max_document, std::max(required, encoded.capacity() * 2)));
        }
        encoded.insert(encoded.end(), chunk.begin(), chunk.begin() + count);
        remaining -= count;
    }

    // 单字节探测区分完整 EOF 与多余尾部；开启 EOF 异常仍接受正常结束。
    try {
        (void)stream.get();
    } catch (...) {
        if (!stream.eof() || stream.bad() || stream.gcount() != 0) throw;
    }
    if (!stream.eof() || stream.bad() || stream.gcount() != 0) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "检查点包含尾部数据或读取流失败", error_message);
    }
    output->swap(encoded);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldEventJournal::Append(
        Revision revision, std::span<const u8> checkpoint_payload, std::vector<u8>* journal,
        std::string* error_message, const WorldJournalReadOptions& options) {
    if (journal == nullptr) return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
        "事件日志输出为空", error_message);
    try {
        WorldCheckpoint checkpoint;
        const auto decoded = DecodePayload(checkpoint_payload, revision, &checkpoint);
        if (decoded == ErrorCode::ERR_WORLD_ALLOCATION_FAILED)
            return Fail(decoded, "事件日志检查点解码分配失败", error_message);
        if (decoded != ErrorCode::SUCCESS)
            return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志载荷或声明修订无效", error_message);
        ReaderState prefix;
        if (!journal->empty() && !ReadSpan(*journal, options, &prefix))
            return Fail(prefix.result.error_code, prefix.result.reason.c_str(), error_message);
        if (!CanAppend(prefix, checkpoint, checkpoint_payload, options))
            return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
                "事件日志前缀、续帧历史或追加额度无效", error_message);
        auto frame = MakeFrame(checkpoint, checkpoint_payload);
        // u8插入具有分配失败保护；帧不借用目标容器的存储。
        journal->insert(journal->end(), frame.begin(), frame.end());
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "事件日志追加分配失败", error_message);
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志追加准备失败", error_message);
    }
}

CheckpointPersistReceipt WorldEventJournal::Save(
        const WorldRuntime& runtime, std::vector<u8>* journal, const WorldJournalReadOptions& options) {
    CheckpointPersistReceipt receipt;
    const auto checkpoint = runtime.ExportCheckpoint();
    std::vector<u8> encoded(0);
    receipt.revision = checkpoint.revision;
    receipt.error_code = WorldCheckpointCodec::Encode(checkpoint, &encoded);
    if (receipt.error_code != ErrorCode::SUCCESS) return receipt;
    receipt.encoded = true; receipt.bytes = encoded.size();
    receipt.error_code = Append(checkpoint.revision, encoded, journal, nullptr, options);
    receipt.persisted = receipt.error_code == ErrorCode::SUCCESS;
    return receipt;
}

CheckpointPersistReceipt WorldEventJournal::SaveToStream(
        const WorldRuntime& runtime, std::ostream& stream, const WorldJournalReadOptions& options) {
    std::vector<u8> frame(0);
    auto receipt = Save(runtime, &frame, options);
    receipt.persisted = false;
    if (receipt.error_code != ErrorCode::SUCCESS) return receipt;
    stream.write(reinterpret_cast<const char*>(frame.data()), static_cast<std::streamsize>(frame.size()));
    if (!stream.good()) { receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED; return receipt; }
    receipt.persisted = true;
    return receipt;
}

CheckpointPersistReceipt WorldEventJournal::SaveToFile(
        const WorldRuntime& runtime, const std::string& path,
        const PersistenceFlushCallback& flush_callback,
        const PersistenceDirectorySyncCallback& dir_sync_callback,
        const WorldEventJournal::LockAcquireCallback& lock_acquire_callback,
        const WorldEventJournal::LockReleaseCallback& lock_release_callback,
        const WorldJournalReadOptions& options) {
    CheckpointPersistReceipt receipt;
    std::optional<std::filesystem::path> native;
    try {
        if (path.empty()) throw std::invalid_argument("事件日志路径为空");
        const auto prepared = worldloom::core::PlatformPath(path);
        // 路径复制可传播分配失败，避免调试库 noexcept 移动中的代理分配终止。
        native.emplace(static_cast<const std::filesystem::path&>(prepared));
    } catch (...) { receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED; return receipt; }
    LockScope scope;
    scope.acquire = &lock_acquire_callback; scope.release = &lock_release_callback;
    scope.lock_path = path + ".lock";
    if (!scope.Acquire(&receipt)) return receipt;
    try {
        const auto checkpoint = runtime.ExportCheckpoint();
        std::vector<u8> encoded(0);
        receipt.revision = checkpoint.revision;
        receipt.error_code = WorldCheckpointCodec::Encode(checkpoint, &encoded);
        if (receipt.error_code == ErrorCode::SUCCESS)
            receipt.error_code = WorldRuntime::CheckCheckpoint(checkpoint);
        if (receipt.error_code == ErrorCode::SUCCESS) {
            receipt.encoded = true; receipt.bytes = encoded.size();
            ReaderState prefix;
            std::error_code status_error;
            const auto status = std::filesystem::status(*native, status_error);
            const bool absent = status.type() == std::filesystem::file_type::not_found &&
                (!status_error || status_error == std::errc::no_such_file_or_directory);
            bool valid = absent;
            if (!absent && !status_error && std::filesystem::is_regular_file(status)) {
                std::ifstream input(*native, std::ios::binary);
                valid = input.is_open() && ReadStream(input, options, &prefix, true);
                input.close();
            }
            if (!valid || !CanAppend(prefix, checkpoint, encoded, options)) {
                receipt.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            } else {
                const auto frame = MakeFrame(checkpoint, encoded);
                std::ofstream stream(*native, std::ios::binary | std::ios::app);
                if (!stream.is_open()) receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
                else {
                    stream.write(reinterpret_cast<const char*>(frame.data()), static_cast<std::streamsize>(frame.size()));
                    stream.flush();
                    receipt.persisted = stream.good();
                    stream.close();
                    if (stream.fail()) receipt.persisted = false;
                    if (!receipt.persisted) receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
                    else if (!worldloom::core::FlushPersistenceFile(path, flush_callback))
                        receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
                    else {
                        receipt.synced_file = true;
                        receipt.synced_dir = worldloom::core::SyncPersistenceDirectory(path, dir_sync_callback);
                        receipt.error_code = receipt.synced_dir ? ErrorCode::SUCCESS :
                            ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
                    }
                }
            }
        }
    } catch (...) {
        receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
    }
    scope.Release(&receipt);
    return receipt;
}

WorldJournalReadResult WorldEventJournal::ReadLatest(
        std::span<const u8> journal, const WorldJournalReadOptions& options) {
    try {
        ReaderState state;
        (void)ReadSpan(journal, options, &state);
        return WorldJournalReadResult(static_cast<const WorldJournalReadResult&>(state.result));
    } catch (const std::bad_alloc&) {
        return Failure(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "事件日志读取分配失败");
    } catch (...) { return Failure(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志读取准备失败"); }
}

WorldJournalReadResult WorldEventJournal::ReadLatestFromStream(
        std::istream& stream, const WorldJournalReadOptions& options) {
    try {
        ReaderState state;
        (void)ReadStream(stream, options, &state, false);
        return WorldJournalReadResult(static_cast<const WorldJournalReadResult&>(state.result));
    } catch (const std::bad_alloc&) {
        return Failure(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "事件日志流读取分配失败");
    } catch (...) { return Failure(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志读取失败"); }
}

ErrorCode WorldEventJournal::ReplayLatest(
        WorldRuntime& runtime, std::span<const u8> journal, bool* truncated_tail,
        std::string* error_message, const WorldJournalReadOptions& options) {
    if (truncated_tail != nullptr) *truncated_tail = false;
    const auto read = ReadLatest(journal, options);
    return RestoreRead(runtime, read, truncated_tail, error_message);
}

ErrorCode WorldEventJournal::ReplayLatestFromStream(
        WorldRuntime& runtime, std::istream& stream, bool* truncated_tail,
        std::string* error_message, const WorldJournalReadOptions& options) {
    if (truncated_tail != nullptr) *truncated_tail = false;
    const auto read = ReadLatestFromStream(stream, options);
    return RestoreRead(runtime, read, truncated_tail, error_message);
}

ErrorCode WorldEventJournal::ReplayLatestFromFile(
        WorldRuntime& runtime, const std::string& path, bool* truncated_tail,
        std::string* error_message, const WorldJournalReadOptions& options) {
    if (truncated_tail != nullptr) *truncated_tail = false;
    try {
        if (path.empty()) return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志路径为空", error_message);
        std::ifstream stream(worldloom::core::PlatformPath(path), std::ios::binary);
        if (!stream.is_open()) return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志文件无法打开", error_message);
        return ReplayLatestFromStream(runtime, stream, truncated_tail, error_message, options);
    } catch (const std::bad_alloc&) {
        return Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "事件日志文件读取分配失败", error_message);
    } catch (...) { return Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志文件读取失败", error_message); }
}

bool WorldEventJournal::Finish(WorldEventJournal::ReaderState* state, bool truncated, bool allow_empty) {
    if (!state->found) {
        if (allow_empty && state->bytes == 0) return true;
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED, "事件日志没有完整记录");
    }
    state->result.truncated_tail = truncated;
    if (truncated) state->result.reason = "事件日志末尾未完成，已使用最后完整记录";
    state->result.error_code = ErrorCode::SUCCESS;
    return true;
}

bool WorldEventJournal::ParseHeader(std::span<const u8> input, WorldEventJournal::Header* header, WorldEventJournal::ReaderState* state) {
    u32 magic = 0;
    if (!ReadU32(input, 0, &magic) || !ReadU32(input, 4, &header->schema) ||
        !ReadU64(input, 8, &header->revision) || !ReadU64(input, 16, &header->bytes) ||
        !ReadU64(input, 24, &header->checksum) || magic != kWorldCheckpointJournalMagic ||
        (header->schema != kWorldCheckpointSchemaVersion && header->schema != kRelationsWorldCheckpointSchemaVersion))
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志完整头的格式无效");
    if (header->bytes == 0 || header->bytes > kWorldCheckpointJournalMaxDocumentBytes ||
        header->bytes > std::numeric_limits<std::size_t>::max())
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志完整头的载荷额度无效");
    return true;
}

ErrorCode WorldEventJournal::DecodePayload(std::span<const u8> payload, Revision revision, WorldCheckpoint* checkpoint) {
    if (payload.empty() || payload.size() > kWorldCheckpointJournalMaxDocumentBytes)
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    const auto decoded = WorldCheckpointCodec::Decode(payload, checkpoint);
    if (decoded == ErrorCode::ERR_WORLD_ALLOCATION_FAILED) return decoded;
    if (decoded != ErrorCode::SUCCESS || checkpoint->revision != revision)
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    const auto checked = WorldRuntime::CheckCheckpoint(*checkpoint);
    return checked == ErrorCode::SUCCESS || checked == ErrorCode::ERR_WORLD_ALLOCATION_FAILED ?
        checked : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
}

bool WorldEventJournal::Continuous(const WorldCheckpoint& before, const WorldCheckpoint& after,
        std::span<const u8> before_bytes, std::span<const u8> after_bytes) {
    if (WorldRuntime::CheckCheckpointHistory(before, after) != ErrorCode::SUCCESS) return false;
    if (before.profile == WorldRuntimeProfile::RELATIONS &&
        (before.definition_version != after.definition_version || before.time_domain_version != after.time_domain_version ||
         before.relations.Get()->options != after.relations.Get()->options)) return false;
    return before.revision != after.revision ||
        std::equal(before_bytes.begin(), before_bytes.end(), after_bytes.begin(), after_bytes.end());
}

bool WorldEventJournal::Accept(std::span<const u8> payload, const WorldEventJournal::Header& header, WorldEventJournal::ReaderState* state) {
    WorldCheckpoint checkpoint;
    if (Checksum(payload) != header.checksum)
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志完整载荷无效");
    const auto decoded = DecodePayload(payload, header.revision, &checkpoint);
    if (decoded == ErrorCode::ERR_WORLD_ALLOCATION_FAILED)
        return Reject(state, decoded, "事件日志检查点解码分配失败");
    if (decoded != ErrorCode::SUCCESS || checkpoint.schema_version != header.schema)
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志完整载荷无效");
    if (state->found && !Continuous(state->previous, checkpoint, state->result.payload, payload))
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志续帧改变语境或已知历史");
    state->result.payload.assign(payload.begin(), payload.end());
    state->result.revision = header.revision;
    state->previous.Swap(checkpoint); state->found = true;
    return true;
}

bool WorldEventJournal::ReadSpan(std::span<const u8> journal, const WorldJournalReadOptions& options, WorldEventJournal::ReaderState* state) {
    if (!OptionsValid(options, state)) return false;
    if (journal.size() > options.max_total_bytes)
        return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志超过总字节额度");
    std::size_t offset = 0;
    state->bytes = journal.size();
    while (offset < journal.size()) {
        if (state->frames == options.max_frames)
            return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志超过帧尝试额度");
        ++state->frames;
        const auto remaining = journal.size() - offset;
        if (remaining < kWorldCheckpointJournalHeaderBytes) {
            CaptureInput(state, journal.subspan(offset));
            return Finish(state, true);
        }
        const auto raw_header = journal.subspan(offset, kWorldCheckpointJournalHeaderBytes);
        CaptureInput(state, raw_header);
        Header header;
        if (!ParseHeader(raw_header, &header, state)) return false;
        offset += kWorldCheckpointJournalHeaderBytes;
        if (header.bytes > journal.size() - offset) {
            CaptureInput(state, journal.subspan(offset));
            return Finish(state, true);
        }
        const auto payload = journal.subspan(offset, static_cast<std::size_t>(header.bytes));
        CaptureInput(state, payload);
        if (!Accept(payload, header, state)) return false;
        CaptureComplete(state, raw_header, payload);
        offset += payload.size();
    }
    return Finish(state, false);
}

std::size_t WorldEventJournal::ReadChunk(std::istream& stream, u8* output, std::size_t count) {
    try { stream.read(reinterpret_cast<char*>(output), static_cast<std::streamsize>(count)); }
    catch (...) { if (!stream.eof() || stream.bad()) throw; }
    if (stream.bad() || (stream.fail() && !stream.eof())) throw std::ios_base::failure("事件日志读取中断");
    const auto actual = stream.gcount();
    if (actual < 0 || static_cast<u64>(actual) > count) throw std::ios_base::failure("事件日志读取数量无效");
    return static_cast<std::size_t>(actual);
}

bool WorldEventJournal::ProbeLimit(std::istream& stream, WorldEventJournal::ReaderState* state, const char* reason) {
    u8 byte = 0;
    if (ReadChunk(stream, &byte, 1) != 0) return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, reason);
    return true;
}

bool WorldEventJournal::ReadStream(std::istream& stream, const WorldJournalReadOptions& options,
        WorldEventJournal::ReaderState* state, bool allow_empty) {
    if (!OptionsValid(options, state)) return false;
    if (!stream.good()) return Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志输入流状态无效");
    std::array<u8, kWorldCheckpointJournalHeaderBytes> header_bytes{};
    std::array<u8, 4096> chunk{};
    for (;;) {
        if (state->bytes == options.max_total_bytes || state->frames == options.max_frames) {
            if (!ProbeLimit(stream, state, "事件日志超过总字节或帧尝试额度")) return false;
            return Finish(state, false, allow_empty);
        }
        const auto header_count = static_cast<std::size_t>(std::min<u64>(header_bytes.size(), options.max_total_bytes - state->bytes));
        const auto actual = ReadChunk(stream, header_bytes.data(), header_count);
        state->bytes += actual;
        CaptureInput(state, std::span<const u8>(header_bytes).first(actual));
        if (actual == 0) return Finish(state, false, allow_empty);
        ++state->frames;
        if (actual < header_bytes.size()) {
            if (actual == header_count && state->bytes == options.max_total_bytes &&
                !ProbeLimit(stream, state, "事件日志超过总字节额度")) return false;
            return Finish(state, true);
        }
        Header header;
        if (!ParseHeader(header_bytes, &header, state)) return false;
        std::vector<u8> payload(0);
        u64 remaining = header.bytes;
        while (remaining != 0) {
            if (state->bytes == options.max_total_bytes) {
                if (!ProbeLimit(stream, state, "事件日志超过总字节额度")) return false;
                return Finish(state, true);
            }
            const auto count = static_cast<std::size_t>(std::min<u64>(
                std::min<u64>(remaining, chunk.size()), options.max_total_bytes - state->bytes));
            const auto read = ReadChunk(stream, chunk.data(), count);
            state->bytes += read;
            CaptureInput(state, std::span<const u8>(chunk).first(read));
            const auto required = payload.size() + read;
            if (required > payload.capacity()) payload.reserve(std::min<std::size_t>(
                static_cast<std::size_t>(header.bytes), std::max(required, payload.capacity() * 2)));
            payload.insert(payload.end(), chunk.begin(), chunk.begin() + read);
            remaining -= read;
            if (read < count) return Finish(state, true);
        }
        if (!Accept(payload, header, state)) return false;
        CaptureComplete(state, header_bytes, payload);
    }
}

bool WorldEventJournal::CanAppend(const WorldEventJournal::ReaderState& prefix, const WorldCheckpoint& checkpoint,
        std::span<const u8> encoded, const WorldJournalReadOptions& options) {
    if (options.max_frames == 0 || options.max_total_bytes == 0 || prefix.result.truncated_tail ||
        prefix.frames >= options.max_frames || prefix.bytes > options.max_total_bytes ||
        encoded.size() > options.max_total_bytes - prefix.bytes ||
        kWorldCheckpointJournalHeaderBytes > options.max_total_bytes - prefix.bytes - encoded.size()) return false;
    return !prefix.found || Continuous(prefix.previous, checkpoint, prefix.result.payload, encoded);
}

std::vector<u8> WorldEventJournal::MakeFrame(const WorldCheckpoint& checkpoint, std::span<const u8> payload) {
    std::vector<u8> frame(kWorldCheckpointJournalHeaderBytes + payload.size());
    PutU32(frame.data(), kWorldCheckpointJournalMagic); PutU32(frame.data() + 4, checkpoint.schema_version);
    PutU64(frame.data() + 8, checkpoint.revision); PutU64(frame.data() + 16, payload.size());
    PutU64(frame.data() + 24, Checksum(payload));
    std::copy(payload.begin(), payload.end(), frame.begin() + kWorldCheckpointJournalHeaderBytes);
    return std::vector<u8>(static_cast<const std::vector<u8>&>(frame));
}

ErrorCode WorldEventJournal::RestoreRead(WorldRuntime& runtime, const WorldJournalReadResult& read,
        bool* truncated_tail, std::string* error_message) {
    if (read.error_code != ErrorCode::SUCCESS) return Fail(read.error_code, read.reason.c_str(), error_message);
    const auto restored = WorldPersistenceStore::Restore(runtime, read.payload, error_message);
    if (restored == ErrorCode::SUCCESS && truncated_tail != nullptr)
        *truncated_tail = read.truncated_tail;
    return restored;
}

bool WorldEventJournal::ReadU32(std::span<const u8> input, std::size_t offset, u32* value) noexcept {
    if (offset > input.size() || input.size() - offset < 4) return false;
    *value = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) *value |= static_cast<u32>(input[offset++]) << shift;
    return true;
}

bool WorldEventJournal::ReadU64(std::span<const u8> input, std::size_t offset, u64* value) noexcept {
    if (offset > input.size() || input.size() - offset < 8) return false;
    *value = 0;
    for (unsigned shift = 0; shift < 64; shift += 8) *value |= static_cast<u64>(input[offset++]) << shift;
    return true;
}

u64 WorldEventJournal::Checksum(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (auto byte : bytes) { result ^= byte; result *= 1099511628211ull; }
    return result;
}

void CheckpointRecordCodec::UpdateChecksum(u64* hash, std::span<const u8> bytes) noexcept {
    u64 value = *hash;
    for (const u8 byte : bytes) {
        value ^= byte;
        value *= 1099511628211ull;
    }
    *hash = value;
}

void CheckpointRecordCodec::WriteU32At(std::vector<u8>& bytes, std::size_t offset, u32 value) noexcept {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes[offset++] = static_cast<u8>(value >> shift);
    }
}

void CheckpointRecordCodec::WriteU64At(std::vector<u8>& bytes, std::size_t offset, u64 value) noexcept {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        bytes[offset++] = static_cast<u8>(value >> shift);
    }
}

bool CheckpointRecordCodec::WriteEntityRecord(
        bool relations, PersistentIdentity id, const EntityState& entity, CheckpointRecordCodec::ByteWriter* writer
    ) {
    if (!id.IsValid() || !writer->PutU64(id.value) ||
        !WorldCheckpointCodec::PutCount(entity.fields.size(), writer)) {
        return false;
    }
    for (const auto& [field_id, value] : entity.fields) {
        if (!writer->PutU32(field_id) || !WorldCheckpointCodec::WriteProperty(value, writer)) {
            return false;
        }
    }
    return !relations || WorldCheckpointCodec::WriteOrigin(entity.born, writer);
}

bool CheckpointRecordCodec::ReadEntityRecord(
        bool relations, CheckpointRecordCodec::ByteReader* reader, PersistentIdentity* out_id, EntityState* out_entity
    ) {
    u64 raw_id = 0;
    std::size_t field_count = 0;
    if (!reader->ReadU64(&raw_id) || raw_id == 0 ||
        !reader->ReadCount(&field_count, 5)) {
        return false;
    }
    *out_id = PersistentIdentity{raw_id};
    EntityState state;
    state.identity = *out_id;
    for (std::size_t i = 0; i < field_count; ++i) {
        u32 field_id = 0;
        PropertyValue val;
        if (!reader->ReadU32(&field_id) || !WorldCheckpointCodec::ReadProperty(reader, &val) ||
            !state.fields.emplace(field_id, std::move(val)).second) {
            return false;
        }
    }
    if (relations && !WorldCheckpointCodec::ReadOrigin(reader, &state.born)) return false;
    *out_entity = std::move(state);
    return true;
}

bool CheckpointRecordCodec::WriteActionRecord(
        bool relations, ActionId id, const ActionRecord& action, CheckpointRecordCodec::ByteWriter* writer
    ) {
    if (id == 0 || !writer->PutU64(id) ||
        !WorldCheckpointCodec::WriteRequest(action.request, writer) ||
        !writer->PutU8(static_cast<u8>(action.state)) ||
        !writer->PutU64(action.revision) ||
        !writer->PutU64(static_cast<u64>(action.time)) ||
        !writer->PutU8(action.effects_applied ? 1 : 0) ||
        !writer->PutString(action.reason) ||
        !writer->PutU32(action.reaction_rounds) ||
        !writer->PutU32(action.derived_event_count) ||
        !WorldCheckpointCodec::PutCount(action.phases.size(), writer)) {
        return false;
    }
    for (const auto& phase : action.phases) {
        if (!WorldCheckpointCodec::WritePhase(phase, writer)) return false;
        if (relations && !WorldCheckpointCodec::WriteMetadata(phase, writer)) return false;
    }
    return !relations || WorldCheckpointCodec::WriteMetadata(action, writer);
}

bool CheckpointRecordCodec::ReadActionRecord(
        bool relations, CheckpointRecordCodec::ByteReader* reader, ActionId* out_id, ActionRecord* out_action
    ) {
    u64 id = 0;
    u8 raw_state = 0;
    u8 effects = 0;
    std::size_t phase_count = 0;
    ActionRecord action;
    if (!reader->ReadU64(&id) || id == 0 ||
        !WorldCheckpointCodec::ReadRequest(reader, &action.request) ||
        !reader->ReadU8(&raw_state) ||
        !reader->ReadU64(&action.revision) ||
        !reader->ReadI64(&action.time) ||
        !reader->ReadU8(&effects) || effects > 1 ||
        !reader->ReadString(&action.reason) ||
        !reader->ReadU32(&action.reaction_rounds) ||
        !reader->ReadU32(&action.derived_event_count) ||
        !reader->ReadCount(&phase_count, 30)) {
        return false;
    }
    action.action_id = id;
    action.state = static_cast<ActionState>(raw_state);
    action.effects_applied = (effects != 0);
    action.phases.reserve(phase_count);
    for (std::size_t i = 0; i < phase_count; ++i) {
        ActionPhaseRecord phase;
        if (!WorldCheckpointCodec::ReadPhase(reader, &phase)) return false;
        if (relations && !WorldCheckpointCodec::ReadMetadata(reader, &phase)) return false;
        action.phases.push_back(std::move(phase));
    }
    if (relations && !WorldCheckpointCodec::ReadMetadata(reader, &action)) return false;
    *out_id = id;
    *out_action = std::move(action);
    return true;
}

bool CheckpointRecordCodec::WriteActiveActionRecord(
        bool relations, ActionId id, const ActiveLongAction& active, CheckpointRecordCodec::ByteWriter* writer
    ) {
    if (id == 0 || !writer->PutU64(id) ||
        !WorldCheckpointCodec::WriteRequest(active.request, writer) ||
        !writer->PutU8(static_cast<u8>(active.state)) ||
        !writer->PutU64(active.started_revision) ||
        !writer->PutU64(static_cast<u64>(active.started_time)) ||
        !WorldCheckpointCodec::PutCount(active.reservations.size(), writer)) {
        return false;
    }
    for (const auto& mut : active.reservations) {
        if (!WorldCheckpointCodec::WriteMutation(mut, writer)) return false;
    }
    return !relations ||
           (WorldCheckpointCodec::WriteSource(active.rule_source, writer) &&
            WorldCheckpointCodec::WriteOrigin(active.start_origin, writer));
}

bool CheckpointRecordCodec::ReadActiveActionRecord(
        bool relations, CheckpointRecordCodec::ByteReader* reader, ActionId* out_id, ActiveLongAction* out_active
    ) {
    u64 id = 0;
    u8 raw_state = 0;
    std::size_t res_count = 0;
    ActiveLongAction active;
    if (!reader->ReadU64(&id) || id == 0 ||
        !WorldCheckpointCodec::ReadRequest(reader, &active.request) ||
        !reader->ReadU8(&raw_state) ||
        !reader->ReadU64(&active.started_revision) ||
        !reader->ReadI64(&active.started_time) ||
        !reader->ReadCount(&res_count, 14)) {
        return false;
    }
    active.action_id = id;
    active.state = static_cast<ActionState>(raw_state);
    active.reservations.reserve(res_count);
    for (std::size_t i = 0; i < res_count; ++i) {
        StateMutation mut;
        if (!WorldCheckpointCodec::ReadMutation(reader, &mut)) return false;
        active.reservations.push_back(std::move(mut));
    }
    if (relations &&
        (!WorldCheckpointCodec::ReadSource(reader, &active.rule_source) ||
         !WorldCheckpointCodec::ReadOrigin(reader, &active.start_origin))) {
        return false;
    }
    *out_id = id;
    *out_active = std::move(active);
    return true;
}

bool CheckpointRecordCodec::WriteReceiptRecord(
        bool relations, u64 request_id, const CachedRequestReceipt& cached, CheckpointRecordCodec::ByteWriter* writer
    ) {
    if (!writer->PutU64(request_id) ||
        !writer->PutU8(static_cast<u8>(cached.kind)) ||
        !WorldCheckpointCodec::WriteRequest(cached.request, writer) ||
        !WorldCheckpointCodec::WriteReceipt(cached.receipt, writer)) {
        return false;
    }
    return !relations || WorldCheckpointCodec::WriteMetadata(cached.receipt, writer);
}

bool CheckpointRecordCodec::ReadReceiptRecord(
        bool relations, CheckpointRecordCodec::ByteReader* reader, u64* out_request_id, CachedRequestReceipt* out_cached
    ) {
    u64 request_id = 0;
    u8 kind = 0;
    CachedRequestReceipt cached;
    if (!reader->ReadU64(&request_id) || !reader->ReadU8(&kind) ||
        !WorldCheckpointCodec::ReadRequest(reader, &cached.request) ||
        !WorldCheckpointCodec::ReadReceipt(reader, &cached.receipt)) {
        return false;
    }
    if (relations && !WorldCheckpointCodec::ReadMetadata(reader, &cached.receipt)) return false;
    cached.kind = static_cast<RequestKind>(kind);
    *out_request_id = request_id;
    *out_cached = std::move(cached);
    return true;
}

bool CheckpointRecordCodec::WriteEventRecord(
        bool relations, const WorldEvent& event, CheckpointRecordCodec::ByteWriter* writer
    ) {
    if (!writer->PutU64(event.event_id) ||
        !writer->PutU8(static_cast<u8>(event.kind)) ||
        !WorldCheckpointCodec::WriteAddress(event.address, writer) ||
        !writer->PutU64(event.revision) ||
        !writer->PutU64(static_cast<u64>(event.time)) ||
        !writer->PutU64(event.action_id) ||
        !writer->PutU64(event.rule_id) ||
        !writer->PutU32(event.mutation_count) ||
        !writer->PutU32(event.reaction_rounds) ||
        !writer->PutU32(event.derived_event_count)) {
        return false;
    }
    return !relations ||
           (writer->PutU64(event.entity_identity.value) &&
            writer->PutU32(event.relation_effect_count) &&
            WorldCheckpointCodec::WriteOrigin(event.origin, writer));
}

bool CheckpointRecordCodec::ReadEventRecord(
        bool relations, CheckpointRecordCodec::ByteReader* reader, WorldEvent* out_event
    ) {
    u8 raw_kind = 0;
    WorldEvent event;
    if (!reader->ReadU64(&event.event_id) ||
        !reader->ReadU8(&raw_kind) ||
        !WorldCheckpointCodec::ReadAddress(reader, &event.address) ||
        !reader->ReadU64(&event.revision) ||
        !reader->ReadI64(&event.time) ||
        !reader->ReadU64(&event.action_id) ||
        !reader->ReadU64(&event.rule_id) ||
        !reader->ReadU32(&event.mutation_count) ||
        !reader->ReadU32(&event.reaction_rounds) ||
        !reader->ReadU32(&event.derived_event_count)) {
        return false;
    }
    event.kind = static_cast<WorldEventKind>(raw_kind);
    if (relations) {
        if (!reader->ReadU64(&event.entity_identity.value) ||
            !reader->ReadU32(&event.relation_effect_count) ||
            !WorldCheckpointCodec::ReadOrigin(reader, &event.origin)) {
            return false;
        }
    }
    *out_event = std::move(event);
    return true;
}

bool CheckpointRecordCodec::WriteRelationFactRecord(
        RelationIdentity id, const RelationFact& fact, CheckpointRecordCodec::ByteWriter* writer
    ) {
    return id.IsValid() && writer->PutU64(id.value) &&
           WorldCheckpointCodec::WriteSpec(fact.spec, writer) &&
           WorldCheckpointCodec::WriteSettlement(fact.created, writer) &&
           writer->PutU8(fact.closed ? 1 : 0) &&
           (!fact.closed || WorldCheckpointCodec::WriteSettlement(*fact.closed, writer));
}

bool CheckpointRecordCodec::ReadRelationFactRecord(
        CheckpointRecordCodec::ByteReader* reader, RelationIdentity* out_id, RelationFact* out_fact
    ) {
    u64 raw_id = 0;
    u8 has_closed = 0;
    RelationFact fact;
    if (!reader->ReadU64(&raw_id) || raw_id == 0 ||
        !WorldCheckpointCodec::ReadSpec(reader, &fact.spec) ||
        !WorldCheckpointCodec::ReadSettlement(reader, &fact.created) ||
        !reader->ReadU8(&has_closed) || has_closed > 1) {
        return false;
    }
    if (has_closed != 0) {
        RelationSettlement closed;
        if (!WorldCheckpointCodec::ReadSettlement(reader, &closed)) return false;
        fact.closed = closed;
    }
    *out_id = RelationIdentity{raw_id};
    *out_fact = std::move(fact);
    return true;
}

bool CheckpointRecordCodec::WriteBranchOrigin(const BranchOriginState& state, CheckpointRecordCodec::ByteWriter* writer) {
    if (!writer->PutU32(state.proof_version) ||
        !WorldCheckpointCodec::WriteAddress(state.root_address, writer) ||
        !WorldCheckpointCodec::PutCount(state.forks.size(), writer)) {
        return false;
    }
    for (const auto& fork : state.forks) {
        if (!WorldCheckpointCodec::WriteAddress(fork.parent, writer) ||
            !WorldCheckpointCodec::WriteAddress(fork.child, writer) ||
            !writer->PutU64(fork.revision) ||
            !writer->PutU64(static_cast<u64>(fork.time)) ||
            !writer->PutU32(fork.time_domain) ||
            !writer->PutU64(fork.definition_version) ||
            !writer->PutU64(fork.time_domain_version) ||
            !writer->PutU64(fork.event_prefix) ||
            !WorldCheckpointCodec::WriteOrigin(fork.anchor, writer)) {
            return false;
        }
    }
    return true;
}

bool CheckpointRecordCodec::ReadBranchOrigin(CheckpointRecordCodec::ByteReader* reader, BranchOriginState* out_state) {
    BranchOriginState state;
    std::size_t fork_count = 0;
    if (!reader->ReadU32(&state.proof_version) ||
        !WorldCheckpointCodec::ReadAddress(reader, &state.root_address) ||
        !reader->ReadCount(&fork_count, 80)) {
        return false;
    }
    state.forks.reserve(fork_count);
    for (std::size_t i = 0; i < fork_count; ++i) {
        BranchForkBoundary fork;
        if (!WorldCheckpointCodec::ReadAddress(reader, &fork.parent) ||
            !WorldCheckpointCodec::ReadAddress(reader, &fork.child) ||
            !reader->ReadU64(&fork.revision) ||
            !reader->ReadI64(&fork.time) ||
            !reader->ReadU32(&fork.time_domain) ||
            !reader->ReadU64(&fork.definition_version) ||
            !reader->ReadU64(&fork.time_domain_version) ||
            !reader->ReadU64(&fork.event_prefix) ||
            !WorldCheckpointCodec::ReadOrigin(reader, &fork.anchor)) {
            return false;
        }
        state.forks.push_back(std::move(fork));
    }
    *out_state = std::move(state);
    return true;
}

bool CheckpointRecordCodec::WriteCheckpointMeta(const WorldCheckpoint& cp, CheckpointRecordCodec::ByteWriter* writer) {
    return WorldCheckpointCodec::WriteAddress(cp.address, writer) &&
           writer->PutU32(cp.time_domain) &&
           writer->PutU64(cp.definition_version) &&
           writer->PutU64(cp.time_domain_version) &&
           writer->PutU64(cp.revision) &&
           writer->PutU64(static_cast<u64>(cp.time)) &&
           writer->PutU64(cp.next_identity) &&
           writer->PutU64(cp.next_action_id) &&
           writer->PutU64(cp.next_event_id) &&
           writer->PutU8(static_cast<u8>(cp.profile));
}

bool CheckpointRecordCodec::ReadCheckpointMeta(CheckpointRecordCodec::ByteReader* reader, WorldCheckpoint* cp) {
    u8 raw_profile = 0;
    if (!WorldCheckpointCodec::ReadAddress(reader, &cp->address) ||
        !reader->ReadU32(&cp->time_domain) ||
        !reader->ReadU64(&cp->definition_version) ||
        !reader->ReadU64(&cp->time_domain_version) ||
        !reader->ReadU64(&cp->revision) ||
        !reader->ReadI64(&cp->time) ||
        !reader->ReadU64(&cp->next_identity) ||
        !reader->ReadU64(&cp->next_action_id) ||
        !reader->ReadU64(&cp->next_event_id) ||
        !reader->ReadU8(&raw_profile)) {
        return false;
    }
    cp->profile = static_cast<WorldRuntimeProfile>(raw_profile);
    return true;
}

ErrorCode WorldCheckpointStreamCodec::WriteToStream(
        const WorldCheckpoint& checkpoint,
        std::ostream& output,
        const WorldStreamCodecOptions& options,
        WorldStreamWriteStats* out_stats,
        std::string* error_message) {
    if (!output.good()) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
            "流式检查点输出流无效", error_message);
    }
    if (options.target_chunk_bytes < 256 || options.max_frame_bytes < options.target_chunk_bytes ||
        options.max_frame_bytes > kWorldStreamMaxFrameBytes) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "流式检查点分块选项无效", error_message);
    }
    const bool relations = checkpoint.schema_version == kRelationsWorldCheckpointSchemaVersion;
    if (checkpoint.schema_version != kWorldCheckpointSchemaVersion && !relations) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
            "流式检查点版本不受支持", error_message);
    }
    const ErrorCode valid = WorldRuntime::CheckCheckpoint(checkpoint, error_message);
    if (valid != ErrorCode::SUCCESS) return valid;

    try {
        std::array<u8, kWorldStreamHeaderBytes> header{};
        auto put32 = [&](std::size_t off, u32 v) {
            for (unsigned s = 0; s < 32; s += 8) header[off++] = static_cast<u8>(v >> s);
        };
        auto put64 = [&](std::size_t off, u64 v) {
            for (unsigned s = 0; s < 64; s += 8) header[off++] = static_cast<u8>(v >> s);
        };
        put32(0, kWorldStreamCheckpointMagic);
        put32(4, checkpoint.schema_version);
        header[8] = static_cast<u8>(checkpoint.profile);
        put32(12, static_cast<u32>(options.max_frame_bytes));
        put64(16, checkpoint.revision);
        put64(24, static_cast<u64>(checkpoint.time));
        put64(32, WorldCheckpointCodec::Checksum(std::span<const u8>(header.data(), 32)));

        output.write(reinterpret_cast<const char*>(header.data()),
                     static_cast<std::streamsize>(header.size()));
        if (!output.good()) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                "写入流式检查点头部失败", error_message);
        }

        WorldStreamWriteStats stats;
        stats.total_bytes = header.size();
        u64 cumulative_checksum = 14695981039346656037ull;
        CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, std::span<const u8>(header.data(), header.size()));

        std::vector<u8> chunk_buffer;
        chunk_buffer.reserve(std::min<std::size_t>(options.target_chunk_bytes + 4096, options.max_frame_bytes));
        CheckpointRecordCodec::ByteWriter writer(options.max_frame_bytes);
        writer.bytes.reserve(std::min<std::size_t>(options.target_chunk_bytes + 4096, options.max_frame_bytes));

        auto emit_chunk = [&](SectionTag tag, std::span<const u8> payload, bool count_as_data) -> bool {
            if (payload.size() > options.max_frame_bytes ||
                stats.chunks_written >= options.max_chunks) {
                return false;
            }
            const u64 frame_bytes = kWorldStreamChunkHeaderBytes + payload.size();
            if (frame_bytes > options.max_total_bytes - stats.total_bytes) return false;
            std::array<u8, kWorldStreamChunkHeaderBytes> ch{};
            ch[0] = static_cast<u8>(tag);
            const u32 len = static_cast<u32>(payload.size());
            const u64 crc = WorldCheckpointCodec::Checksum(payload);
            for (unsigned s = 0, o = 4; s < 32; s += 8, ++o) ch[o] = static_cast<u8>(len >> s);
            for (unsigned s = 0, o = 8; s < 64; s += 8, ++o) ch[o] = static_cast<u8>(crc >> s);

            output.write(reinterpret_cast<const char*>(ch.data()),
                         static_cast<std::streamsize>(ch.size()));
            if (!payload.empty()) {
                output.write(reinterpret_cast<const char*>(payload.data()),
                             static_cast<std::streamsize>(payload.size()));
            }
            if (!output.good()) return false;

            if (count_as_data) {
                CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, ch);
                CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, payload);
                ++stats.chunks_written;
                stats.data_bytes += payload.size();
                stats.peak_chunk_bytes = std::max(stats.peak_chunk_bytes, payload.size());
            }
            stats.total_bytes += frame_bytes;
            return true;
        };

        // 1. META
        writer.bytes.clear();
        if (!CheckpointRecordCodec::WriteCheckpointMeta(checkpoint, &writer) ||
            !emit_chunk(SectionTag::META, writer.bytes, true)) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                "写入流式检查点元数据块失败", error_message);
        }

        // 2-6. Batched item sections reusing one bounded writer buffer
        auto stream_batch = [&](SectionTag tag, auto&& iterate) -> bool {
            writer.bytes.clear();
            if (!writer.PutU32(0)) return false;
            u32 count = 0;
            auto flush_batch = [&]() -> bool {
                if (count == 0) return true;
                CheckpointRecordCodec::WriteU32At(writer.bytes, 0, count);
                if (!emit_chunk(tag, writer.bytes, true)) return false;
                writer.bytes.clear();
                count = 0;
                return writer.PutU32(0);
            };
            const bool ok = iterate([&](auto&& write_one) -> bool {
                if (count > 0 && writer.bytes.size() >= options.target_chunk_bytes) {
                    if (!flush_batch()) return false;
                }
                const std::size_t rollback_size = writer.bytes.size();
                if (!write_one(writer)) {
                    writer.bytes.resize(rollback_size);
                    if (count == 0) return false;
                    if (!flush_batch()) return false;
                    if (!write_one(writer)) return false;
                }
                ++count;
                return true;
            });
            return ok && flush_batch();
        };

        const bool scalar_ok =
            stream_batch(SectionTag::ENTITIES, [&](auto&& emit) {
                for (const auto& [id, ent] : checkpoint.entities) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteEntityRecord(relations, id, ent, &w); })) return false;
                }
                return true;
            }) &&
            stream_batch(SectionTag::ACTIONS, [&](auto&& emit) {
                for (const auto& [id, act] : checkpoint.actions) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteActionRecord(relations, id, act, &w); })) return false;
                }
                return true;
            }) &&
            stream_batch(SectionTag::ACTIVE_ACTIONS, [&](auto&& emit) {
                for (const auto& [id, act] : checkpoint.active_actions) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteActiveActionRecord(relations, id, act, &w); })) return false;
                }
                return true;
            }) &&
            stream_batch(SectionTag::RECEIPTS, [&](auto&& emit) {
                for (const auto& [id, rec] : checkpoint.receipts) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteReceiptRecord(relations, id, rec, &w); })) return false;
                }
                return true;
            }) &&
            stream_batch(SectionTag::EVENTS, [&](auto&& emit) {
                for (const auto& ev : checkpoint.events) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteEventRecord(relations, ev, &w); })) return false;
                }
                return true;
            });

        if (!scalar_ok) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                "写入流式检查点分块数据失败", error_message);
        }

        if (relations) {
            const auto& rel = *checkpoint.relations.Get();
            writer.bytes.clear();
            if (!WorldCheckpointCodec::WriteRelationOptions(rel.options, &writer) ||
                !writer.PutU64(rel.next_relation_id) ||
                !emit_chunk(SectionTag::RELATIONS_META, writer.bytes, true)) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                    "写入流式检查点关系配置块失败", error_message);
            }
            const bool facts_ok = stream_batch(SectionTag::RELATION_FACTS, [&](auto&& emit) {
                for (const auto& [fid, fact] : rel.facts) {
                    if (!emit([&](auto& w) { return CheckpointRecordCodec::WriteRelationFactRecord(fid, fact, &w); })) return false;
                }
                return true;
            });
            if (!facts_ok) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                    "写入流式检查点关系事实块失败", error_message);
            }
            writer.bytes.clear();
            if (!CheckpointRecordCodec::WriteBranchOrigin(*checkpoint.branch.Get(), &writer) ||
                !emit_chunk(SectionTag::BRANCH_ORIGIN, writer.bytes, true)) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                    "写入流式检查点分支起源块失败", error_message);
            }
        }

        writer.bytes.clear();
        if (!writer.PutU64(stats.chunks_written) ||
            !writer.PutU64(stats.data_bytes) ||
            !writer.PutU64(cumulative_checksum) ||
            !emit_chunk(SectionTag::END, writer.bytes, false)) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                "写入流式检查点结束校验块失败", error_message);
        }
        output.flush();
        if (!output.good()) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
                "刷新流式检查点输出流失败", error_message);
        }
        if (out_stats != nullptr) *out_stats = stats;
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "流式检查点编码分配内存不足", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
            "流式检查点输出发生异常", error_message);
    }
}

ErrorCode WorldCheckpointStreamCodec::ReadFromStream(
        std::istream& input,
        WorldCheckpoint* out_checkpoint,
        const WorldStreamCodecOptions& options,
        std::string* error_message) {
    if (out_checkpoint == nullptr) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "流式检查点读取输出指针为空", error_message);
    }
    if (!input.good()) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "流式检查点输入流无效", error_message);
    }
    if (options.max_frame_bytes == 0 || options.max_frame_bytes > kWorldStreamMaxFrameBytes) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "流式检查点最大分块额度无效", error_message);
    }

    StreamExceptionGuard ex_guard(input);
    try {
        std::array<u8, kWorldStreamHeaderBytes> header{};
        input.read(reinterpret_cast<char*>(header.data()),
                   static_cast<std::streamsize>(header.size()));
        if (input.gcount() != static_cast<std::streamsize>(header.size()) || input.fail() || input.bad()) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "流式检查点头部不完整", error_message);
        }
        CheckpointRecordCodec::ByteReader hreader(header, true);
        u32 magic = 0, version = 0, frame_limit = 0;
        u8 profile_u8 = 0, r1 = 0, r2 = 0, r3 = 0;
        u64 header_rev = 0, header_time = 0, header_crc = 0;
        if (!hreader.ReadU32(&magic) || !hreader.ReadU32(&version) ||
            !hreader.ReadU8(&profile_u8) || !hreader.ReadU8(&r1) || !hreader.ReadU8(&r2) || !hreader.ReadU8(&r3) ||
            !hreader.ReadU32(&frame_limit) || !hreader.ReadU64(&header_rev) ||
            !hreader.ReadU64(&header_time) || !hreader.ReadU64(&header_crc)) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "解析流式检查点头部失败", error_message);
        }
        if (magic != kWorldStreamCheckpointMagic) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "流式检查点魔数不匹配", error_message);
        }
        if (version != kWorldCheckpointSchemaVersion && version != kRelationsWorldCheckpointSchemaVersion) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
                "流式检查点版本不受支持", error_message);
        }
        const bool relations = (version == kRelationsWorldCheckpointSchemaVersion);
        const WorldRuntimeProfile expected_profile = relations ? WorldRuntimeProfile::RELATIONS : WorldRuntimeProfile::SCALAR;
        if (profile_u8 != static_cast<u8>(expected_profile) ||
            r1 != 0 || r2 != 0 || r3 != 0 ||
            frame_limit == 0 || frame_limit > options.max_frame_bytes ||
            header_crc != WorldCheckpointCodec::Checksum(std::span<const u8>(header.data(), 32))) {
            return WorldCheckpointCodec::Fail(
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                "流式检查点头部配置或校验和无效", error_message);
        }

        WorldCheckpoint decoded;
        decoded.schema_version = version;
        RelationState rel_state;
        BranchOriginState branch_state;
        bool saw_meta = false;
        bool saw_rel_meta = false;
        bool saw_branch = false;
        bool saw_end = false;

        u64 total_bytes = header.size();
        u64 data_chunks = 0;
        u64 data_bytes = 0;
        u64 cumulative_checksum = 14695981039346656037ull;
        CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, header);

        std::vector<u8> chunk_buf;
        std::array<u8, kWorldStreamChunkHeaderBytes> ch{};
        while (!saw_end) {
            if (data_chunks > options.max_chunks ||
                kWorldStreamChunkHeaderBytes > options.max_total_bytes - total_bytes) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "流式检查点分块数或总字节数超限", error_message);
            }
            input.read(reinterpret_cast<char*>(ch.data()),
                       static_cast<std::streamsize>(ch.size()));
            if (input.gcount() != static_cast<std::streamsize>(ch.size()) || input.fail() || input.bad()) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "流式检查点分块头部截断", error_message);
            }
            total_bytes += ch.size();

            CheckpointRecordCodec::ByteReader creader(ch, true);
            u8 tag_u8 = 0, flags = 0, cr1 = 0, cr2 = 0;
            u32 chunk_len = 0;
            u64 chunk_crc = 0;
            if (!creader.ReadU8(&tag_u8) || !creader.ReadU8(&flags) ||
                !creader.ReadU8(&cr1) || !creader.ReadU8(&cr2) ||
                !creader.ReadU32(&chunk_len) || !creader.ReadU64(&chunk_crc) ||
                flags != 0 || cr1 != 0 || cr2 != 0 ||
                chunk_len == 0 || chunk_len > frame_limit ||
                chunk_len > options.max_total_bytes - total_bytes) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "流式检查点分块头部无效或长度超额", error_message);
            }

            chunk_buf.resize(chunk_len);
            input.read(reinterpret_cast<char*>(chunk_buf.data()),
                       static_cast<std::streamsize>(chunk_len));
            if (input.gcount() != static_cast<std::streamsize>(chunk_len) || input.fail() || input.bad()) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "流式检查点分块载荷截断", error_message);
            }
            total_bytes += chunk_len;
            if (WorldCheckpointCodec::Checksum(chunk_buf) != chunk_crc) {
                return WorldCheckpointCodec::Fail(
                    ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                    "流式检查点分块校验和不匹配", error_message);
            }

            CheckpointRecordCodec::ByteReader payload_reader(chunk_buf, true);
            const SectionTag tag = static_cast<SectionTag>(tag_u8);
            if (tag == SectionTag::END) {
                u64 end_chunks = 0, end_data_bytes = 0, end_crc = 0;
                if (!saw_meta || chunk_len != 24 ||
                    !payload_reader.ReadU64(&end_chunks) ||
                    !payload_reader.ReadU64(&end_data_bytes) ||
                    !payload_reader.ReadU64(&end_crc) ||
                    !payload_reader.Done() ||
                    end_chunks != data_chunks ||
                    end_data_bytes != data_bytes ||
                    end_crc != cumulative_checksum) {
                    return WorldCheckpointCodec::Fail(
                        ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                        "流式检查点结束汇总校验失败", error_message);
                }
                saw_end = true;
                break;
            }

            CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, ch);
            CheckpointRecordCodec::UpdateChecksum(&cumulative_checksum, chunk_buf);
            ++data_chunks;
            data_bytes += chunk_len;

            switch (tag) {
                case SectionTag::META: {
                    if (saw_meta ||
                        !CheckpointRecordCodec::ReadCheckpointMeta(&payload_reader, &decoded) ||
                        !payload_reader.Done() ||
                        decoded.revision != header_rev ||
                        static_cast<u64>(decoded.time) != header_time ||
                        decoded.profile != expected_profile) {
                        return WorldCheckpointCodec::Fail(
                            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
                            "流式检查点元数据块无效", error_message);
                    }
                    saw_meta = true;
                    break;
                }
                case SectionTag::ENTITIES: {
                    if (!saw_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缺少元数据头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) {
                        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "实体批次数量无效", error_message);
                    }
                    for (u32 i = 0; i < count; ++i) {
                        PersistentIdentity id;
                        EntityState ent;
                        if (!CheckpointRecordCodec::ReadEntityRecord(relations, &payload_reader, &id, &ent) ||
                            !decoded.entities.emplace(id, std::move(ent)).second) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点实体记录损坏", error_message);
                        }
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "实体批次尾随无效字节", error_message);
                    break;
                }
                case SectionTag::ACTIONS: {
                    if (!saw_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缺少元数据头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "行动批次数量无效", error_message);
                    for (u32 i = 0; i < count; ++i) {
                        ActionId aid = 0;
                        ActionRecord act;
                        if (!CheckpointRecordCodec::ReadActionRecord(relations, &payload_reader, &aid, &act) ||
                            !decoded.actions.emplace(aid, std::move(act)).second) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点行动记录损坏", error_message);
                        }
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "行动批次尾随无效字节", error_message);
                    break;
                }
                case SectionTag::ACTIVE_ACTIONS: {
                    if (!saw_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缺少元数据头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "活动长行动批次数量无效", error_message);
                    for (u32 i = 0; i < count; ++i) {
                        ActionId aid = 0;
                        ActiveLongAction act;
                        if (!CheckpointRecordCodec::ReadActiveActionRecord(relations, &payload_reader, &aid, &act) ||
                            !decoded.active_actions.emplace(aid, std::move(act)).second) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点活动行动损坏", error_message);
                        }
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "活动行动尾随无效字节", error_message);
                    break;
                }
                case SectionTag::RECEIPTS: {
                    if (!saw_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缺少元数据头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "回执批次数量无效", error_message);
                    for (u32 i = 0; i < count; ++i) {
                        u64 rid = 0;
                        CachedRequestReceipt cached;
                        if (!CheckpointRecordCodec::ReadReceiptRecord(relations, &payload_reader, &rid, &cached) ||
                            !decoded.receipts.emplace(rid, std::move(cached)).second) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点缓存回执损坏", error_message);
                        }
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缓存回执尾随无效字节", error_message);
                    break;
                }
                case SectionTag::EVENTS: {
                    if (!saw_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "缺少元数据头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "事件批次数量无效", error_message);
                    for (u32 i = 0; i < count; ++i) {
                        WorldEvent ev;
                        if (!CheckpointRecordCodec::ReadEventRecord(relations, &payload_reader, &ev)) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点事件记录损坏", error_message);
                        }
                        decoded.events.push_back(std::move(ev));
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "事件批次尾随无效字节", error_message);
                    break;
                }
                case SectionTag::RELATIONS_META: {
                    if (!relations || !saw_meta || saw_rel_meta ||
                        !WorldCheckpointCodec::ReadRelationOptions(&payload_reader, &rel_state.options) ||
                        !payload_reader.ReadU64(&rel_state.next_relation_id) ||
                        !payload_reader.Done()) {
                        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点关系配置块损坏", error_message);
                    }
                    saw_rel_meta = true;
                    break;
                }
                case SectionTag::RELATION_FACTS: {
                    if (!relations || !saw_rel_meta) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系事实批次缺少配置头", error_message);
                    u32 count = 0;
                    if (!payload_reader.ReadU32(&count) || count == 0) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系事实批次数量无效", error_message);
                    for (u32 i = 0; i < count; ++i) {
                        RelationIdentity fid;
                        RelationFact fact;
                        if (!CheckpointRecordCodec::ReadRelationFactRecord(&payload_reader, &fid, &fact) ||
                            !rel_state.facts.emplace(fid, std::move(fact)).second) {
                            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点关系事实损坏", error_message);
                        }
                    }
                    if (!payload_reader.Done()) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系事实尾随无效字节", error_message);
                    break;
                }
                case SectionTag::BRANCH_ORIGIN: {
                    if (!relations || !saw_meta || saw_branch ||
                        !CheckpointRecordCodec::ReadBranchOrigin(&payload_reader, &branch_state) ||
                        !payload_reader.Done()) {
                        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点分支起源块损坏", error_message);
                    }
                    saw_branch = true;
                    break;
                }
                default:
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点未知分块类型", error_message);
            }
        }

        if (!saw_meta || !saw_end) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "流式检查点不完整", error_message);
        }
        if (relations) {
            if (!saw_rel_meta || !saw_branch) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系流式检查点缺少必要段落", error_message);
            }
            decoded.relations = RelationSection(rel_state);
            decoded.branch = BranchOriginSection(branch_state);
        }
        const ErrorCode valid = WorldRuntime::CheckCheckpoint(decoded, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;

        out_checkpoint->Swap(decoded);
        ex_guard.Restore();
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "读取流式检查点分配内存失败", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "读取流式检查点失败", error_message);
    }
}

CheckpointPersistReceipt WorldCheckpointStreamCodec::SaveRuntimeToFile(
        const WorldRuntime& runtime,
        const std::string& path,
        const WorldStreamCodecOptions& options,
        WorldStreamWriteStats* out_stats,
        const PersistenceFlushCallback& flush_callback,
        const PersistenceDirectorySyncCallback& dir_sync_callback) {
    CheckpointPersistReceipt receipt;
    if (!CheckpointRecordCodec::IsValidPath(path)) {
        receipt.error_code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        return receipt;
    }
    const WorldCheckpoint checkpoint = runtime.ExportCheckpoint();
    receipt.revision = checkpoint.revision;
    const std::string lock_path = path + ".lock";
    worldloom::core::PersistenceLockScope<CheckpointPersistReceipt> lock_scope;
    lock_scope.lock_path = lock_path;
    if (!lock_scope.Acquire(&receipt)) return receipt;

    WorldStreamWriteStats stats;
    ErrorCode encode_error = ErrorCode::SUCCESS;
    const auto atomic = worldloom::core::WriteFileAtomically(
        path,
        [&](std::ostream& stream) {
            encode_error = WriteToStream(checkpoint, stream, options, &stats);
            return encode_error == ErrorCode::SUCCESS;
        },
        ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
        {},
        flush_callback,
        dir_sync_callback);
    receipt.encoded = (encode_error == ErrorCode::SUCCESS);
    receipt.bytes = stats.total_bytes;
    receipt.synced_file = atomic.synced_file;
    receipt.synced_dir = atomic.synced_dir;
    receipt.persisted = (atomic.error_code == ErrorCode::SUCCESS);
    receipt.error_code = (encode_error != ErrorCode::SUCCESS) ? encode_error : atomic.error_code;
    if (receipt.persisted && out_stats != nullptr) *out_stats = stats;
    lock_scope.Release(&receipt);
    return receipt;
}

ErrorCode WorldCheckpointStreamCodec::RestoreRuntimeFromFile(
        WorldRuntime& runtime,
        const std::string& path,
        const WorldStreamCodecOptions& options,
        std::string* error_message) {
    if (!CheckpointRecordCodec::IsValidPath(path)) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "流式检查点文件路径无效", error_message);
    }
    std::ifstream input(worldloom::core::PlatformPath(path), std::ios::binary);
    if (!input.is_open()) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "无法打开流式检查点文件", error_message);
    }
    WorldCheckpoint checkpoint;
    const ErrorCode code = ReadFromStream(input, &checkpoint, options, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    return runtime.RestoreCheckpoint(checkpoint, error_message);
}

ErrorCode WorldDeltaJournal::ComputeDelta(
        const WorldCheckpoint& before,
        const WorldCheckpoint& after,
        WorldStateDelta* out_delta,
        std::string* error_message) {
    if (out_delta == nullptr) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "增量计算输出指针为空", error_message);
    }
    if (before.address != after.address ||
        before.profile != after.profile ||
        before.schema_version != after.schema_version) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "增量检查点地址或配置不匹配", error_message);
    }
    try {
        WorldStateDelta delta;
        delta.schema_version = after.schema_version;
        delta.profile = after.profile;
        delta.address = after.address;
        delta.time_domain = after.time_domain;
        delta.definition_version = after.definition_version;
        delta.time_domain_version = after.time_domain_version;
        delta.base_revision = before.revision;
        delta.target_revision = after.revision;
        delta.time = after.time;
        delta.next_identity = after.next_identity;
        delta.next_action_id = after.next_action_id;
        delta.next_event_id = after.next_event_id;

        auto diff_map = [](const auto& prev_map, const auto& next_map,
                           auto& erased_out, auto&& on_upsert) {
            auto it1 = prev_map.begin();
            auto it2 = next_map.begin();
            while (it1 != prev_map.end() && it2 != next_map.end()) {
                if (it1->first < it2->first) {
                    erased_out.push_back(it1->first);
                    ++it1;
                } else if (it2->first < it1->first) {
                    on_upsert(it2->first, it2->second);
                    ++it2;
                } else {
                    if (!(it1->second == it2->second)) {
                        on_upsert(it2->first, it2->second);
                    }
                    ++it1;
                    ++it2;
                }
            }
            while (it1 != prev_map.end()) {
                erased_out.push_back(it1->first);
                ++it1;
            }
            while (it2 != next_map.end()) {
                on_upsert(it2->first, it2->second);
                ++it2;
            }
        };

        diff_map(before.entities, after.entities, delta.erased_entities,
                 [&](PersistentIdentity, const EntityState& e) { delta.upserted_entities.push_back(e); });
        diff_map(before.actions, after.actions, delta.erased_actions,
                 [&](ActionId, const ActionRecord& a) { delta.upserted_actions.push_back(a); });
        diff_map(before.active_actions, after.active_actions, delta.erased_active_actions,
                 [&](ActionId, const ActiveLongAction& a) { delta.upserted_active_actions.push_back(a); });
        diff_map(before.receipts, after.receipts, delta.erased_receipts,
                 [&](u64 rid, const CachedRequestReceipt& r) { delta.upserted_receipts.emplace_back(rid, r); });

        bool is_prefix = before.events.size() <= after.events.size();
        if (is_prefix) {
            for (std::size_t i = 0; i < before.events.size(); ++i) {
                if (!(before.events[i] == after.events[i])) {
                    is_prefix = false;
                    break;
                }
            }
        }
        if (is_prefix) {
            delta.replace_events = false;
            for (std::size_t i = before.events.size(); i < after.events.size(); ++i) {
                delta.events.push_back(after.events[i]);
            }
        } else {
            delta.replace_events = true;
            delta.events = after.events;
        }

        if (after.profile == WorldRuntimeProfile::RELATIONS) {
            if (before.relations.IsPresent() != after.relations.IsPresent()) {
                delta.has_relations_update = true;
                if (after.relations.IsPresent()) {
                    const auto& rel = *after.relations.Get();
                    delta.replace_relation_options = true;
                    delta.relation_options = rel.options;
                    delta.next_relation_id = rel.next_relation_id;
                    for (const auto& [fid, fact] : rel.facts) {
                        delta.upserted_facts.emplace_back(fid, fact);
                    }
                }
            } else if (before.relations.IsPresent() && !(*before.relations.Get() == *after.relations.Get())) {
                const auto& rel_before = *before.relations.Get();
                const auto& rel_after = *after.relations.Get();
                delta.has_relations_update = true;
                delta.next_relation_id = rel_after.next_relation_id;
                if (!(rel_before.options == rel_after.options)) {
                    delta.replace_relation_options = true;
                    delta.relation_options = rel_after.options;
                }
                diff_map(rel_before.facts, rel_after.facts, delta.erased_facts,
                         [&](RelationIdentity fid, const RelationFact& f) {
                             delta.upserted_facts.emplace_back(fid, f);
                         });
            }
            if (after.branch.IsPresent() &&
                (!before.branch.IsPresent() || !(*before.branch.Get() == *after.branch.Get()))) {
                delta.has_branch_update = true;
                delta.branch_state = *after.branch.Get();
            }
        }

        *out_delta = std::move(delta);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "计算状态增量分配内存失败", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "计算状态增量失败", error_message);
    }
}

ErrorCode WorldDeltaJournal::ApplyDelta(
        WorldCheckpoint* checkpoint,
        const WorldStateDelta& delta,
        std::string* error_message) {
    if (checkpoint == nullptr) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "应用增量目标检查点为空", error_message);
    }
    if (checkpoint->revision != delta.base_revision ||
        checkpoint->address != delta.address ||
        checkpoint->profile != delta.profile ||
        checkpoint->schema_version != delta.schema_version) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "增量基准修订或标识不匹配", error_message);
    }
    try {
        WorldCheckpoint candidate = *checkpoint;
        candidate.time_domain = delta.time_domain;
        candidate.definition_version = delta.definition_version;
        candidate.time_domain_version = delta.time_domain_version;
        candidate.revision = delta.target_revision;
        candidate.time = delta.time;
        candidate.next_identity = delta.next_identity;
        candidate.next_action_id = delta.next_action_id;
        candidate.next_event_id = delta.next_event_id;

        for (const auto id : delta.erased_entities) candidate.entities.erase(id);
        for (const auto& ent : delta.upserted_entities) candidate.entities[ent.identity] = ent;

        for (const auto aid : delta.erased_actions) candidate.actions.erase(aid);
        for (const auto& act : delta.upserted_actions) candidate.actions[act.action_id] = act;

        for (const auto aid : delta.erased_active_actions) candidate.active_actions.erase(aid);
        for (const auto& active : delta.upserted_active_actions) candidate.active_actions[active.action_id] = active;

        for (const auto rid : delta.erased_receipts) candidate.receipts.erase(rid);
        for (const auto& [rid, rec] : delta.upserted_receipts) candidate.receipts[rid] = rec;

        if (delta.replace_events) {
            candidate.events = delta.events;
        } else {
            candidate.events.insert(candidate.events.end(), delta.events.begin(), delta.events.end());
        }

        if (delta.has_relations_update) {
            if (candidate.profile != WorldRuntimeProfile::RELATIONS || !candidate.relations.IsPresent()) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "标量检查点不能应用关系增量", error_message);
            }
            RelationState rel = *candidate.relations.Get();
            if (delta.replace_relation_options) rel.options = delta.relation_options;
            rel.next_relation_id = delta.next_relation_id;
            for (const auto fid : delta.erased_facts) rel.facts.erase(fid);
            for (const auto& [fid, fact] : delta.upserted_facts) rel.facts[fid] = fact;
            candidate.relations = RelationSection(rel);
        }
        if (delta.has_branch_update) {
            if (candidate.profile != WorldRuntimeProfile::RELATIONS) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "标量检查点不能应用分支起源增量", error_message);
            }
            candidate.branch = BranchOriginSection(delta.branch_state);
        }

        const ErrorCode valid = WorldRuntime::CheckCheckpoint(candidate, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;

        checkpoint->Swap(candidate);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "应用状态增量分配内存失败", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID,
            "应用状态增量失败", error_message);
    }
}

ErrorCode WorldDeltaJournal::EncodeDeltaFrame(
        const WorldStateDelta& delta,
        u64 frame_seq,
        std::vector<u8>* out_frame,
        std::string* error_message) {
    if (out_frame == nullptr || frame_seq == 0) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量帧编码参数无效", error_message);
    }
    try {
        const bool relations = delta.schema_version == kRelationsWorldCheckpointSchemaVersion;
        CheckpointRecordCodec::ByteWriter payload(static_cast<std::size_t>(kWorldCheckpointMaxPayloadBytes));
        if (!WorldCheckpointCodec::WriteAddress(delta.address, &payload) ||
            !payload.PutU32(delta.time_domain) ||
            !payload.PutU64(delta.definition_version) ||
            !payload.PutU64(delta.time_domain_version) ||
            !payload.PutU64(delta.base_revision) ||
            !payload.PutU64(delta.target_revision) ||
            !payload.PutU64(static_cast<u64>(delta.time)) ||
            !payload.PutU64(delta.next_identity) ||
            !payload.PutU64(delta.next_action_id) ||
            !payload.PutU64(delta.next_event_id) ||
            !WorldCheckpointCodec::PutCount(delta.erased_entities.size(), &payload)) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量元数据编码失败", error_message);
        }
        for (const auto id : delta.erased_entities) {
            if (!payload.PutU64(id.value)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除实体失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.upserted_entities.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更实体数量失败", error_message);
        for (const auto& ent : delta.upserted_entities) {
            if (!CheckpointRecordCodec::WriteEntityRecord(relations, ent.identity, ent, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更实体失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.erased_actions.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除行动数量失败", error_message);
        for (const auto aid : delta.erased_actions) {
            if (!payload.PutU64(aid)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除行动失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.upserted_actions.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更行动数量失败", error_message);
        for (const auto& act : delta.upserted_actions) {
            if (!CheckpointRecordCodec::WriteActionRecord(relations, act.action_id, act, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更行动失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.erased_active_actions.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除活动行动数量失败", error_message);
        for (const auto aid : delta.erased_active_actions) {
            if (!payload.PutU64(aid)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除活动行动失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.upserted_active_actions.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更活动行动数量失败", error_message);
        for (const auto& active : delta.upserted_active_actions) {
            if (!CheckpointRecordCodec::WriteActiveActionRecord(relations, active.action_id, active, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更活动行动失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.erased_receipts.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除回执数量失败", error_message);
        for (const auto rid : delta.erased_receipts) {
            if (!payload.PutU64(rid)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除回执失败", error_message);
        }
        if (!WorldCheckpointCodec::PutCount(delta.upserted_receipts.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更回执数量失败", error_message);
        for (const auto& [rid, rec] : delta.upserted_receipts) {
            if (!CheckpointRecordCodec::WriteReceiptRecord(relations, rid, rec, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码变更回执失败", error_message);
        }
        if (!payload.PutU8(delta.replace_events ? 1 : 0) ||
            !WorldCheckpointCodec::PutCount(delta.events.size(), &payload)) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码增量事件数量失败", error_message);
        }
        for (const auto& ev : delta.events) {
            if (!CheckpointRecordCodec::WriteEventRecord(relations, ev, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码增量事件失败", error_message);
        }
        if (!payload.PutU8(delta.has_relations_update ? 1 : 0)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码关系标识失败", error_message);
        if (delta.has_relations_update) {
            if (!payload.PutU8(delta.replace_relation_options ? 1 : 0) ||
                (delta.replace_relation_options && !WorldCheckpointCodec::WriteRelationOptions(delta.relation_options, &payload)) ||
                !payload.PutU64(delta.next_relation_id) ||
                !WorldCheckpointCodec::PutCount(delta.erased_facts.size(), &payload)) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码关系增量配置失败", error_message);
            }
            for (const auto fid : delta.erased_facts) {
                if (!payload.PutU64(fid.value)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码删除关系事实失败", error_message);
            }
            if (!WorldCheckpointCodec::PutCount(delta.upserted_facts.size(), &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码新增关系事实数量失败", error_message);
            for (const auto& [fid, fact] : delta.upserted_facts) {
                if (!CheckpointRecordCodec::WriteRelationFactRecord(fid, fact, &payload)) return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码关系事实失败", error_message);
            }
        }
        if (!payload.PutU8(delta.has_branch_update ? 1 : 0) ||
            (delta.has_branch_update && !CheckpointRecordCodec::WriteBranchOrigin(delta.branch_state, &payload))) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码分支起源增量失败", error_message);
        }

        std::vector<u8> frame = WrapFrame(
            FrameKind::DELTA, delta.schema_version, delta.profile,
            frame_seq, delta.base_revision, delta.target_revision, payload.bytes);
        out_frame->swap(frame);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "编码增量帧分配内存失败", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "编码增量帧失败", error_message);
    }
}

ErrorCode WorldDeltaJournal::DecodeDeltaFrame(std::span<const u8> frame, u64 expected_sequence, WorldStateDelta* delta) {
    ParsedHeader header;
    if (!delta || !ParseHeader(frame, &header) || header.kind != FrameKind::DELTA || header.flags != 0 ||
        header.frame_seq != expected_sequence || frame.size() != kWorldDeltaFrameHeaderBytes + header.payload_bytes)
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    const auto payload = frame.subspan(kWorldDeltaFrameHeaderBytes);
    if (WorldCheckpointCodec::Checksum(payload) != header.payload_checksum) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    const auto code = DecodeDeltaPayload(payload, header.schema_version, header.profile, delta);
    if (code == ErrorCode::SUCCESS && (header.base_revision != delta->base_revision || header.target_revision != delta->target_revision))
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    return code;
}

ErrorCode WorldDeltaJournal::EncodeBaseFrame(
        const WorldCheckpoint& checkpoint,
        u64 frame_seq,
        std::vector<u8>* out_frame,
        std::string* error_message) {
    if (out_frame == nullptr || frame_seq == 0) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "基线帧参数无效", error_message);
    }
    std::vector<u8> payload;
    const ErrorCode code = WorldCheckpointCodec::Encode(checkpoint, &payload, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    try {
        std::vector<u8> frame = WrapFrame(
            FrameKind::BASE_CHECKPOINT, checkpoint.schema_version, checkpoint.profile,
            frame_seq, checkpoint.revision, checkpoint.revision, payload);
        out_frame->swap(frame);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "编码基线帧分配内存失败", error_message);
    }
}

ErrorCode WorldDeltaJournal::DecodeDeltaPayload(
        std::span<const u8> payload,
        u32 schema_version,
        WorldRuntimeProfile profile,
        WorldStateDelta* out_delta
    ) {
    if (out_delta == nullptr) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    try {
        const bool relations = (schema_version == kRelationsWorldCheckpointSchemaVersion);
        CheckpointRecordCodec::ByteReader reader(payload, true);
        WorldStateDelta delta;
        delta.schema_version = schema_version;
        delta.profile = profile;
        if (!WorldCheckpointCodec::ReadAddress(&reader, &delta.address) ||
            !reader.ReadU32(&delta.time_domain) ||
            !reader.ReadU64(&delta.definition_version) ||
            !reader.ReadU64(&delta.time_domain_version) ||
            !reader.ReadU64(&delta.base_revision) ||
            !reader.ReadU64(&delta.target_revision) ||
            !reader.ReadI64(&delta.time) ||
            !reader.ReadU64(&delta.next_identity) ||
            !reader.ReadU64(&delta.next_action_id) ||
            !reader.ReadU64(&delta.next_event_id)) {
            return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        }
        std::size_t count = 0;
        if (!reader.ReadCount(&count, 8)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.erased_entities.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            u64 id = 0;
            if (!reader.ReadU64(&id) || id == 0) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.erased_entities.push_back(PersistentIdentity{id});
        }
        if (!reader.ReadCount(&count, 12)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.upserted_entities.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            PersistentIdentity id;
            EntityState ent;
            if (!CheckpointRecordCodec::ReadEntityRecord(relations, &reader, &id, &ent)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.upserted_entities.push_back(std::move(ent));
        }
        if (!reader.ReadCount(&count, 8)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.erased_actions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            u64 aid = 0;
            if (!reader.ReadU64(&aid) || aid == 0) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.erased_actions.push_back(aid);
        }
        if (!reader.ReadCount(&count, 32)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.upserted_actions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            ActionId aid = 0;
            ActionRecord act;
            if (!CheckpointRecordCodec::ReadActionRecord(relations, &reader, &aid, &act)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.upserted_actions.push_back(std::move(act));
        }
        if (!reader.ReadCount(&count, 8)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.erased_active_actions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            u64 aid = 0;
            if (!reader.ReadU64(&aid) || aid == 0) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.erased_active_actions.push_back(aid);
        }
        if (!reader.ReadCount(&count, 32)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.upserted_active_actions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            ActionId aid = 0;
            ActiveLongAction act;
            if (!CheckpointRecordCodec::ReadActiveActionRecord(relations, &reader, &aid, &act)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.upserted_active_actions.push_back(std::move(act));
        }
        if (!reader.ReadCount(&count, 8)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.erased_receipts.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            u64 rid = 0;
            if (!reader.ReadU64(&rid)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.erased_receipts.push_back(rid);
        }
        if (!reader.ReadCount(&count, 32)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.upserted_receipts.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            u64 rid = 0;
            CachedRequestReceipt rec;
            if (!CheckpointRecordCodec::ReadReceiptRecord(relations, &reader, &rid, &rec)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.upserted_receipts.emplace_back(rid, std::move(rec));
        }
        u8 replace_ev = 0;
        if (!reader.ReadU8(&replace_ev) || replace_ev > 1 ||
            !reader.ReadCount(&count, 60)) {
            return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        }
        delta.replace_events = (replace_ev != 0);
        delta.events.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            WorldEvent ev;
            if (!CheckpointRecordCodec::ReadEventRecord(relations, &reader, &ev)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.events.push_back(std::move(ev));
        }
        u8 has_rel = 0;
        if (!reader.ReadU8(&has_rel) || has_rel > 1) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.has_relations_update = (has_rel != 0);
        if (delta.has_relations_update) {
            u8 rep_opt = 0;
            if (!reader.ReadU8(&rep_opt) || rep_opt > 1) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.replace_relation_options = (rep_opt != 0);
            if (delta.replace_relation_options &&
                !WorldCheckpointCodec::ReadRelationOptions(&reader, &delta.relation_options)) {
                return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            }
            if (!reader.ReadU64(&delta.next_relation_id) ||
                !reader.ReadCount(&count, 8)) {
                return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            }
            delta.erased_facts.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                u64 fid = 0;
                if (!reader.ReadU64(&fid) || fid == 0) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
                delta.erased_facts.push_back(RelationIdentity{fid});
            }
            if (!reader.ReadCount(&count, 32)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            delta.upserted_facts.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                RelationIdentity fid;
                RelationFact fact;
                if (!CheckpointRecordCodec::ReadRelationFactRecord(&reader, &fid, &fact)) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
                delta.upserted_facts.emplace_back(fid, std::move(fact));
            }
        }
        u8 has_br = 0;
        if (!reader.ReadU8(&has_br) || has_br > 1) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        delta.has_branch_update = (has_br != 0);
        if (delta.has_branch_update &&
            !CheckpointRecordCodec::ReadBranchOrigin(&reader, &delta.branch_state)) {
            return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        }
        if (!reader.Done()) return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        *out_delta = std::move(delta);
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    } catch (...) {
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    }
}

WorldDeltaAppendReceipt WorldDeltaJournal::AppendFrameToDirectory(
        const std::string& directory,
        std::span<const u8> frame,
        const WorldDeltaJournalOptions& options,
        const PersistenceFlushCallback& flush_callback,
        const PersistenceDirectorySyncCallback& dir_sync_callback) {
    WorldDeltaAppendReceipt receipt;
    ParsedHeader parsed;
    if (!CheckpointRecordCodec::IsValidPath(directory) || !ParseHeader(frame, &parsed) ||
        frame.size() != kWorldDeltaFrameHeaderBytes + parsed.payload_bytes ||
        WorldCheckpointCodec::Checksum(frame.subspan(kWorldDeltaFrameHeaderBytes)) != parsed.payload_checksum) {
        receipt.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
        return receipt;
    }
    receipt.frame_seq = parsed.frame_seq;
    receipt.target_revision = parsed.target_revision;

    std::error_code dir_ec;
    std::filesystem::create_directories(worldloom::core::PlatformPath(directory), dir_ec);
    if (dir_ec) {
        receipt.error_code = ErrorCode::ERR_WAL_WRITE_FAILED;
        return receipt;
    }

    const std::string lock_path = (worldloom::core::PlatformPath(directory) / "journal.lock").string();
    worldloom::core::ScopedExclusiveLock lock(lock_path);
    if (!lock.Acquired()) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        return receipt;
    }

    const TailSummary tail = InspectTailLocked(directory);
    if (!tail.valid) {
        receipt.error_code = tail.error_code;
        return receipt;
    }
    if (tail.has_frame) {
        if (parsed.frame_seq == tail.last_seq &&
            parsed.target_revision == tail.last_revision &&
            parsed.payload_checksum == tail.last_payload_checksum &&
            parsed.kind == tail.last_kind) {
            const std::string existing_seg_path = SegmentPath(directory, tail.active_segment);
            std::string dup_diag;
            receipt.segment_index = tail.active_segment;
            receipt.synced_file = flush_callback
                ? SafeCallback([&]() { return flush_callback(&dup_diag); })
                : worldloom::core::SyncFileSync(existing_seg_path, &dup_diag);
            if (!receipt.synced_file) {
                receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
                return receipt;
            }
            receipt.synced_dir = dir_sync_callback
                ? SafeCallback([&]() { return dir_sync_callback(directory, &dup_diag); })
                : worldloom::core::SyncDirectory(directory);
            if (!receipt.synced_dir) {
                receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
                return receipt;
            }
            receipt.error_code = ErrorCode::SUCCESS;
            receipt.duplicate_ignored = true;
            return receipt;
        }
        if (parsed.frame_seq != tail.last_seq + 1 ||
            (parsed.kind == FrameKind::DELTA && parsed.base_revision != tail.last_revision)) {
            receipt.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            return receipt;
        }
    }

    u64 seg_index = tail.active_segment == 0 ? 1 : tail.active_segment;
    bool created_segment = (tail.active_segment == 0);
    if (!created_segment && tail.active_frames > 0 &&
        (tail.active_bytes + frame.size() > options.max_segment_bytes ||
         tail.active_frames >= options.max_frames_per_segment)) {
        ++seg_index;
        created_segment = true;
        receipt.rotated_segment = true;
    }

    const std::string seg_path = SegmentPath(directory, seg_index);
    std::ofstream out(worldloom::core::PlatformPath(seg_path), std::ios::binary | std::ios::app);
    if (!out.is_open()) {
        receipt.error_code = ErrorCode::ERR_WAL_WRITE_FAILED;
        return receipt;
    }
    out.write(reinterpret_cast<const char*>(frame.data()), static_cast<std::streamsize>(frame.size()));
    out.flush();
    if (!out.good()) {
        receipt.error_code = ErrorCode::ERR_WAL_WRITE_FAILED;
        return receipt;
    }
    out.close();
    if (out.fail()) {
        receipt.error_code = ErrorCode::ERR_WAL_WRITE_FAILED;
        return receipt;
    }

    std::string diag;
    receipt.synced_file = flush_callback ? SafeCallback([&]() { return flush_callback(&diag); })
                                         : worldloom::core::SyncFileSync(seg_path, &diag);
    if (!receipt.synced_file) {
        receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
        return receipt;
    }
    if (created_segment) {
        receipt.synced_dir = dir_sync_callback ? SafeCallback([&]() { return dir_sync_callback(directory, &diag); })
                                               : worldloom::core::SyncDirectory(directory);
        if (!receipt.synced_dir) {
            receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
            return receipt;
        }
    } else {
        receipt.synced_dir = true;
    }

    receipt.appended = true;
    receipt.segment_index = seg_index;
    receipt.bytes = frame.size();
    receipt.error_code = ErrorCode::SUCCESS;
    return receipt;
}

ErrorCode WorldDeltaJournal::RecoverFromDirectory(
        const std::string& directory,
        WorldCheckpoint* out_checkpoint,
        WorldDeltaRecoveryReport* out_report,
        const WorldDeltaJournalOptions& options,
        const WorldStreamCodecOptions& stream_options,
        std::string* error_message) {
    if (!CheckpointRecordCodec::IsValidPath(directory) || out_checkpoint == nullptr) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "日志恢复目录或输出无效", error_message);
    }
    if (!std::filesystem::exists(worldloom::core::PlatformPath(directory))) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志目录不存在", error_message);
    }

    const std::string lock_path = (worldloom::core::PlatformPath(directory) / "journal.lock").string();
    worldloom::core::ScopedExclusiveLock lock(lock_path);
    if (!lock.Acquired()) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED, "获取恢复文件锁失败", error_message);
    }

    try {
        WorldDeltaRecoveryReport report;
        WorldCheckpoint recovered;
        bool has_state = false;

        const std::string base_path = (worldloom::core::PlatformPath(directory) / "base.wls2").string();
        if (std::filesystem::exists(worldloom::core::PlatformPath(base_path))) {
            std::ifstream base_in(worldloom::core::PlatformPath(base_path), std::ios::binary);
            if (!base_in.is_open()) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "无法打开基线流式检查点", error_message);
            }
            const ErrorCode base_code = WorldCheckpointStreamCodec::ReadFromStream(base_in, &recovered, stream_options, error_message);
            if (base_code != ErrorCode::SUCCESS) return base_code;
            has_state = true;
            report.used_base_checkpoint = true;
            report.base_checkpoint_revision = recovered.revision;
        }

        const std::vector<std::pair<u64, std::string>> segments = ListSegmentsLocked(directory);
        report.segments_scanned = segments.size();

        u64 expected_seq = 0;
        u64 total_bytes_read = 0;
        for (std::size_t s = 0; s < segments.size(); ++s) {
            const bool is_last_segment = (s + 1 == segments.size());
            const std::string& seg_path = segments[s].second;
            std::ifstream seg_in(worldloom::core::PlatformPath(seg_path), std::ios::binary);
            if (!seg_in.is_open()) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "无法打开日志段文件", error_message);
            }
            std::vector<u8> raw{std::istreambuf_iterator<char>(seg_in), std::istreambuf_iterator<char>()};
            if (seg_in.bad()) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "读取日志段失败", error_message);
            }
            seg_in.close();
            if (raw.size() > options.max_total_bytes - total_bytes_read) {
                return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志总字节超过限制", error_message);
            }
            total_bytes_read += raw.size();

            std::size_t offset = 0;
            std::size_t truncate_offset = raw.size();
            bool need_truncate = false;
            while (offset < raw.size()) {
                if (report.frames_replayed >= options.max_frames) {
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志帧数超过限制", error_message);
                }
                const std::size_t rem = raw.size() - offset;
                if (rem < kWorldDeltaFrameHeaderBytes) {
                    if (is_last_segment && options.truncate_short_tail_on_recover) {
                        report.had_short_write_tail = true;
                        report.truncated_bytes += rem;
                        truncate_offset = offset;
                        need_truncate = true;
                        break;
                    }
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED, "增量日志帧头被截断", error_message);
                }
                ParsedHeader hdr;
                if (!ParseHeader(std::span<const u8>(raw.data() + offset, kWorldDeltaFrameHeaderBytes), &hdr)) {
                    if (is_last_segment && options.truncate_torn_tail_on_recover &&
                        offset + kWorldDeltaFrameHeaderBytes == raw.size()) {
                        report.had_torn_tail = true;
                        report.truncated_bytes += rem;
                        truncate_offset = offset;
                        need_truncate = true;
                        break;
                    }
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志帧头损坏", error_message);
                }
                const std::size_t payload_offset = offset + kWorldDeltaFrameHeaderBytes;
                if (hdr.payload_bytes > raw.size() - payload_offset) {
                    if (is_last_segment && options.truncate_short_tail_on_recover) {
                        report.had_short_write_tail = true;
                        report.truncated_bytes += (raw.size() - offset);
                        truncate_offset = offset;
                        need_truncate = true;
                        break;
                    }
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED, "增量日志载荷短写截断", error_message);
                }
                const std::span<const u8> payload(raw.data() + payload_offset, static_cast<std::size_t>(hdr.payload_bytes));
                const bool at_very_end = (payload_offset + payload.size() == raw.size());
                if (WorldCheckpointCodec::Checksum(payload) != hdr.payload_checksum) {
                    if (is_last_segment && at_very_end && options.truncate_torn_tail_on_recover) {
                        report.had_torn_tail = true;
                        report.truncated_bytes += (raw.size() - offset);
                        truncate_offset = offset;
                        need_truncate = true;
                        break;
                    }
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志载荷校验和不匹配", error_message);
                }

                if (expected_seq != 0 && hdr.frame_seq != expected_seq) {
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志帧序号不连续", error_message);
                }
                expected_seq = hdr.frame_seq + 1;

                if (hdr.kind == FrameKind::BASE_CHECKPOINT) {
                    WorldCheckpoint base_cp;
                    const ErrorCode dec = WorldCheckpointCodec::Decode(payload, &base_cp, error_message);
                    if (dec != ErrorCode::SUCCESS) return dec;
                    recovered.Swap(base_cp);
                    has_state = true;
                } else {
                    if (!has_state) {
                        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "缺少基线检查点导致无法重放增量", error_message);
                    }
                    WorldStateDelta delta;
                    const ErrorCode dec = DecodeDeltaPayload(payload, hdr.schema_version, hdr.profile, &delta);
                    if (dec != ErrorCode::SUCCESS) {
                        return WorldCheckpointCodec::Fail(dec, "解析增量帧载荷失败", error_message);
                    }
                    const ErrorCode app = ApplyDelta(&recovered, delta, error_message);
                    if (app != ErrorCode::SUCCESS) return app;
                }
                ++report.frames_replayed;
                offset = payload_offset + payload.size();
            }

            if (need_truncate) {
                std::error_code rec_ec;
                std::filesystem::resize_file(worldloom::core::PlatformPath(seg_path), truncate_offset, rec_ec);
                if (rec_ec) {
                    return WorldCheckpointCodec::Fail(ErrorCode::ERR_WAL_WRITE_FAILED, "截断修复损坏尾段失败", error_message);
                }
                std::string diag;
                (void)worldloom::core::SyncFileSync(seg_path, &diag);
                (void)worldloom::core::SyncDirectory(directory);
            }
        }

        if (!has_state) {
            return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "增量日志不包含有效世界状态", error_message);
        }
        report.recovered_revision = recovered.revision;
        out_checkpoint->Swap(recovered);
        if (out_report != nullptr) *out_report = report;
        return ErrorCode::SUCCESS;
    } catch (const std::bad_alloc&) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "日志恢复分配内存失败", error_message);
    } catch (...) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "日志恢复发生异常", error_message);
    }
}

ErrorCode WorldDeltaJournal::RecoverAndRestore(
        const std::string& directory,
        WorldRuntime& runtime,
        WorldDeltaRecoveryReport* out_report,
        const WorldDeltaJournalOptions& options,
        const WorldStreamCodecOptions& stream_options,
        std::string* error_message) {
    WorldCheckpoint checkpoint;
    const ErrorCode code = RecoverFromDirectory(directory, &checkpoint, out_report, options, stream_options, error_message);
    if (code != ErrorCode::SUCCESS) return code;
    return runtime.RestoreCheckpoint(checkpoint, error_message);
}

ErrorCode WorldDeltaJournal::ReadNextFrameSequence(
        const std::string& directory,
        u64* out_next_seq,
        Revision* out_last_revision
    ) {
    if (!CheckpointRecordCodec::IsValidPath(directory) || out_next_seq == nullptr || out_last_revision == nullptr) {
        return ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    }
    const std::string lock_path = (worldloom::core::PlatformPath(directory) / "journal.lock").string();
    worldloom::core::ScopedExclusiveLock lock(lock_path);
    if (!lock.Acquired()) return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
    const TailSummary tail = InspectTailLocked(directory);
    if (!tail.valid) return tail.error_code;
    *out_next_seq = tail.has_frame ? (tail.last_seq + 1) : 1;
    *out_last_revision = tail.has_frame ? tail.last_revision : 0;
    return ErrorCode::SUCCESS;
}

std::vector<std::string> WorldDeltaJournal::ListSegmentPaths(const std::string& directory) {
    std::vector<std::string> result;
    if (!CheckpointRecordCodec::IsValidPath(directory) ||
        !std::filesystem::exists(worldloom::core::PlatformPath(directory))) {
        return result;
    }
    for (const auto& [idx, path] : ListSegmentsLocked(directory)) {
        (void)idx;
        result.push_back(path);
    }
    return result;
}

std::string WorldDeltaJournal::SegmentPath(const std::string& directory, u64 index) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "seg-%08llu.wld2", static_cast<unsigned long long>(index));
    return (worldloom::core::PlatformPath(directory) / buf).string();
}

std::vector<std::pair<u64, std::string>> WorldDeltaJournal::ListSegmentsLocked(const std::string& directory) {
    std::vector<std::pair<u64, std::string>> segments;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(worldloom::core::PlatformPath(directory), ec)) {
        if (ec || !entry.is_regular_file()) continue;
        const std::string name = worldloom::core::PlatformPathString(entry.path().filename());
        if (name.size() == 17 && name.rfind("seg-", 0) == 0 && name.compare(12, 5, ".wld2") == 0) {
            u64 index = 0;
            bool digits_ok = true;
            for (std::size_t i = 4; i < 12; ++i) {
                if (name[i] < '0' || name[i] > '9') { digits_ok = false; break; }
                index = index * 10 + static_cast<u64>(name[i] - '0');
            }
            if (digits_ok && index > 0) {
                segments.emplace_back(index, worldloom::core::PlatformPathString(entry.path()));
            }
        }
    }
    std::sort(segments.begin(), segments.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return segments;
}

std::vector<u8> WorldDeltaJournal::WrapFrame(
        WorldDeltaJournal::FrameKind kind, u32 schema_version, WorldRuntimeProfile profile,
        u64 frame_seq, Revision base_revision, Revision target_revision,
        std::span<const u8> payload
    ) {
    std::vector<u8> frame(kWorldDeltaFrameHeaderBytes + payload.size());
    CheckpointRecordCodec::WriteU32At(frame, 0, kWorldDeltaJournalMagic);
    CheckpointRecordCodec::WriteU32At(frame, 4, schema_version);
    frame[8] = static_cast<u8>(kind);
    frame[9] = static_cast<u8>(profile);
    frame[10] = 0;
    frame[11] = 0;
    CheckpointRecordCodec::WriteU32At(frame, 12, 0);
    CheckpointRecordCodec::WriteU64At(frame, 16, frame_seq);
    CheckpointRecordCodec::WriteU64At(frame, 24, base_revision);
    CheckpointRecordCodec::WriteU64At(frame, 32, target_revision);
    CheckpointRecordCodec::WriteU64At(frame, 40, payload.size());
    CheckpointRecordCodec::WriteU64At(frame, 48, WorldCheckpointCodec::Checksum(payload));
    CheckpointRecordCodec::WriteU64At(
        frame, 56, WorldCheckpointCodec::Checksum(std::span<const u8>(frame.data(), 56)));
    std::copy(payload.begin(), payload.end(), frame.begin() + kWorldDeltaFrameHeaderBytes);
    return frame;
}

bool WorldDeltaJournal::ParseHeader(std::span<const u8> input, WorldDeltaJournal::ParsedHeader* out_header) noexcept {
    if (input.size() < kWorldDeltaFrameHeaderBytes || out_header == nullptr) return false;
    CheckpointRecordCodec::ByteReader reader(input.first(kWorldDeltaFrameHeaderBytes), true);
    u32 magic = 0, version = 0, reserved = 0;
    u8 kind_u8 = 0, profile_u8 = 0, f1 = 0, f2 = 0;
    u64 seq = 0, base_rev = 0, target_rev = 0, bytes = 0, pcrc = 0, hcrc = 0;
    if (!reader.ReadU32(&magic) || !reader.ReadU32(&version) ||
        !reader.ReadU8(&kind_u8) || !reader.ReadU8(&profile_u8) ||
        !reader.ReadU8(&f1) || !reader.ReadU8(&f2) ||
        !reader.ReadU32(&reserved) || !reader.ReadU64(&seq) ||
        !reader.ReadU64(&base_rev) || !reader.ReadU64(&target_rev) ||
        !reader.ReadU64(&bytes) || !reader.ReadU64(&pcrc) || !reader.ReadU64(&hcrc)) {
        return false;
    }
    if (magic != kWorldDeltaJournalMagic || seq == 0 || bytes == 0 ||
        bytes > kWorldCheckpointMaxPayloadBytes ||
        (version != kWorldCheckpointSchemaVersion && version != kRelationsWorldCheckpointSchemaVersion) ||
        (kind_u8 != static_cast<u8>(FrameKind::BASE_CHECKPOINT) && kind_u8 != static_cast<u8>(FrameKind::DELTA)) ||
        (profile_u8 != static_cast<u8>(WorldRuntimeProfile::SCALAR) &&
         profile_u8 != static_cast<u8>(WorldRuntimeProfile::RELATIONS)) ||
        hcrc != WorldCheckpointCodec::Checksum(input.first(56))) {
        return false;
    }
    out_header->schema_version = version;
    out_header->kind = static_cast<FrameKind>(kind_u8);
    out_header->profile = static_cast<WorldRuntimeProfile>(profile_u8);
    out_header->flags = static_cast<u16>(f1 | (u16(f2) << 8));
    out_header->frame_seq = seq;
    out_header->base_revision = base_rev;
    out_header->target_revision = target_rev;
    out_header->payload_bytes = bytes;
    out_header->payload_checksum = pcrc;
    return true;
}

WorldDeltaJournal::TailSummary WorldDeltaJournal::InspectTailLocked(const std::string& directory) {
    TailSummary summary;
    const auto segments = ListSegmentsLocked(directory);
    if (segments.empty()) {
        summary.valid = true;
        return summary;
    }
    for (std::size_t s = 0; s < segments.size(); ++s) {
        std::ifstream in(worldloom::core::PlatformPath(segments[s].second), std::ios::binary);
        if (!in.is_open()) {
            summary.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            return summary;
        }
        std::vector<u8> raw{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        if (in.bad()) {
            summary.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
            return summary;
        }
        std::size_t off = 0;
        u64 seg_frames = 0;
        while (off < raw.size()) {
            const std::size_t rem = raw.size() - off;
            ParsedHeader hdr;
            if (rem < kWorldDeltaFrameHeaderBytes ||
                !ParseHeader(std::span<const u8>(raw.data() + off, kWorldDeltaFrameHeaderBytes), &hdr) ||
                hdr.payload_bytes > rem - kWorldDeltaFrameHeaderBytes) {
                summary.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED;
                return summary;
            }
            const auto payload = std::span<const u8>(
                raw.data() + off + kWorldDeltaFrameHeaderBytes,
                static_cast<std::size_t>(hdr.payload_bytes));
            if (WorldCheckpointCodec::Checksum(payload) != hdr.payload_checksum) {
                summary.error_code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
                return summary;
            }
            summary.has_frame = true;
            summary.last_seq = hdr.frame_seq;
            summary.last_revision = hdr.target_revision;
            summary.last_payload_checksum = hdr.payload_checksum;
            summary.last_kind = hdr.kind;
            ++seg_frames;
            off += kWorldDeltaFrameHeaderBytes + payload.size();
        }
        if (s + 1 == segments.size()) {
            summary.active_segment = segments[s].first;
            summary.active_bytes = raw.size();
            summary.active_frames = seg_frames;
        }
    }
    summary.valid = true;
    return summary;
}

WorldPersistenceCoordinator::WorldPersistenceCoordinator(
        std::string directory,
        WorldDeltaJournalOptions delta_options,
        WorldStreamCodecOptions stream_options): directory_(std::move(directory)),
          delta_options_(delta_options),
          stream_options_(stream_options) {}

void WorldPersistenceCoordinator::SetFailureHooks(
        WorldPersistenceCoordinator::FrameWriteHook frame_hook,
        PersistenceFlushCallback flush_callback,
        PersistenceDirectorySyncCallback dir_sync_callback) {
    frame_hook_ = std::move(frame_hook);
    flush_callback_ = std::move(flush_callback);
    dir_sync_callback_ = std::move(dir_sync_callback);
}

ErrorCode WorldPersistenceCoordinator::Initialize(
        const WorldRuntime& runtime,
        std::string* error_message) {
    if (!CheckpointRecordCodec::IsValidPath(directory_)) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "协调器持久化目录无效", error_message);
    }
    std::error_code ec;
    std::filesystem::create_directories(worldloom::core::PlatformPath(directory_), ec);
    if (ec) {
        return WorldCheckpointCodec::Fail(ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED, "创建持久化目录失败", error_message);
    }
    last_durable_checkpoint_.reset();
    durable_revision_ = 0;
    adopted_revision_ = runtime.GetRevision();
    return CompactBaseCheckpoint(runtime, error_message);
}

ErrorCode WorldPersistenceCoordinator::SyncAdoptedState(
        const WorldRuntime& runtime,
        std::string* error_message) {
    const WorldCheckpoint current = runtime.ExportCheckpoint();
    adopted_revision_ = current.revision;
    if (!last_durable_checkpoint_.has_value() || current.revision < durable_revision_) {
        return CompactBaseCheckpoint(runtime, error_message);
    }
    if (current.revision == durable_revision_ && current == *last_durable_checkpoint_) {
        last_error_ = ErrorCode::SUCCESS;
        return ErrorCode::SUCCESS;
    }

    WorldStateDelta delta;
    const ErrorCode diff_code = WorldDeltaJournal::ComputeDelta(
        *last_durable_checkpoint_, current, &delta, error_message);
    if (diff_code != ErrorCode::SUCCESS) {
        last_error_ = diff_code;
        ++pending_save_failures_;
        return diff_code;
    }

    u64 next_seq = 1;
    Revision tail_rev = 0;
    const ErrorCode seq_code = WorldDeltaJournal::ReadNextFrameSequence(directory_, &next_seq, &tail_rev);
    if (seq_code != ErrorCode::SUCCESS) {
        last_error_ = seq_code;
        ++pending_save_failures_;
        return seq_code;
    }

    // 若此前保存写入了一半后中断，先使用全量增量或当前 durable 基线重编；
    // 但如果日志中还没有任何帧且 base.wls2 落后于 durable，确保 base_revision 对齐日志尾部。
    if (tail_rev != 0 && delta.base_revision != tail_rev) {
        return CompactBaseCheckpoint(runtime, error_message);
    }

    std::vector<u8> frame;
    const ErrorCode enc_code = WorldDeltaJournal::EncodeDeltaFrame(delta, next_seq, &frame, error_message);
    if (enc_code != ErrorCode::SUCCESS) {
        last_error_ = enc_code;
        ++pending_save_failures_;
        return enc_code;
    }
    if (frame_hook_) {
        const ErrorCode injected = frame_hook_(frame);
        if (injected != ErrorCode::SUCCESS) {
            last_error_ = injected;
            ++pending_save_failures_;
            return WorldCheckpointCodec::Fail(injected, "已采用状态保存被写入钩子拒绝", error_message);
        }
    }

    const WorldDeltaAppendReceipt appended = WorldDeltaJournal::AppendFrameToDirectory(
        directory_, frame, delta_options_, flush_callback_, dir_sync_callback_);
    if (!appended.Succeeded()) {
        last_error_ = appended.error_code;
        ++pending_save_failures_;
        return WorldCheckpointCodec::Fail(appended.error_code, "追加增量日志帧失败", error_message);
    }

    last_durable_checkpoint_ = current;
    durable_revision_ = current.revision;
    last_error_ = ErrorCode::SUCCESS;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPersistenceCoordinator::RetryPendingSave(
        const WorldRuntime& runtime,
        std::string* error_message) {
    return SyncAdoptedState(runtime, error_message);
}

ErrorCode WorldPersistenceCoordinator::CompactBaseCheckpoint(
        const WorldRuntime& runtime,
        std::string* error_message) {
    const WorldCheckpoint current = runtime.ExportCheckpoint();
    adopted_revision_ = current.revision;

    if (frame_hook_) {
        std::vector<u8> encoded;
        const ErrorCode enc = WorldCheckpointCodec::Encode(current, &encoded, error_message);
        if (enc != ErrorCode::SUCCESS) {
            last_error_ = enc;
            ++pending_save_failures_;
            return enc;
        }
        const ErrorCode injected = frame_hook_(encoded);
        if (injected != ErrorCode::SUCCESS) {
            last_error_ = injected;
            ++pending_save_failures_;
            return WorldCheckpointCodec::Fail(injected, "压缩检查点被写入钩子拒绝", error_message);
        }
    }

    const std::string base_path = (worldloom::core::PlatformPath(directory_) / "base.wls2").string();
    const CheckpointPersistReceipt receipt = WorldCheckpointStreamCodec::SaveRuntimeToFile(
        runtime, base_path, stream_options_, nullptr, flush_callback_, dir_sync_callback_);
    if (!receipt.Succeeded()) {
        last_error_ = receipt.error_code;
        ++pending_save_failures_;
        return WorldCheckpointCodec::Fail(receipt.error_code, "写入基线流式检查点失败", error_message);
    }

    // 基线原子替换并落盘后再清理旧段
    for (const auto& seg : WorldDeltaJournal::ListSegmentPaths(directory_)) {
        std::error_code rm_ec;
        std::filesystem::remove(worldloom::core::PlatformPath(seg), rm_ec);
    }
    (void)worldloom::core::SyncDirectory(directory_);

    last_durable_checkpoint_ = current;
    durable_revision_ = current.revision;
    last_error_ = ErrorCode::SUCCESS;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPersistenceCoordinator::RecoverAndRestore(
        WorldRuntime& runtime,
        WorldDeltaRecoveryReport* out_report,
        std::string* error_message) {
    const ErrorCode code = WorldDeltaJournal::RecoverAndRestore(
        directory_, runtime, out_report, delta_options_, stream_options_, error_message);
    if (code != ErrorCode::SUCCESS) {
        last_error_ = code;
        return code;
    }
    last_durable_checkpoint_ = runtime.ExportCheckpoint();
    durable_revision_ = last_durable_checkpoint_->revision;
    adopted_revision_ = durable_revision_;
    last_error_ = ErrorCode::SUCCESS;
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::kernel
