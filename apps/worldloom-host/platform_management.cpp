#include "studio_access.hpp"
#include "studio_support.hpp"
#include "authoring_schema.hpp"

namespace worldloom::apps {
using namespace studio_detail;

CommonToolResult WorldLoomHostApp::RetainCheckpoint(std::string_view name,const CommonRequestContext& context,
        const CommonPrincipalRef& actor,const Value& input) {
    using authoring_schema::Str;
    const auto reject=[](ServiceErrorCode code,std::string reason) {
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"decide",std::move(reason));
        return result;
    };
    const auto send=[&](Value::Object fields) {
        CommonToolResult result;
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(fields))};
        return result;
    };
    const auto& scope=context.scope;
    const auto id=Str(input,"checkpoint_id");
    if (!scope.instance || !scope.branch || !scope.world || id.empty() || id!=SanitizeId(id))
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择实例、分支和已有的存档");
    const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
    if (!key) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"存档与实例范围不符");
    const bool applying=name=="worldloom_apply_data_retention";
    std::unique_lock disk(storage_mutex_);
    std::unique_lock guard(worlds_mutex_);
    const auto owner=[&]()->HostedWorldSession* {
        if (auto it=worlds_.find(*key);it!=worlds_.end()) return &it->second;
        if (auto it=unloaded_.find(*key);it!=unloaded_.end()) return &it->second;
        return nullptr;
    };
    const auto locate=[&]()->HostSavedCheckpoint* {
        auto* scene=owner();
        if (!scene || !CanAccessHostedWorld(actor,*scene,"retention:manage") ||
            !CanAccessHostedWorld(actor,*scene,"world:checkpoint")) return nullptr;
        for (auto& entry:scene->checkpoints) if (entry.checkpoint_id==id) return &entry;
        return nullptr;
    };
    auto* item=locate();
    if (!item) return reject(ServiceErrorCode::WL_AUTH_DENIED,"无法管理所选实例的存档");
    const auto archive_key="checkpoint-"+authoring::DefinitionId(Value(Value::Array{
        Value(*key),Value(id),Value(item->content_sha256),Value(item->definition_id)}));
    const auto identity=authoring::DefinitionId(Value(Value::Array{Value(archive_key),actor.ToValue(),
        MakeDecimalU64(item->storage_revision),Value(item->archive.has_value())}));
    const auto& indexed=ext_wb_.Retention().DiskArchives();
    const auto index=indexed.find(archive_key);
    const bool already=item->archive && index!=indexed.end() && index->second.online_purged;
    Value::Object plan{{"checkpoint_id",Value(id)},{"content_id",Value(item->content_sha256)},
        {"world_key",Value(*key)},{"plan_id",Value(identity)},{"storage_revision",Value(std::to_string(item->storage_revision))},
        {"source",Value(item->archive?"archive":"online")},{"world_revision",Value(std::to_string(item->revision))},
        {"world_time",MakeDecimalI64(item->world_time)},{"raw_bytes",MakeDecimalU64(item->Size())},
        {"definition_id",Value(item->definition_id)},{"retains",Value(Value::Array{Value("query"),Value("restore"),
            Value("branch"),Value("history"),Value("pending_actions")})}};
    Value::Array blockers;
    if (config_.data_dir.empty()) blockers.emplace_back("实例没有持久存储目录");
    if (owner()->stored && owner()->stored->directory.empty()) blockers.emplace_back("卸载的世界只在内存中");
    if (identity.empty() || item->content_sha256.empty()) blockers.emplace_back("尚未取得存档的内容身份");
    if (index!=indexed.end() && index->second.raw_wlc1_sha256!=item->content_sha256)
        blockers.emplace_back("同一存档的压缩记录与所选内容不符");
    if (persistence_failed_.load()) blockers.emplace_back("实例存储暂时不可用");
    if (!applying) {
        plan.emplace_back("stage",Value(already?"archived":blockers.empty()?"planned":"blocked"));
        plan.emplace_back("blockers",Value(std::move(blockers)));
        plan.emplace_back("online_readable",Value(!item->archive));
        if (item->archive) plan.emplace_back("compressed_bytes",MakeDecimalU64(item->archive->compressed_bytes));
        return send(std::move(plan));
    }
    bool confirm=false;
    u64 expected{};
    if (!common_detail::ReadBool(input,"confirm",confirm) || !confirm || Str(input,"plan_id")!=identity ||
        !sub_detail::ReadU64Json(input,"expected_storage_revision",expected) || expected!=item->storage_revision)
        return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"存档、计划或存储版本已变化，请重新选择");
    if (!blockers.empty()) return reject(ServiceErrorCode::WL_RULE_REJECTED,std::get<std::string>(blockers.front().data));
    auto& retention=ext_wb_.Retention();
    std::string error;
    if (!item->archive) {
        WorldCheckpoint source;
        if (!item->Read(source,error) || source.address!=WorldAddress{owner()->numeric_world_id,owner()->numeric_branch_id})
            return reject(ServiceErrorCode::WL_CONTENT_CONFLICT,"存档内容与选定的实例不一致 "+error);
        DataRetentionAndDisposalService::DiskArchiveEntry record;
        if (index==indexed.end()) {
            if (!retention.ArchiveCheckpointToDisk(archive_key,source,&record,&error))
                return reject(ServiceErrorCode::WL_PERSISTENCE_FAILED,error);
        } else record=index->second;
        if (record.raw_wlc1_sha256!=item->content_sha256 || !retention.VerifyDiskArchive(archive_key,&error))
            return reject(ServiceErrorCode::WL_CONTENT_CONFLICT,"压缩存储与存档内容不同 "+error);
        item->archive=record;
        ++item->storage_revision;
    }
    const auto storage_revision=item->storage_revision;
    const auto world_root=config_.data_dir/"hosted_worlds";
    const auto online=world_root/(SanitizeId(*key)+"_ckpts")/(id+".wlc1");
    // Publish the new storage location before releasing the online file.
    // The storage mutex serializes this with save, unload and cold restore.
    guard.unlock();
    const auto persisted=SaveWithStorageLock(config_.data_dir,&error);
    guard.lock();
    item=locate();
    if (!item || !item->archive || !item->storage_revision ||
        item->storage_revision!=storage_revision || item->archive->checkpoint_id!=archive_key)
        return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"操作期间实例或存储权限已变化");
    if (!persisted) {
        if (!item->wlc1_bytes.empty()) {
            item->archive.reset();
            item->storage_revision=expected;
        }
        return reject(ServiceErrorCode::WL_PERSISTENCE_FAILED,"存档目录写入未完成 "+error);
    }
    std::vector<u8>().swap(item->wlc1_bytes);
    const auto removed=retention.PurgeOnlineCheckpointFiles(archive_key,{online},&error);
    item->archive=retention.DiskArchives().at(archive_key);
    plan.emplace_back("result_storage_revision",Value(std::to_string(item->storage_revision)));
    plan.emplace_back("compressed_bytes",MakeDecimalU64(item->archive->compressed_bytes));
    plan.emplace_back("archive_id",Value(archive_key));
    plan.emplace_back("online_readable",Value(false));
    plan.emplace_back("stage",Value(removed.ok?"archived":"cleanup_pending"));
    if (!removed.ok) plan.emplace_back("reason",Value(error));
    return send(std::move(plan));
}

external::WorldHttpApiResponse WorldLoomHostApp::ManagementCommand(
    std::string_view path, std::string_view query, const Value& doc, const HttpHeaders& headers) {
    if (path=="/api/v1/auth/principals" || path=="/api/v1/auth/grants") {
        CommonPrincipalRef caller;
        int auth_status=401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers,&doc,query,"auth:manage",&caller,&auth_status,&auth_err))
            return ErrorResponse(auth_status,auth_err,auth_status==401?"unauthorized":"forbidden");
        const bool creating=path=="/api/v1/auth/principals";
        using authoring_schema::Str;
        const auto subject=Str(doc,"subject");
        const auto label=Str(doc,"label");
        const auto* role=access::Find(Str(doc,"role"));
        std::vector<std::string> actions;
        u64 expected{};
        if (!role || subject.empty() || subject.size()>96 || subject.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=subject.npos ||
            !ValidUtf8(label,160) || !op_detail::ReadStringArray(doc,"actions",actions) ||
            !sub_detail::ReadU64Json(doc,"expected_revision",expected) || !expected)
            return ErrorResponse(400,"请选择有效的职责、授权内容与修订。主体标识可用字母、数字、点、下划线和短横线。");
        if (Member(doc,"token") || Member(doc,"project_id") || Member(doc,"op"))
            return ErrorResponse(400,"新身份由工作台签发，授权变更按所选范围提交完整权限");
        std::optional<std::string> expiry;
        const auto now=CurrentIso8601Utc();
        if (Member(doc,"expires_at")) {
            expiry=Str(doc,"expires_at");
            if (!access::Expiry(*expiry) || *expiry<=now) return ErrorResponse(400,"到期时刻须为未来的 UTC 时间");
        }
        if (std::any_of(actions.begin(),actions.end(),[&](const auto& name){return !role->policy.actions.contains(name);}))
            return ErrorResponse(400,"所选权限超出职责范围");
        const auto area=Str(doc,"area");
        const auto key=Str(doc,"world_key");
        if ((area!="project" && area!="instance") || (area=="instance")!=!key.empty())
            return ErrorResponse(400,"请选择项目范围或确切的世界实例");
        const CommonPrincipalRef target{config_.authority,subject};
        const auto directory_role="managed/"+role->policy.id;
        auto& auth=wb_.Authorization();
        Value::Object out;
        u64 revision{};
        {
            std::lock_guard guard(worlds_mutex_);
            CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
            if (!key.empty()) {
                if (worlds_.contains(key)) scope=access::Scope(config_.authority,worlds_.at(key));
                else if (unloaded_.contains(key)) scope=access::Scope(config_.authority,unloaded_.at(key));
                else if (actions.empty() && !creating) {
                    const auto held=auth.AccessFor(target,now);
                    const auto it=std::find_if(held.grants.begin(),held.grants.end(),[&](const auto& grant) {
                        return grant.scope_filter.instance && grant.scope_filter.instance->id==key;
                    });
                    if (it==held.grants.end()) return ErrorResponse(409,"授权的实例范围已变化");
                    scope=it->scope_filter;
                } else return ErrorResponse(409,"实例已不存在，请刷新可选范围");
            }
            std::optional<std::pair<std::string,AuthorizationService::RolePolicy>> registration;
            if (creating) {
                if (actions.empty()) return ErrorResponse(400,"请为协作身份授予执行职责所需的权限");
                registration.emplace(GenerateBootstrapToken("member"),role->policy);
            } else {
                const auto member=std::find_if(principal_directory_.begin(),principal_directory_.end(),[&](const auto& row) {
                    CommonPrincipalRef owner;
                    return row.second.first==directory_role && auth.DescribeBinding(row.first,owner) && owner==target;
                });
                if (member==principal_directory_.end()) return ErrorResponse(403,"请选择由当前工作台管理的协作身份");
            }
            if (!auth.ReplacePermissions(caller,target,scope,actions,expiry,expected,now,revision,registration))
                return ErrorResponse(409,revision!=expected?"授权目录已变化，请重新载入后修改":
                    "主体已存在、职责不匹配或授权不可用");
            if (registration) {
                principal_directory_.emplace(auth.CredentialBinding(registration->first),std::pair{directory_role,label.empty()?subject:label});
                out.emplace_back("token",Value(registration->first));
            }
            out.emplace_back("scope",scope.ToValue());
        }
        out.emplace_back("ok",Value(true));
        out.emplace_back("authority_revision",Value(std::to_string(revision)));
        out.emplace_back("principal",target.ToValue());
        return JsonResponse(200,Value(std::move(out)));
    }

    if (path == "/api/v1/budgets") {
        CommonPrincipalRef caller;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "budget:manage", &caller, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string op = "derive_child", budget_id = "studio-root", parent_id = "studio-root", unit = "compute_units";
        (void)common_detail::ReadString(doc, "op", op);
        (void)common_detail::ReadString(doc, "budget_id", budget_id);
        (void)common_detail::ReadString(doc, "parent_id", parent_id);
        (void)common_detail::ReadString(doc, "unit", unit);
        u64 amount = 1000;
        (void)ReadU64Any(doc, "amount", amount);
        (void)ReadU64Any(doc, "limit", amount);

        const CommonResourceRef bref{config_.authority, "budget", budget_id};
        const CommonResourceRef pref{config_.authority, "budget", parent_id};
        CommonServiceError berr;

        if (op == "create_root") {
            if (!wb_.Budgets().CreateRootBudget(
                    bref, CommonResourceRef{config_.authority, "source", "host-quota"}, unit, amount, &berr)) {
                return ErrorResponse(400, berr.reason.empty() ? "create_root failed" : berr.reason);
            }
        } else if (op == "derive_child") {
            std::string mode_s = "PREALLOCATED_SHARE";
            (void)common_detail::ReadString(doc, "mode", mode_s);
            const BudgetDerivationMode bmode = (mode_s == "SHARED_PARENT_QUOTA")
                ? BudgetDerivationMode::SHARED_PARENT_QUOTA
                : (mode_s == "INDEPENDENT" ? BudgetDerivationMode::INDEPENDENT : BudgetDerivationMode::PREALLOCATED_SHARE);
            if (!wb_.Budgets().DeriveChildBudget(bref, pref, bmode, amount, &berr)) {
                return ErrorResponse(400, berr.reason.empty() ? "derive_child failed" : berr.reason);
            }
        } else if (op == "reserve") {
            std::string res_id = "res-" + std::to_string(total_api_requests_.load());
            (void)common_detail::ReadString(doc, "reservation_id", res_id);
            BudgetReservation out_r;
            if (!wb_.Budgets().ReserveBudget(
                    res_id, bref, CommonResourceRef{config_.authority, "operation", res_id},
                    amount, AdmissionShortfallPolicy::REJECT_IMMEDIATELY, res_id, &out_r, &berr)) {
                return ErrorResponse(400, berr.reason.empty() ? "reserve failed" : berr.reason);
            }
        } else if (op == "settle") {
            std::string res_id;
            if (!common_detail::ReadString(doc, "reservation_id", res_id) || res_id.empty()) {
                return ErrorResponse(400, "reservation_id required");
            }
            if (!wb_.Budgets().SettleReservation(
                    res_id, amount, CommonResourceRef{config_.authority, "metering_receipt", "m-" + res_id},
                    "settle-" + res_id, nullptr, &berr)) {
                return ErrorResponse(400, berr.reason.empty() ? "settle failed" : berr.reason);
            }
        } else if (op == "cancel_reservation") {
            std::string res_id;
            if (!common_detail::ReadString(doc, "reservation_id", res_id) || res_id.empty()) {
                return ErrorResponse(400, "reservation_id required");
            }
            (void)wb_.Budgets().CancelReservation(res_id, "cancel-" + res_id, nullptr);
        } else if (op == "adjust_quota") {
            (void)wb_.Budgets().PlanAndApplyQuotaAdjustment(bref, amount, true, "adj-" + std::to_string(total_api_requests_.load()));
        } else {
            return ErrorResponse(400, "unsupported budget op: " + op);
        }

        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "budgets", wb_.Budgets().ToValue());
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/persistence/save") {
        CommonPrincipalRef caller;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:checkpoint", &caller, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string dir_str;
        (void)common_detail::ReadString(doc, "data_dir", dir_str);
        std::filesystem::path target_dir = config_.data_dir;
        if (!dir_str.empty()) {
            const std::filesystem::path requested(dir_str);
            for (const auto& part : requested) {
                if (part == "..") {
                    return ErrorResponse(403, "Path traversal ('..') is forbidden in data_dir", "forbidden");
                }
            }
            if (!config_.data_dir.empty()) {
                std::error_code ec;
                const auto base_canon = std::filesystem::weakly_canonical(config_.data_dir, ec);
                const auto req_canon = std::filesystem::weakly_canonical(requested, ec);
                bool inside = !ec && (req_canon == base_canon);
                if (!ec && !inside) {
                    const auto rel = req_canon.lexically_relative(base_canon);
                    inside = !rel.empty() && !rel.is_absolute();
                    if (inside) {
                        for (const auto& p : rel) if (p == "..") { inside = false; break; }
                    }
                }
                if (!inside) {
                    return ErrorResponse(403, "data_dir must stay within configured host data_dir", "forbidden");
                }
            } else if (!RequireAuthorizedPrincipal(headers, &doc, query, "policy:admin", nullptr, nullptr, nullptr)) {
                return ErrorResponse(403, "Specifying custom data_dir requires 'policy:admin'", "forbidden");
            }
            target_dir = requested;
        }
        std::string serr;
        if (!SaveAllToDirectory(target_dir, &serr)) {
            return ErrorResponse(400, serr);
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "data_dir", Value{target_dir.string()});
        EmitStudioEvent("persistence_saved", common_detail::MakeObject(out));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/persistence/reload") {
        CommonPrincipalRef caller;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:restore", &caller, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string dir_str;
        (void)common_detail::ReadString(doc, "data_dir", dir_str);
        std::filesystem::path target_dir = config_.data_dir;
        if (!dir_str.empty()) {
            const std::filesystem::path requested(dir_str);
            for (const auto& part : requested) {
                if (part == "..") {
                    return ErrorResponse(403, "Path traversal ('..') is forbidden in data_dir", "forbidden");
                }
            }
            if (!config_.data_dir.empty()) {
                std::error_code ec;
                const auto base_canon = std::filesystem::weakly_canonical(config_.data_dir, ec);
                const auto req_canon = std::filesystem::weakly_canonical(requested, ec);
                bool inside = !ec && (req_canon == base_canon);
                if (!ec && !inside) {
                    const auto rel = req_canon.lexically_relative(base_canon);
                    inside = !rel.empty() && !rel.is_absolute();
                    if (inside) {
                        for (const auto& p : rel) if (p == "..") { inside = false; break; }
                    }
                }
                if (!inside) {
                    return ErrorResponse(403, "data_dir must stay within configured host data_dir", "forbidden");
                }
            } else if (!RequireAuthorizedPrincipal(headers, &doc, query, "policy:admin", nullptr, nullptr, nullptr)) {
                return ErrorResponse(403, "Specifying custom data_dir requires 'policy:admin'", "forbidden");
            }
            target_dir = requested;
        }
        std::string lerr;
        if (!LoadAllFromDirectory(target_dir, &lerr)) {
            return ErrorResponse(400, lerr);
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "data_dir", Value{target_dir.string()});
        EmitStudioEvent("persistence_reloaded", common_detail::MakeObject(out));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    return ErrorResponse(404, "unknown API endpoint: " + std::string(path), "not_found");
}

} // namespace worldloom::apps
