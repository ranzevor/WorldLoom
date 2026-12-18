#include "creation_roles.hpp"
#include "studio_support.hpp"
#include <worldloom/core/sha256.hpp>

namespace worldloom::apps {
using namespace studio_detail;

bool RecoverPortalDecision(const std::filesystem::path& dir, std::map<std::string, HostedWorldSession>& worlds,
                           Value& manifest,std::map<std::string,std::pair<Value,std::string>>& unavailable,std::string* error) {
    const auto path = dir / "pair.pending";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return !ec;
    std::ifstream input(path, std::ios::binary);
    std::string header;
    if (!std::getline(input,header)) return false;
    Value receipt;
    std::string operation,connection;
    std::size_t count=2;
    if (header=="WorldLoom.exchange/1") {
        std::string expected,actual;
        u64 length{};
        if (!std::getline(input,header) || (header!="1" && header!="2")) return false;
        count=header=="1"?1u:2u;
        if (!std::getline(input,expected) || !std::getline(input,header) ||
            !ParseRevisionU64(header,length) || !length || length>kWorldCheckpointJournalMaxDocumentBytes) return false;
        std::string encoded(static_cast<std::size_t>(length),'\0');
        if (!input.read(encoded.data(),static_cast<std::streamsize>(length)) ||
            ParseJson(encoded,receipt)!=JsonError::NONE || CanonicalJsonSha256Hex(receipt,actual)!=JsonError::NONE ||
            expected!=actual || !common_detail::ReadString(receipt,"operation_id",operation) || operation.empty() ||
            !common_detail::ReadString(receipt,"connection_id",connection) || connection.empty()) return false;
    } else if (header!="WorldLoom.pair/1") return false;
    std::vector<WorldCheckpoint> images(count);
    for (auto& image : images) {
        u64 length = 0;
        if (!std::getline(input, header) || !ParseRevisionU64(header, length) ||
            length < kWorldCheckpointHeaderBytes || length > kWorldCheckpointJournalMaxDocumentBytes) return false;
        std::vector<u8> bytes(static_cast<std::size_t>(length));
        if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
            WorldCheckpointCodec::Decode(bytes, &image, error) != ErrorCode::SUCCESS) return false;
    }
    if ((count==2 && images[0].address==images[1].address) || input.peek()!=std::char_traits<char>::eof()) return false;
    input.close();
    // Do not apply half of a joint decision when one participant is unavailable.
    // The original decision stays pending and both endpoints stay out of simulation.
    if (!unavailable.empty()) {
        const auto* rows=Member(manifest,"worlds");
        if (!rows) return false;
        std::map<std::string,const Value*> affected;
        bool deferred=false;
        for (const auto& entry:std::get<Value::Array>(rows->data)) {
            u64 world{},branch{};
            std::string name;
            if (!ReadU64Any(entry,"numeric_world_id",world) || !ReadU64Any(entry,"numeric_branch_id",branch) ||
                !common_detail::ReadString(entry,"world_key",name)) continue;
            if (std::none_of(images.begin(),images.end(),[&](const auto& cp) {
                    return cp.address==WorldAddress{world,branch};
                })) continue;
            affected.emplace(name,&entry);
            deferred|=unavailable.contains(name);
        }
        if (deferred) {
            if (affected.size()!=images.size()) return false;
            for (const auto& [key,row]:affected) {
                worlds.erase(key);
                unavailable.try_emplace(key,*row,"关联实例的扩展不可用，等待共同恢复");
            }
            return true;
        }
    }
    HostedWorldSession* source=nullptr;
    bool recorded=false;
    for (const auto& image : images) {
        auto it = std::find_if(worlds.begin(), worlds.end(), [&](const auto& row) {
            return row.second.ActiveRuntime() && row.second.ActiveRuntime()->GetAddress() == image.address;
        });
        if (it == worlds.end() || !it->second.ActiveRuntime() || !it->second.durable_store) return false;
        auto& session = it->second;
        if (!operation.empty()) {
            const bool first=&image==&images.front();
            u64 revision{};
            if (!sub_detail::ReadU64Json(receipt,first?"source_revision":"target_revision",revision) ||
                revision!=image.revision) return false;
            if (first) {
                if (!session.connections.contains(connection)) return false;
                source=&session;
                const auto existing=session.exchange_operations.find(operation);
                recorded=existing!=session.exchange_operations.end() && existing->second==receipt;
                if (existing!=session.exchange_operations.end() && !recorded) {
                    u64 current{},incoming{};
                    if (!sub_detail::ReadU64Json(existing->second,"revision",current) ||
                        !sub_detail::ReadU64Json(receipt,"revision",incoming) || incoming<=current) return false;
                }
            } else {
                std::string target;
                if (!source || !common_detail::ReadString(source->connections.at(connection),"target",target) ||
                    target!=session.world_key) return false;
            }
        }
        if (recorded && session.ActiveRuntime()->GetRevision()>image.revision) continue;
        if (session.ActiveRuntime()->GetRevision() > image.revision) {
            if (error) *error = "Transfer decision conflicts with a newer boundary of " + session.world_key;
            return false;
        }
        const auto restored=session.definition_session ? session.definition_session->RestoreCheckpointChecked(image,error)
                                                        : session.runtime->RestoreCheckpoint(image,error);
        if (restored != ErrorCode::SUCCESS ||
            session.durable_store->RotateCheckpoint(image, error) != ErrorCode::SUCCESS) return false;
        if (session.projection) session.projection->SyncFromSnapshot(session.ActiveRuntime()->Snapshot());
        if (session.subsystems) session.subsystems->delivery.BindWorldRuntime(session.ActiveRuntime(),{},0,true);
        if (!image.receipts.empty()) session.next_action_req_seq = (std::max)(session.next_action_req_seq, image.receipts.rbegin()->first + 1);
    }
    if (source && !recorded) {
        source->exchange_operations.insert_or_assign(operation,receipt);
        bool updated=false;
        for (auto& [name,section]:std::get<Value::Object>(manifest.data)) {
            if (name!="worlds") continue;
            for (auto& row:std::get<Value::Array>(section.data)) {
                std::string key;
                if (!common_detail::ReadString(row,"world_key",key) || key!=source->world_key) continue;
                Value::Object records;
                for (const auto& [id,entry]:source->exchange_operations) records.emplace_back(id,entry);
                UpsertField(std::get<Value::Object>(row.data),"exchange_operations",Value(std::move(records)));
                updated=true;
                break;
            }
        }
        if (!updated || !op_detail::WriteJsonFileAtomically((dir/"hosted_worlds"/"manifest.json").string(),manifest)) return false;
    }
    return RetirePairDecision(path);
}

bool WorldLoomHostApp::SaveAllToDirectory(const std::filesystem::path& dir, std::string* err_out) const {
    std::lock_guard storage(storage_mutex_);
    return SaveWithStorageLock(dir, err_out);
}

bool WorldLoomHostApp::SaveWithStorageLock(const std::filesystem::path& dir, std::string* err_out) const {
    if (persistence_failed_.load()) { if (err_out) *err_out = "Storage fault requires recovery before saving"; return false; }
    if (dir.empty()) {
        if (err_out) *err_out = "data_dir is empty";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        if (err_out) *err_out = "failed to create data_dir: " + ec.message();
        return false;
    }
    const std::string dir_str = dir.string();
    if (!ext_wb_.SaveToDirectory(dir_str)) {
        if (err_out) *err_out = "failed to persist AuthoringWorkbench / AgentExtension state";
        return false;
    }
    if (!wb_.Policies().SaveToDirectory(dir_str)) {
        if (err_out) *err_out = "failed to persist AdoptionPolicyService";
        return false;
    }
    if (!wb_.Authorization().SaveToFile((dir / "auth_state.json").string()) || !wb_.Budgets().SaveToFile((dir / "budgets.json").string())) {
        if (err_out) *err_out = "Failed saving authorization or budgets";
        return false;
    }
    std::lock_guard<std::mutex> lock(worlds_mutex_);

    // Persist CryptographicAuditLedger entries
    {
        const auto aentries = const_cast<AgentExtensionWorkbench&>(ext_wb_).SnapshotAudit();
        const auto awr = core::WriteFileAtomically(
            (dir / "audit_ledger.bin").string(),
            [&](std::ostream& os) {
                if (!aentries.empty()) {
                    os.write(reinterpret_cast<const char*>(aentries.data()),
                             static_cast<std::streamsize>(aentries.size() * sizeof(observability::AuditLogEntryPOD)));
                }
                return os.good();
            },
            ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
        if (awr.error_code != ErrorCode::SUCCESS || !awr.replaced) {
            if (err_out) *err_out = "failed to persist audit_ledger.bin";
            return false;
        }
    }

    // Persist disk-backed DataRetention index
    std::filesystem::create_directories(dir / "archives", ec);
    if (!const_cast<AgentExtensionWorkbench&>(ext_wb_).Retention().SaveDiskIndex(err_out)) return false;

    const auto hw_dir = dir / "hosted_worlds";
    std::filesystem::create_directories(hw_dir, ec);
    if (ec) {
        if (err_out) *err_out = "failed to create hosted_worlds dir";
        return false;
    }

    // Flush dirty kinematic poses before exporting checkpoints.
    const_cast<WorldLoomHostApp*>(this)->FlushAllDirtyPosesLocked(NowMonotonicMs());
    Value::Array sess_arr;
    if (!unavailable_.empty() && !std::filesystem::equivalent(unavailable_root_,dir,ec)) {
        if (err_out) *err_out="存在未装载的实例，请在原工作区保存";
        return false;
    }
    for (const auto& entry:unavailable_) sess_arr.push_back(entry.second.first);
    for (const auto* catalog:{&worlds_,&unloaded_}) for (const auto& [wkey,sess]:*catalog) {
        const auto* rt=sess.ActiveRuntime();
        if (!rt && !sess.stored) {
            if (err_out) *err_out="实例缺少运行与存储状态 "+wkey;
            return false;
        }
        const std::string safe_key=SanitizeId(wkey);
        const auto target_dir=dir/"worlds"/safe_key;
        if (sess.stored) {
            if (sess.stored->directory.empty() || !std::filesystem::equivalent(sess.stored->directory,target_dir,ec)) {
                WorldCheckpoint checkpoint;
                std::string error;
                WorldDurableStore target;
                if (!sess.stored->Read(checkpoint,error) || target.Open(target_dir,&error)!=ErrorCode::SUCCESS ||
                    target.RotateCheckpoint(checkpoint,&error)!=ErrorCode::SUCCESS) {
                    if (err_out) *err_out=error;
                    return false;
                }
            }
        } else {
            const auto checkpoint=rt->ExportCheckpoint();
            if (sess.durable_store && sess.durable_store->WaitForBoundaries(err_out)!=ErrorCode::SUCCESS) return false;
            if (sess.durable_store && std::filesystem::equivalent(sess.durable_store->WorldDir(),target_dir,ec)) {
                if (sess.durable_store->RotateCheckpoint(checkpoint,err_out)!=ErrorCode::SUCCESS) return false;
            } else {
                WorldDurableStore target;
                if (target.Open(target_dir,err_out)!=ErrorCode::SUCCESS ||
                    target.RotateCheckpoint(checkpoint,err_out)!=ErrorCode::SUCCESS) return false;
            }
        }

        Value::Object sobj;
        sobj.emplace_back("storage",Value("worlds"));
        if (sess.stored) {
            const auto& state=*sess.stored;
            sobj.emplace_back("unloaded",Value(Value::Object{{"stage",Value(state.stage)},
                {"revision",MakeDecimalU64(state.revision)},{"time",MakeDecimalI64(state.time)},
                {"entity_count",MakeDecimalU64(state.entities)}}));
        }
        if (!sess.clock_error.empty()) sobj.emplace_back("clock_error",Value(sess.clock_error));
        common_detail::PutField(sobj, "world_key", Value{sess.world_key});
        common_detail::PutField(sobj, "world_id", Value{sess.world_id});
        common_detail::PutField(sobj, "branch_id", Value{sess.branch_id});
        common_detail::PutField(sobj, "parent_branch", Value{sess.parent_branch});
        for (const auto* records:{&sess.connections,&sess.exchange_operations}) {
            if (records->empty()) continue;
            Value::Object entries;
            for (const auto& [name,item]:*records) entries.emplace_back(name,item);
            sobj.emplace_back(records==&sess.connections ? "connections" : "exchange_operations",Value(std::move(entries)));
        }
        if (!sess.fork_definition.empty()) sobj.emplace_back("fork_definition",Value(sess.fork_definition));
        common_detail::PutField(sobj, "template_id", Value{sess.template_id});
        common_detail::PutField(sobj, "package_id", Value{sess.package_id});
        if (!sess.package_id.empty()) common_detail::PutField(sobj, "package_content_id", Value{sess.package_content_id});
        if (sess.dependency_lock) {
            Value::Object pins;
            for (const auto& [id, hash] : *sess.dependency_lock) common_detail::PutField(pins, id, Value(hash));
            common_detail::PutField(sobj, "dependency_lock", Value(std::move(pins)));
        }
        common_detail::PutField(sobj, "package_params", sess.package_params);
        common_detail::PutField(sobj, "domain", Value{sess.domain});
        common_detail::PutField(sobj, "domain_label", Value{sess.domain_label});
        common_detail::PutField(sobj, "title", Value{sess.title});
        common_detail::PutField(sobj, "summary", Value{sess.summary});
        common_detail::PutField(sobj, "numeric_world_id", MakeDecimalU64(sess.numeric_world_id));
        common_detail::PutField(sobj, "numeric_branch_id", MakeDecimalU64(sess.numeric_branch_id));
        common_detail::PutField(sobj, "next_branch_seq", MakeDecimalU64(sess.next_branch_seq));
        common_detail::PutField(sobj, "next_action_req_seq", MakeDecimalU64(sess.next_action_req_seq));
        common_detail::PutField(sobj,"suspended",Value(sess.execution_suspended));
        common_detail::PutField(sobj,"clock_phase",MakeDecimalU64(sess.world_tick_phase));
        common_detail::PutField(sobj, "next_ckpt_seq", MakeDecimalU64(sess.next_ckpt_seq));
        if (sess.workbench_world_ref) {
            common_detail::PutField(sobj, "workbench_world_ref", sess.workbench_world_ref->ToValue());
        }
        if (sess.adopted_release) sobj.emplace_back("adopted_release",sess.adopted_release->ToValue());
        if (sess.workbench_release_ref) {
            common_detail::PutField(sobj, "workbench_release_ref", sess.workbench_release_ref->ToValue());
        }

        Value::Array cat_arr, rt_arr, f_arr, r_arr, e_arr;
        for (const auto& [_, c] : sess.categories) cat_arr.push_back(c.ToValue());
        for (const auto& [_, rt_spec] : sess.relation_types) rt_arr.push_back(rt_spec.ToValue());
        for (const auto& [_, f] : sess.field_defs) f_arr.push_back(f.ToValue());
        for (const auto& rs : sess.rules) if (rs.engine_kind!="package") r_arr.push_back(rs.ToValue());
        for (const auto& [eid, lab] : sess.entity_labels) e_arr.push_back(lab.ToValue(eid.value));

        common_detail::PutField(sobj, "categories", Value{std::move(cat_arr)});
        common_detail::PutField(sobj, "relation_types", Value{std::move(rt_arr)});
        common_detail::PutField(sobj, "field_defs", Value{std::move(f_arr)});
        common_detail::PutField(sobj, "rules", Value{std::move(r_arr)});
        if (!sess.action_terms.empty()) sobj.emplace_back("action_terms",sess.SaveActionTerms());
        if (!sess.event_audits.empty()) {
            Value::Array history;
            history.reserve(sess.event_audits.size());
            for (const auto& [_,event]:sess.event_audits) history.push_back(event.Describe(true));
            sobj.emplace_back("causal_history",Value(std::move(history)));
        }
        if (sess.native_extensions) sess.native_extensions->Write(sobj);
        blueprint_play::Save(sess,sobj);
        sess.player_history.Save(sobj);
        if (sess.rule_bridge) sess.rule_bridge->SaveSemantics(sobj);
        if (std::holds_alternative<Value::Object>(sess.authored_opening.data))
            sobj.emplace_back("authored_opening",sess.authored_opening);
        common_detail::PutField(sobj, "entity_labels", Value{std::move(e_arr)});

        if (sess.rule_bridge) {
            std::lock_guard<std::mutex> lk(sess.rule_bridge->mtx);
            Value::Object pp;
            for (const auto& [pk, pv] : sess.rule_bridge->policy_params) {
                common_detail::PutField(pp, pk, MakeDecimalI64(pv));
            }
            common_detail::PutField(sobj, "policy_params", common_detail::MakeObject(std::move(pp)));
        }
        if (sess.subsystems) {
            common_detail::PutField(sobj, "subsystems", sess.subsystems->SerializeCognitionPersistence());
            if (!sess.applications.empty() || !sess.subscription_owners.empty() || (sess.subsystems && sess.subsystems->delivery.NextPosition()>1))
                sobj.emplace_back("access",sess.AccessState());
        }

        Value::Array ck_arr;
        Value::Object history_versions;
        std::set<std::string> identities;
        const auto ck_dir = hw_dir / (safe_key + "_ckpts");
        if (!sess.checkpoints.empty()) std::filesystem::create_directories(ck_dir, ec);
        for (const auto& ck : sess.checkpoints) {
            const std::string ck_file = SanitizeId(ck.checkpoint_id) + ".wlc1";
            if (!ck.archive) {
                const auto cwr = core::WriteFileAtomically(
                    (ck_dir / ck_file).string(),
                    [&](std::ostream& os) {
                        os.write(reinterpret_cast<const char*>(ck.wlc1_bytes.data()),
                                 static_cast<std::streamsize>(ck.wlc1_bytes.size()));
                        return os.good();
                    },
                    ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
                if (cwr.error_code != ErrorCode::SUCCESS || !cwr.replaced) {
                    if (err_out) *err_out = "failed to write saved checkpoint " + ck_file;
                    return false;
                }
            } else if (dir!=config_.data_dir) {
                if (err_out) *err_out="归档存档需要保存在所属实例的数据目录";
                return false;
            }
            Value::Object co;
            common_detail::PutField(co, "checkpoint_id", Value{ck.checkpoint_id});
            co.emplace_back("action_terms",ck.action_terms);
            if (ck.definition) {
                if (identities.insert(ck.definition_id).second)
                    history_versions.emplace_back(ck.definition_id,*ck.definition);
                co.emplace_back("definition_id",Value(ck.definition_id));
            }
            if (ck.release) co.emplace_back("release",ck.release->ToValue());
            if (std::holds_alternative<Value::Object>(ck.cognition.data)) co.emplace_back("cognition",ck.cognition);
            if (!ck.role_activity.empty())
                co.emplace_back("role_activity",Value(Value::Object(ck.role_activity.begin(),ck.role_activity.end())));
            co.emplace_back("clock_phase",MakeDecimalU64(ck.tick_phase));
            Value::Array turns,seats;
            for (const auto& [id,role]:ck.turns)
                turns.emplace_back(Value::Object{{"actor",MakeDecimalU64(id)},{"role",Value(role)}});
            for (const auto& [seat,role]:ck.seats)
                seats.emplace_back(Value::Object{{"subject",Value(seat.first)},{"companion",Value(seat.second)},{"role",Value(role)}});
            if (!turns.empty()) co.emplace_back("turns",Value(std::move(turns)));
            if (!seats.empty()) co.emplace_back("seats",Value(std::move(seats)));
            common_detail::PutField(co, "label", Value{ck.label});
            common_detail::PutField(co, "revision", MakeDecimalU64(ck.revision));
            common_detail::PutField(co, "world_time", MakeDecimalI64(ck.world_time));
            common_detail::PutField(co, "content_sha256", Value{ck.content_sha256});
            co.emplace_back("storage_revision",MakeDecimalU64(ck.storage_revision));
            if (ck.archive) co.emplace_back("archive_id",Value(ck.archive->checkpoint_id));
            else common_detail::PutField(co, "wlc1_file", Value{(safe_key + "_ckpts/" + ck_file)});
            ck_arr.push_back(common_detail::MakeObject(std::move(co)));
        }
        common_detail::PutField(sobj, "checkpoints", Value{std::move(ck_arr)});
        if (!history_versions.empty()) sobj.emplace_back("checkpoint_definitions",Value(std::move(history_versions)));
        sess_arr.push_back(common_detail::MakeObject(std::move(sobj)));
    }

    Value::Array pdir_arr;
    for (const auto& [tok, rl] : principal_directory_) {
        Value::Object po;
        common_detail::PutField(po, "binding", Value{tok});
        common_detail::PutField(po, "role", Value{rl.first});
        common_detail::PutField(po, "label", Value{rl.second});
        pdir_arr.push_back(common_detail::MakeObject(std::move(po)));
    }

    Value::Object manifest;
    common_detail::PutField(manifest, "next_world_num", MakeDecimalU64(next_world_num_));
    common_detail::PutField(manifest, "principals", Value{std::move(pdir_arr)});
    common_detail::PutField(manifest, "worlds", Value{std::move(sess_arr)});
    {
        std::lock_guard planning(planning_mutex_);
        Value::Array offers;
        for (const auto& [_,item]:authoring_offers_)
            offers.emplace_back(Value::Object{{"provider",item.provider.ToValue()},{"summary",item.summary},{"definition",item.definition},{"rehearsals",item.rehearsals},{"assessment",item.assessment},{"preconditions",item.preconditions}});
        if (!offers.empty()) manifest.emplace_back("offers",Value(std::move(offers)));
        if (!creation_parts_.empty()) {
            Value::Array parts;
            for (const auto& [_,item]:creation_parts_) parts.push_back(item);
            manifest.emplace_back("creation_parts",Value(std::move(parts)));
        }
        if (!authoring_briefs_.empty()) {
            Value::Array briefs;
            for (const auto& [_,brief]:authoring_briefs_) briefs.push_back(brief);
            manifest.emplace_back("briefs",Value(std::move(briefs)));
        }
    }
    if (!op_detail::WriteJsonFileAtomically(
            (hw_dir / "manifest.json").string(),
            common_detail::MakeObject(std::move(manifest)))) {
        if (err_out) *err_out = "failed to write hosted_worlds/manifest.json";
        return false;
    }
    return true;
}

bool WorldLoomHostApp::LoadAllFromDirectory(const std::filesystem::path& dir, std::string* err_out) {
    std::lock_guard storage(storage_mutex_);
    if (dir.empty()) {
        if (err_out) *err_out = "data_dir is empty";
        return false;
    }
    const std::string dir_str = dir.string();
    std::error_code ec;
    if (std::filesystem::is_regular_file(dir / "extensions.json", ec)) {
        if (!ext_wb_.LoadFromDirectory(dir_str)) {
            if (err_out) *err_out = "failed to reload AuthoringWorkbench / AgentExtension state";
            return false;
        }
    } else if (std::filesystem::is_regular_file(dir / "workbench.json", ec)) {
        if (!wb_.LoadFromDirectory(dir_str)) {
            if (err_out) *err_out = "failed to reload AuthoringWorkbench state";
            return false;
        }
    }
    if (std::filesystem::is_regular_file(dir / "adoption_policies.json", ec)) {
        if (!wb_.Policies().LoadFromDirectory(dir_str)) {
            if (err_out) *err_out = "failed to reload AdoptionPolicyService";
            return false;
        }
    }
    if (std::filesystem::is_regular_file(dir / "auth_state.json", ec)) {
        if (!wb_.Authorization().LoadFromFile((dir / "auth_state.json").string())) { if (err_out) *err_out = "Invalid saved authorization"; return false; }
    }
    if (std::filesystem::is_regular_file(dir / "budgets.json", ec)) {
        if (!wb_.Budgets().LoadFromFile((dir / "budgets.json").string())) { if (err_out) *err_out = "Invalid saved budgets"; return false; }
    }
    std::lock_guard<std::mutex> world_lock(worlds_mutex_);
    ClosePlayAgentsLocked();
    for (auto& [_, session] : worlds_)
        if (session.durable_store && session.durable_store->WaitForBoundaries(err_out) != ErrorCode::SUCCESS) return false;
    if (std::filesystem::is_regular_file(dir / "audit_ledger.bin", ec)) {
        std::ifstream ain(dir / "audit_ledger.bin", std::ios::binary);
        if (!ain.is_open()) { if (err_out) *err_out = "Cannot open audit ledger"; return false; }
        const std::string raw((std::istreambuf_iterator<char>(ain)), std::istreambuf_iterator<char>());
        if (ain.bad() || raw.size() % sizeof(observability::AuditLogEntryPOD) != 0) {
            if (err_out) *err_out = "Incomplete audit ledger";
            return false;
        }
        std::vector<observability::AuditLogEntryPOD> entries(raw.size() / sizeof(observability::AuditLogEntryPOD));
        if (!entries.empty()) std::memcpy(entries.data(), raw.data(), raw.size());
        if (!ext_wb_.RestoreAudit(std::move(entries))) {
            if (err_out) *err_out = "Saved audit chain failed integrity verification";
            return false;
        }
    }
    ext_wb_.Retention().ConfigureDiskBacking(dir / "archives", dir / "archives" / "index.json");
    if (!ext_wb_.Retention().LoadDiskIndex(err_out)) return false;

    const auto hw_dir = dir / "hosted_worlds";
    const auto manifest_path = hw_dir / "manifest.json";
    if (!std::filesystem::is_regular_file(manifest_path, ec)) {
        EnsureDefaultPrincipalsLocked();
        return true;
    }

    Value manifest;
    if (!op_detail::ReadJsonFile(manifest_path.string(), manifest)) {
        if (err_out) *err_out = "failed to read hosted_worlds/manifest.json";
        return false;
    }
    if (const auto* adoption = Member(manifest, "pending_adoption")) {
        std::string key;
        if (!common_detail::ReadString(*adoption, "world_key", key) ||
            !authoring::RecoverAdoption(dir, manifest, dir / "worlds" / SanitizeId(key) / "checkpoint.wlc1", wb_)) {
            if (err_out) *err_out = "failed to recover pending world edits";
            return false;
        }
    }

    auto read_bytes = [](const std::filesystem::path& p, std::vector<u8>& out) -> bool {
        std::ifstream in(p, std::ios::binary);
        if (!in.is_open()) return false;
        const std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        out.assign(reinterpret_cast<const u8*>(s.data()), reinterpret_cast<const u8*>(s.data()) + s.size());
        return true;
    };

    std::map<std::string, HostedWorldSession> loaded_worlds, unloaded;
    decltype(unavailable_) unavailable;
    std::map<std::string,Value> parts;
    if (const auto* data=Member(manifest,"creation_parts")) {
        const auto* rows=std::get_if<Value::Array>(&data->data);
        if (!rows || rows->size()>512) return false;
        for (const auto& item:*rows) {
            std::string id;
            if (!creation::ReadPart(item,config_.authority,id) || !parts.emplace(id,item).second) {
                if (err_out) *err_out="Invalid creation contribution";
                return false;
            }
        }
    }
    std::map<std::string,AuthoringOffer> offers;
    if (const auto* data=Member(manifest,"offers")) {
        const auto* rows=std::get_if<Value::Array>(&data->data);
        if (!rows || rows->size()>64) return false;
        for (const auto& row:*rows) {
            CommonPrincipalRef provider;
            const auto* summary=Member(row,"summary");
            const auto* proposal=Member(row,"definition");
            const auto* source=summary ? Member(*summary,"source") : nullptr;
            std::string id;
            if (!common_detail::ReadStruct(row,"provider",provider) || provider.authority!=config_.authority ||
                !summary || !proposal || !source || !common_detail::ReadString(*summary,"offer_id",id) || id.empty() ||
                !offers.emplace(id,AuthoringOffer{provider,*summary,*proposal,*source,
                    Member(row,"rehearsals")?*Member(row,"rehearsals"):Value(Value::Array{}),
                    Member(row,"assessment")?*Member(row,"assessment"):Value{},
                    Member(row,"preconditions")?*Member(row,"preconditions"):Value{}}).second) return false;
        }
    }
    std::map<std::string,Value> briefs;
    if (const auto* data=Member(manifest,"briefs")) {
        const auto* rows=std::get_if<Value::Array>(&data->data);
        if (!rows) return false;
        for (const auto& item:*rows) {
            std::string id,owner,delegate,offer;
            u64 revision{};
            const auto* source=Member(item,"source");
            const auto* messages=Member(item,"messages");
            if (!common_detail::ReadString(item,"brief_id",id) || id.empty() ||
                !common_detail::ReadString(item,"owner",owner) || owner.empty() ||
                !common_detail::ReadString(item,"assignee",delegate) || delegate.empty() ||
                !sub_detail::ReadU64Json(item,"revision",revision) || !revision ||
                !source || !std::holds_alternative<Value::Object>(source->data) ||
                !messages || !std::holds_alternative<Value::Array>(messages->data) ||
                (common_detail::ReadString(item,"offer_id",offer) && !offer.empty() && !offers.contains(offer)) ||
                !briefs.emplace(id,item).second) return false;
        }
    }
    std::uint64_t next_wn = 1;
    (void)ReadU64Any(manifest, "next_world_num", next_wn);

    std::map<std::string, std::pair<std::string, std::string>> loaded_pdir;
    if (const auto* pa = Member(manifest, "principals")) {
        if (const auto* arr = std::get_if<Value::Array>(&pa->data)) {
            for (const auto& item : *arr) {
                std::string tok, role, label;
                if (!common_detail::ReadString(item,"binding",tok)) {
                    std::string previous;
                    if (common_detail::ReadString(item,"token",previous))
                        tok=wb_.Authorization().CredentialBinding(previous);
                }
                if (!tok.empty()) {
                    (void)common_detail::ReadString(item, "role", role);
                    (void)common_detail::ReadString(item, "label", label);
                    loaded_pdir[tok] = {role, label};
                }
            }
        }
    }

    const Value* w_arr_val = Member(manifest, "worlds");
    const auto* w_arr = (w_arr_val != nullptr) ? std::get_if<Value::Array>(&w_arr_val->data) : nullptr;
    if (w_arr != nullptr) {
        for (const auto& item : *w_arr) {
            HostedWorldSession sess;
            std::string wlc1_rel;
            if (!common_detail::ReadString(item, "world_key", sess.world_key) ||
                !common_detail::ReadString(item, "world_id", sess.world_id) ||
                !common_detail::ReadString(item, "branch_id", sess.branch_id) ||
                !common_detail::ReadString(item, "template_id", sess.template_id) ||
                sess.world_key!=sess.world_id+"@"+sess.branch_id || loaded_worlds.contains(sess.world_key) ||
                unloaded.contains(sess.world_key) || unavailable.contains(sess.world_key)) {
                if (err_out) *err_out = "corrupt hosted_worlds manifest entry";
                return false;
            }
            (void)common_detail::ReadString(item,"wlc1_file",wlc1_rel);
            (void)common_detail::ReadString(item,"clock_error",sess.clock_error);
            (void)common_detail::ReadString(item, "package_id", sess.package_id);
            (void)common_detail::ReadString(item, "package_content_id", sess.package_content_id);
            if (const auto* pins = Member(item, "dependency_lock")) {
                const auto* rows = std::get_if<Value::Object>(&pins->data);
                if (!rows) { if (err_out) *err_out = "Invalid saved dependency lock"; return false; }
                sess.dependency_lock.emplace();
                for (const auto& [id, val] : *rows) {
                    const auto* hash = std::get_if<std::string>(&val.data);
                    if (!hash || hash->empty()) { if (err_out) *err_out = "Invalid saved dependency content"; return false; }
                    sess.dependency_lock->emplace(id, *hash);
                }
            }
            if (const auto* ppv = Member(item, "package_params")) sess.package_params = *ppv;
            (void)common_detail::ReadString(item, "parent_branch", sess.parent_branch);
            (void)common_detail::ReadString(item,"fork_definition",sess.fork_definition);
            for (auto* records:{&sess.connections,&sess.exchange_operations}) {
                const auto* values=Member(item,records==&sess.connections ? "connections" : "exchange_operations");
                if (!values) continue;
                const auto* entries=std::get_if<Value::Object>(&values->data);
                if (!entries) return false;
                for (const auto& [name,record]:*entries) {
                    if (name.empty() || !std::holds_alternative<Value::Object>(record.data) ||
                        !records->emplace(name,record).second) return false;
                }
            }
            (void)common_detail::ReadString(item, "domain", sess.domain);
            (void)common_detail::ReadString(item, "domain_label", sess.domain_label);
            (void)common_detail::ReadString(item, "title", sess.title);
            (void)common_detail::ReadString(item, "summary", sess.summary);
            (void)ReadU64Any(item, "numeric_world_id", sess.numeric_world_id);
            if (sess.numeric_world_id==UINT64_MAX) {
                if (err_out) *err_out="无法分配下一个世界编号";
                return false;
            }
            next_wn=std::max(next_wn,sess.numeric_world_id+std::uint64_t{1});
            (void)ReadU64Any(item, "numeric_branch_id", sess.numeric_branch_id);
            (void)ReadU64Any(item, "next_branch_seq", sess.next_branch_seq);
            (void)ReadU64Any(item, "next_action_req_seq", sess.next_action_req_seq);
            (void)common_detail::ReadBool(item,"suspended",sess.execution_suspended);
            (void)ReadU64Any(item,"clock_phase",sess.world_tick_phase);
            (void)ReadU64Any(item, "next_ckpt_seq", sess.next_ckpt_seq);
            (void)common_detail::ReadOptStruct(item, "workbench_world_ref", sess.workbench_world_ref);
            (void)common_detail::ReadOptStruct(item, "workbench_release_ref", sess.workbench_release_ref);
            if (!common_detail::ReadOptStruct(item,"adopted_release",sess.adopted_release)) return false;

            if (const auto* opening=Member(item,"authored_opening")) sess.authored_opening=*opening;
            sess.categories = DefaultCategories();
            sess.relation_types = DefaultRelationTypes();
            if (const Value* c_val = Member(item, "categories")) {
                if (const auto* c_arr = std::get_if<Value::Array>(&c_val->data)) {
                    sess.categories.clear();
                    for (const auto& cv : *c_arr) {
                        HostCategorySpec cs;
                        if (HostCategorySpec::FromValue(cv, cs)) sess.categories.insert_or_assign(cs.id, std::move(cs));
                    }
                }
            }
            if (const Value* rt_val = Member(item, "relation_types")) {
                if (const auto* rt_arr = std::get_if<Value::Array>(&rt_val->data)) {
                    sess.relation_types.clear();
                    for (const auto& rtv : *rt_arr) {
                        HostRelationTypeSpec rts;
                        if (HostRelationTypeSpec::FromValue(rtv, rts)) sess.relation_types.insert_or_assign(rts.type_id, std::move(rts));
                    }
                }
            }
            if (const auto* events=Member(item,"causal_history")) {
                const auto* history=std::get_if<Value::Array>(&events->data);
                if (!history) {
                    if (err_out) *err_out="实例演化记录需要列表 "+sess.world_key;
                    return false;
                }
                for (const auto& row:*history) {
                    HostEventAuditRecord event;
                    if (!HostEventAuditRecord::Read(row,event) ||
                        !sess.event_audits.emplace(event.revision,std::move(event)).second) {
                        if (err_out) *err_out="无法恢复实例演化记录 "+sess.world_key;
                        return false;
                    }
                }
            }
            if (const Value* f_val = Member(item, "field_defs")) {
                if (const auto* f_arr = std::get_if<Value::Array>(&f_val->data)) {
                    for (const auto& fv : *f_arr) {
                        HostFieldSchemaSpec fs;
                        if (!HostFieldSchemaSpec::FromValue(fv,fs) || !sess.field_defs.emplace(fs.field_id,std::move(fs)).second) {
                            if (err_out) *err_out="无法恢复属性定义 "+sess.world_key;
                            return false;
                        }
                    }
                }
            }
            std::string extension_error;
            if (!package_loader_.Extensions()->Resolve(item,sess.native_extensions,extension_error)) {
                unavailable.emplace(sess.world_key,std::make_pair(item,std::move(extension_error)));
                continue;
            }
            const package::native::Scope native_scope(sess.native_extensions);
            if (const Value* r_val = Member(item, "rules")) {
                const auto* r_arr=std::get_if<Value::Array>(&r_val->data);
                if (!r_arr) {
                    if (err_out) *err_out="存档中的法则列表无效 "+sess.world_key;
                    return false;
                }
                sess.rules.clear();
                for (const auto& rv : *r_arr) {
                    HostRuleSpec rs;
                    if (!HostRuleSpec::FromValue(rv,rs)) {
                        if (err_out) *err_out="无法恢复法则或锁定的模型版本 "+sess.world_key;
                        return false;
                    }
                    sess.rules.push_back(std::move(rs));
                }
            }
            if (const Value* e_val = Member(item, "entity_labels")) {
                if (const auto* e_arr = std::get_if<Value::Array>(&e_val->data)) {
                    for (const auto& ev : *e_arr) {
                        u64 id_num = 0;
                        HostEntityLabelSpec elab;
                        if (HostEntityLabelSpec::FromValue(ev, id_num, elab)) {
                            sess.entity_labels.insert_or_assign(PersistentIdentity{id_num}, std::move(elab));
                        }
                    }
                }
            }

            sess.rule_bridge = std::make_shared<HostRuleRuntimeBridge>();
            std::string contract_error;
            if (!sess.rule_bridge->LoadSemantics(item,contract_error)) {
                if (err_out) *err_out=contract_error;
                return false;
            }
            if (const Value* pp_val = Member(item, "policy_params")) {
                if (const auto* pp_obj = std::get_if<Value::Object>(&pp_val->data)) {
                    for (const auto& [pk, pv] : *pp_obj) {
                        std::int64_t iv = 0;
                        if (sub_detail::ReadI64Json(Value(Value::Object{{"v", pv}}), "v", iv)) {
                            sess.rule_bridge->policy_params[pk] = iv;
                        }
                    }
                }
            }

            sess.subsystems = std::make_unique<HostWorldDomainSubsystems>();
            if (const Value* sub_val = Member(item, "subsystems")) {
                if (!sess.subsystems->RestoreCognitionPersistence(*sub_val)) {
                    if (err_out) *err_out="无法恢复角色的认知与经历 "+sess.world_key;
                    return false;
                }
                if (const auto* control=Member(*sub_val,"control");control &&
                    !sess.subsystems->control_handoff.RestoreFromValue(*control)) {
                    if (err_out) *err_out="控制绑定记录与当前实例不符 "+sess.world_key;
                    return false;
                }
            }

            std::map<std::string,std::shared_ptr<const Value>> versions;
            if (const auto* data=Member(item,"checkpoint_definitions")) {
                const auto* entries=std::get_if<Value::Object>(&data->data);
                if (!entries) return false;
                for (const auto& [identity,definition]:*entries) {
                    if (identity.empty() || authoring::DefinitionId(definition)!=identity ||
                        !versions.emplace(identity,std::make_shared<const Value>(definition)).second) {
                        if (err_out) *err_out="存档的世界定义内容不符 "+sess.world_key;
                        return false;
                    }
                }
            }
            if (const Value* ck_val = Member(item, "checkpoints")) {
                if (const auto* ck_arr = std::get_if<Value::Array>(&ck_val->data)) {
                    for (const auto& cv : *ck_arr) {
                        HostSavedCheckpoint ck;
                        std::string ck_file;
                        std::int64_t wt = 0;
                        if (!common_detail::ReadString(cv,"checkpoint_id",ck.checkpoint_id) ||
                            ck.checkpoint_id.empty() || ck.checkpoint_id!=SanitizeId(ck.checkpoint_id)) {
                            if (err_out) *err_out="存档标识无效 "+sess.world_key;
                            return false;
                        }
                        (void)ReadU64Any(cv,"storage_revision",ck.storage_revision);
                        if (Member(cv,"archive_id")) {
                            std::string archive_id;
                            const auto& records=ext_wb_.Retention().DiskArchives();
                            if (!common_detail::ReadString(cv,"archive_id",archive_id) || !records.contains(archive_id)) {
                                if (err_out) *err_out="读取不到归档索引 "+ck.checkpoint_id;
                                return false;
                            }
                            ck.archive=records.at(archive_id);
                        } else if (!common_detail::ReadString(cv, "wlc1_file", ck_file) ||
                            ck_file!=SanitizeId(sess.world_key)+"_ckpts/"+ck.checkpoint_id+".wlc1" ||
                            !read_bytes(hw_dir / ck_file, ck.wlc1_bytes)) {
                            if (err_out) *err_out="读取不到实例存档 "+ck.checkpoint_id;
                            return false;
                        }
                        {
                            (void)common_detail::ReadString(cv, "label", ck.label);
                            (void)ReadU64Any(cv, "revision", ck.revision);
                            if (ReadInt64(cv, "world_time", wt)) ck.world_time = wt;
                            (void)common_detail::ReadString(cv, "content_sha256", ck.content_sha256);
                            if (const auto* terms=Member(cv,"action_terms")) ck.action_terms=*terms;
                            if (Member(cv,"definition_id")) {
                                if (!common_detail::ReadString(cv,"definition_id",ck.definition_id) || !versions.contains(ck.definition_id)) {
                                    if (err_out) *err_out="读取不到存档定义 "+ck.checkpoint_id;
                                    return false;
                                }
                                ck.definition=versions.at(ck.definition_id);
                            }
                            if (const auto* release=Member(cv,"release");release &&
                                !CommonVersionRef::FromValue(*release,ck.release.emplace())) return false;
                            if (const auto* memory=Member(cv,"cognition")) ck.cognition=*memory;
                            if (const auto* roles=Member(cv,"role_activity")) {
                                const auto* activity=std::get_if<Value::Object>(&roles->data);
                                if (!activity) return false;
                                ck.role_activity.insert(activity->begin(),activity->end());
                            }
                            (void)ReadU64Any(cv,"clock_phase",ck.tick_phase);
                            const auto read_participants=[&](const char* field,bool turn) {
                                const auto* raw=Member(cv,field);
                                if (!raw) return true;
                                const auto* values=std::get_if<Value::Array>(&raw->data);
                                if (!values) return false;
                                for (const auto& record:*values) {
                                    std::string role;
                                    if (!common_detail::ReadString(record,"role",role) || role.empty()) return false;
                                    if (turn) {
                                        u64 actor{};
                                        if (!ReadU64Any(record,"actor",actor) || !actor || !ck.turns.emplace(actor,role).second) return false;
                                    } else {
                                        RuntimeWorld::Seat seat;
                                        if (!common_detail::ReadString(record,"subject",seat.first) ||
                                            !common_detail::ReadBool(record,"companion",seat.second) ||
                                            !ck.seats.emplace(seat,role).second) return false;
                                    }
                                }
                                return true;
                            };
                            if (!read_participants("seats",false) || !read_participants("turns",true)) {
                                if (err_out) *err_out="读取不到存档的角色信息 "+ck.checkpoint_id;
                                return false;
                            }
                            if (ck.archive && (ck.archive->raw_wlc1_sha256!=ck.content_sha256 ||
                                ck.archive->world_revision!=ck.revision || ck.archive->world_time!=ck.world_time)) {
                                if (err_out) *err_out="归档边界不匹配 "+ck.checkpoint_id;
                                return false;
                            }
                            sess.checkpoints.push_back(std::move(ck));
                        }
                    }
                }
            }

            if (!sess.player_history.Restore(item)) {
                if (err_out) *err_out=sess.world_key+" 的玩家委托或行动回执不可读";
                return false;
            }
            if (const auto* record=Member(item,"unloaded")) {
                auto& state=sess.stored.emplace();
                state.directory=dir/"worlds"/SanitizeId(sess.world_key);
                if (!common_detail::ReadString(*record,"stage",state.stage) ||
                    (state.stage!="unloaded" && state.stage!="archived") ||
                    !ReadU64Any(*record,"revision",state.revision) || !ReadInt64(*record,"time",state.time) ||
                    !ReadU64Any(*record,"entity_count",state.entities) ||
                    !std::filesystem::is_regular_file(state.directory/"checkpoint.wlc1",ec)) {
                    if (err_out) *err_out=sess.world_key+" 的存储边界不可用";
                    return false;
                }
                sess.execution_suspended=true;
                sess.player_history.Reconcile(state.revision);
                if (const auto* access=Member(item,"access");access && !sess.ReadAccessState(*access)) {
                    if (err_out) *err_out=sess.world_key+" 的应用配置或投递状态不可用";
                    return false;
                }
                if (sess.package_id.empty()) {
                    std::string reason;
                    if (const auto* terms=Member(item,"action_terms");terms && !sess.ReadActionTerms(*terms)) {
                        if (err_out) *err_out=sess.world_key+" 的持续行动约定不可用";
                        return false;
                    }
                    if (!blueprint_play::Restore(sess,item,reason)) {
                        if (err_out) *err_out=sess.world_key+" "+reason;
                        return false;
                    }
                }
                unloaded.emplace(sess.world_key,std::move(sess));
                continue;
            }
            WorldCheckpoint cp;
            std::vector<WorldWalDeltaRecord> wal_tail_deltas;
            bool recovered_from_durable = false;
            const auto durable_dir = dir / "worlds" / SanitizeId(sess.world_key);
            if (std::filesystem::is_regular_file(durable_dir / "checkpoint.wlc1", ec)) {
                auto store = std::make_unique<WorldDurableStore>();
                std::string derr;
                WorldDurableRecoveryReport rep;
                if (store->Open(durable_dir, &derr) != ErrorCode::SUCCESS ||
                    store->Recover(cp, wal_tail_deltas, &rep, &derr) != ErrorCode::SUCCESS || !rep.has_checkpoint) {
                    if (err_out) *err_out = "Failed to recover " + sess.world_key + ": " + derr;
                    return false;
                }
                recovered_from_durable = true;
                sess.durable_store = std::move(store);
            }
            if (!recovered_from_durable) {
                std::vector<u8> wlc1_bytes;
                if (wlc1_rel.empty() || wlc1_rel!=SanitizeId(sess.world_key)+".wlc1" || !read_bytes(hw_dir / wlc1_rel, wlc1_bytes)) {
                    if (err_out) *err_out = "missing binary checkpoint file: " + wlc1_rel;
                    return false;
                }
                std::string dec_err;
                if (WorldCheckpointCodec::Decode(wlc1_bytes, &cp, &dec_err) != ErrorCode::SUCCESS) {
                    if (err_out) *err_out = "corrupt WLC1 checkpoint " + wlc1_rel + ": " + dec_err;
                    return false;
                }
            }

            if (!sess.package_id.empty()) {
                std::string rerr;
                if (!RestorePackageInstance(package_loader_, sess, cp, rerr)) {
                    if (err_out) *err_out = "failed restoring package checkpoint for " + sess.world_key + ": " + rerr;
                    return false;
                }
                if (!wal_tail_deltas.empty()) {
                    std::string replay_err;
                    if (WorldDurableStore::ReplayDeltasOntoRuntime(*sess.ActiveRuntime(), wal_tail_deltas, &replay_err) != ErrorCode::SUCCESS) {
                        if (err_out) *err_out = "failed replaying WAL1 deltas for " + sess.world_key + ": " + replay_err;
                        return false;
                    }
                    if (sess.projection) sess.projection->SyncFromSnapshot(sess.ActiveRuntime()->Snapshot());
                }
            } else {
                SyncSessionBridgeLocked(sess);
                if (const auto* terms=Member(item,"action_terms");terms && !sess.ReadActionTerms(*terms)) {
                    if (err_out) *err_out=sess.world_key+" 的进行中行动约定不可读";
                    return false;
                }
                std::string rest_err;
                if (!authoring::InstallRuntime(package_loader_,sess,cp,rest_err)) {
                    if (err_out) *err_out = "failed to restore WorldRuntime for " + sess.world_key + ": " + rest_err;
                    return false;
                }
                if (!wal_tail_deltas.empty()) {
                    if (WorldDurableStore::ReplayDeltasOntoRuntime(*sess.runtime, wal_tail_deltas, err_out) != ErrorCode::SUCCESS) return false;
                    sess.ReleaseFinishedTerms();
                }
            }

            if (!cp.receipts.empty()) sess.next_action_req_seq = (std::max)(sess.next_action_req_seq, cp.receipts.rbegin()->first + 1);
            if (!sess.durable_store) {
                OpenDurableStoreLocked(sess);
            }
            auto* active_rt = sess.ActiveRuntime();
            if (const auto* access=Member(item,"access");access && !sess.ReadAccessState(*access)) {
                if (err_out) *err_out=sess.world_key+" 的应用绑定或订阅游标不可读";
                return false;
            }
            sess.subsystems->delivery.BindWorldRuntime(active_rt,{},0,true);
            if (sess.UsesRoleActions()) {
                std::string play_error;
                if (!blueprint_play::Restore(sess,item,play_error)) {
                    if (err_out) *err_out = sess.world_key + " " + play_error;
                    return false;
                }
            }
            if (sess.runtime) SyncSessionBridgeLocked(sess);
            if (const auto* live=sess.ActiveRuntime()) {
                sess.player_history.Reconcile(live->GetRevision());
                if (sess.subsystems) sess.subsystems->control_handoff.AdvanceBoundary(live->GetRevision());
                sess.event_audits.erase(sess.event_audits.upper_bound(live->GetRevision()),sess.event_audits.end());
            }
            loaded_worlds.emplace(sess.world_key, std::move(sess));
        }
    }

    if (!RecoverPortalDecision(dir, loaded_worlds, manifest, unavailable, err_out)) {
        if (err_out && err_out->empty()) *err_out = "Cannot recover the joint portal decision";
        return false;
    }
    if (!loaded_pdir.empty()) {
        principal_directory_ = std::move(loaded_pdir);
        bootstrap_author_token_.clear();
        bootstrap_reviewer_token_.clear();
        bootstrap_agent_token_.clear();
        bootstrap_observer_token_.clear();
    }
    EnsureDefaultPrincipalsLocked();
    trials_.clear();
    for (auto& [_,session]:worlds_) UnbindRuntimeLocked(session);
    query_pages_.reset();
    worlds_ = std::move(loaded_worlds);
    unloaded_=std::move(unloaded);
    unavailable_=std::move(unavailable);
    unavailable_root_=dir;
    {
        std::lock_guard planning(planning_mutex_);
        for (const auto& [_,flag]:planning_requests_) flag->store(true);
        authoring_offers_=std::move(offers);
        creation_parts_=std::move(parts);
        authoring_briefs_=std::move(briefs);
        planning_briefs_.clear();
    }
    for (auto& [wkey, s] : worlds_) {
        if (auto* rt = s.ActiveRuntime()) {
            if (const auto* pkg = package_loader_.FindPackage(s.package_id, s.package_content_id)) {
                if (!InitializePackagePolicy(wb_.Policies(), config_.authority, s, *pkg)) { if (err_out) *err_out = "Cannot restore package policy"; return false; }
            }
            pagination_svc_.BindWorldRuntime(wkey, rt);
            ext_wb_.Branches().BindLiveWorldRuntime(wkey, rt);
        }
    }
    next_world_num_ = std::max<std::uint64_t>(next_wn, next_world_num_);
    persistence_failed_.store(false);
    return true;
}


} // namespace worldloom::apps
