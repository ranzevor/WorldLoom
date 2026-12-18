#include "studio_support.hpp"
#include "authoring_source.hpp"
#include "game_archive.hpp"
#include <worldloom/core/operation_progress.hpp>
#include <chrono>
#include <cctype>
#include <algorithm>
#include <map>
#include "playtest_pool.hpp"

namespace worldloom::apps {
namespace {
using namespace studio_detail;

std::string Field(const Value& row,const char* key) {
    std::string value;
    (void)common_detail::ReadString(row,key,value);
    return value;
}

ServiceResult Failure(int status,std::string error,std::string code) {
    return {status,{},std::move(error),std::move(code)};
}

external::WorldHttpApiResponse Respond(const ServiceResult& result) {
    if (result.status==200) return JsonResponse(200,result.body);
    return ErrorResponse(result.status,result.error,result.code);
}

class ExportRuntimes {
    using Path=std::filesystem::path;
    std::map<std::string,Path> binaries_;
    void Include(const Path& file) {
        std::error_code io;
        if (file.empty() || !std::filesystem::is_regular_file(file,io)) return;
        auto extension=file.extension().string();
        std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char ch){
            return static_cast<char>(std::tolower(ch));
        });
        binaries_.insert_or_assign(extension==".exe"?"windows":"linux",file);
    }
public:
    static std::string Current() {
        return package::PackageExecutionPlatform().starts_with("windows-")?"windows":"linux";
    }
    ExportRuntimes(const WorldLoomHostConfig& config,bool web) {
        Include(config.game_runtime);
        Include(config.alternate_game_runtime);
        if (web) Include(config.web_runtime);
    }
    Value Options() const {
        Value::Array options;
        for (const auto& [id,_]:binaries_) options.emplace_back(id);
        if (binaries_.size()==2) options.emplace_back("both");
        return Value(std::move(options));
    }
    static std::string Target(const Value& request) {
        if (!Member(request,"system") || Field(request,"system")=="host") return Current();
        return Field(request,"system");
    }
    bool Select(const Value& request,bool locked,Path& primary,Path& companion,std::string& issue) const {
        const auto target=Target(request);
        if (target!="both" && target!="linux" && target!="windows") {
            issue="请选择 Windows、Linux 或两个系统";
            return false;
        }
        if (locked && target!=Current()) {
            issue="作品使用了仅能在 "+package::PackageExecutionPlatform()+" 运行的制品，不能交付到其他系统";
            return false;
        }
        const auto first=binaries_.find(target=="both"?Current():target);
        if (first==binaries_.end() || (target=="both" && binaries_.size()!=2)) {
            issue="找不到所选系统的运行程序，请为宿主配置相应的游戏运行时";
            return false;
        }
        primary=first->second;
        if (target=="both") companion=binaries_.at(first->first=="windows"?"linux":"windows");
        return true;
    }
};

struct TrialSelection {
    std::string world,draft,revision,confirmation;

    bool Read(const Value& request,const Value& trial) {
        const auto* fields=std::get_if<Value::Object>(&trial.data);
        if (!fields || fields->size()!=3) return false;
        for (const auto& [name,_] : std::get<Value::Object>(request.data))
            if (name!="world_key" && name!="trial" && name!="token" && name!="principal_token") return false;
        world=Field(request,"world_key");
        draft=Field(trial,"draft_id");
        revision=Field(trial,"expected_revision");
        confirmation=Field(trial,"confirmation_id");
        return !world.empty() && !draft.empty() && !revision.empty() && !confirmation.empty();
    }

    const Value::Array* Changes(const Value& intent) const {
        if (Field(intent,"mode")!="trial" || Field(intent,"world_key")!=world ||
            Field(intent,"draft_id")!=draft || Field(intent,"revision")!=revision ||
            Field(intent,"confirmation_id")!=confirmation) return nullptr;
        const auto* edits=Member(intent,"changes");
        return edits ? std::get_if<Value::Array>(&edits->data) : nullptr;
    }

    bool Current(const AuthoringWorkbenchService& workbench) const {
        const auto saved=workbench.GetStoredDraft({workbench.Authority(),"world_draft",draft});
        if (!saved || saved->draft.revision!=revision) return false;
        const auto* edits=Member(saved->content.value,"instance_edits");
        std::string digest;
        return edits && CanonicalJsonSha256Hex(*edits,digest,nullptr,HostJsonLimits())==JsonError::NONE && digest==confirmation;
    }
};

bool CollectDependencies(const WorldPackageLoader& loader,const HostedWorldSession& fresh,
                         game_archive::Inputs& files,std::string& error) {
    if (fresh.package_id.empty()) return true;
    const auto* root=loader.FindPackage(fresh.package_id,fresh.package_content_id);
    if (!root || !root->lock_verified || !root->AvailableOn(package::PackageExecutionPlatform())) {
        error="缺少匹配当前平台且已锁定的世界包";
        return false;
    }
    files.platform_locked=root->HostBound();
    files.package_root=root->root_dir;
    files.package_content_id=root->content_digest;
    if (fresh.dependency_lock) for (const auto& [name,pin]:*fresh.dependency_lock) {
        if (name==fresh.package_id) continue;
        const auto* dep=loader.FindPackage(name,pin);
        if (!dep || !dep->lock_verified || !dep->AvailableOn(package::PackageExecutionPlatform())) {
            error="无法随游戏交付依赖 "+name;
            return false;
        }
        files.platform_locked=files.platform_locked || dep->HostBound();
        files.dependencies.push_back({name,pin,dep->root_dir});
    }
    return true;
}
} // namespace

ServiceResult WorldLoomHostApp::PreparePlaySession(const Value& content,HostedWorldSession& session) {
    using namespace studio_detail;
    std::string error;
    session.world_id="opening";
    session.world_key="opening@main";
    session.title=Field(content,"title");
    session.summary=Field(content,"summary");
    if (Member(content,"package_source")) {
        CommonDraftRecord draft;
        draft.content.value=content;
        authoring_pipeline::PackageDraft source;
        if (!source.Read(draft,package_loader_,error))
            return Failure(409,error,"package_source_unavailable");
        const auto& pkg=*source.definition;
        if (!pkg.AvailableOn(package::PackageExecutionPlatform()))
            return Failure(422,"世界包扩展需要与宿主匹配的目标平台","platform_mismatch");
        WorldPackageInstantiationResult instance;
        if (!source.Prepare(package_loader_,{1,1},instance,error))
            return Failure(422,error,"invalid_opening");
        session.package_id=pkg.package_id;
        session.package_params=source.params;
        session.summary=Field(source.opening,"summary");
        if (session.title.empty()) session.title=pkg.display_name;
        session.domain=pkg.extension.empty()?"objects":pkg.extension;
        session.domain_label=Field(pkg.definition_catalog_json,"domain_label");
        if (session.domain_label.empty()) session.domain_label=pkg.display_name;
        if (!authoring::BindPreview(session,pkg,std::move(instance),error))
            return Failure(422,error,"invalid_package_actions");
    } else {
        const auto bp=authoring_pipeline::ReadBlueprint("opening",content,true,error);
        if (!bp || !PrepareBlueprintSessionLocked(*bp,session,&error))
            return Failure(422,error,"invalid_opening");
        if (session.title.empty()) session.title=bp->title;
        session.domain=bp->domain;
        session.domain_label=bp->domain_label;
    }
    if (session.title.empty()) session.title="未命名游戏";
    return {200,Value(Value::Object{}),{},{}};
}

ServiceResult WorldLoomHostApp::ResolveGameSource(const CommonPrincipalRef& actor,const Value& request) {
    if (Member(request,"trial") || Member(request,"edits") || Member(request,"changes") ||
        Member(request,"instance_edits"))
        return Failure(400,"未应用的修改只能通过当前试运行的修订开启试玩","invalid_source");
    const auto* proposal=Member(request,"proposal");
    const auto draft_id=Field(request,"draft_id");
    const auto world_key=Field(request,"world_key");
    const auto* release=Member(request,"release_ref");
    if (int(proposal!=nullptr)+int(!draft_id.empty())+int(!world_key.empty())+int(release!=nullptr)!=1 ||
        (release && (Member(request,"expected_revision") || Member(request,"original") || Member(request,"preview_id"))))
        return Failure(400,"请选择一份提案、已保存作品、确切的发行版或已采用的开局","invalid_source");

    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&](std::string_view action) {
        return wb_.Authorization().HasActiveGrant(actor,action,project,CurrentIso8601Utc());
    };
    if (world_key.empty() && (!allowed("world:preview") || !allowed("draft:edit")))
        return Failure(403,"当前身份无权读取作品开局","forbidden");

    std::string error;
    Value content;
    if (proposal) {
        u64 steps=8;
        if (Member(request,"steps") && (!ReadU64Any(request,"steps",steps) || !steps || steps>1000))
            return Failure(400,"试跑步数超出范围","invalid_steps");
        Value preview;
        if (!PreviewProposal(*proposal,steps,preview,content,error)) return Failure(400,error,"invalid_proposal");
        if (Field(request,"preview_id")!=Field(preview,"preview_id"))
            return Failure(409,"当前提案或包版本已变化，请重新试跑","preview_conflict");
    } else if (release) {
        if (!allowed("draft:read")) return Failure(403,"当前身份无权读取发行版","forbidden");
        CommonVersionRef selection;
        if (!CommonVersionRef::FromValue(*release,selection) || selection.resource.authority!=config_.authority)
            return Failure(400,"请指定工作台发行版的完整版本引用","invalid_release");
        const auto record=wb_.Release(selection);
        if (!record) return Failure(404,"相应发行版已不可读","release_not_found");
        const auto draft=wb_.GetStoredDraftRevision(record->draft);
        if (!draft || draft->draft!=record->draft)
            return Failure(409,"发行版绑定的作品修订不可读","release_unavailable");
        content=draft->content.value;
    } else if (!draft_id.empty()) {
        if (!allowed("draft:read")) return Failure(403,"当前身份无权读取草稿","forbidden");
        const auto draft=wb_.GetStoredDraft({config_.authority,"world_draft",draft_id});
        if (!draft) return Failure(404,"找不到这份作品","draft_not_found");
        if (draft->draft.revision!=Field(request,"expected_revision"))
            return Failure(409,"草稿已修改，请重新打开","revision_conflict");
        if (!draft->dependencies.empty()) return Failure(409,"存在尚未绑定到开局的依赖","unresolved_dependencies");
        content=draft->content.value;
    } else {
        bool original{};
        (void)common_detail::ReadBool(request,"original",original);
        std::lock_guard lock(worlds_mutex_);
        const auto found=worlds_.find(world_key);
        if (found==worlds_.end()) return Failure(404,"找不到这个世界","not_found");
        const auto& world=found->second;
        if (!CanAccessHostedWorld(actor,world,"world:query") || !CanAccessHostedWorld(actor,world,"draft:edit") ||
            !CanAccessHostedWorld(actor,world,"world:preview"))
            return Failure(403,"当前身份不能使用该世界的开局","forbidden");
        const auto resolve=original ? authoring_source::ResolveOriginal : authoring_source::ResolveWorld;
        if (!resolve(world,wb_,package_loader_,content,error)) return Failure(409,error,"opening_unavailable");
        if (!world.title.empty()) UpsertField(std::get<Value::Object>(content.data),"title",Value(world.title));
    }
    if (Member(content,"instance_edits"))
        return Failure(409,"请从对应世界选择已确认的开局，实例编辑本身不能独立启动","invalid_source");
    return {200,std::move(content),{},{}};
}

external::WorldHttpApiResponse WorldLoomHostApp::DeliverGame(
        const CommonPrincipalRef& actor,std::string_view path,const Value& request,std::string* source_id,
        const std::atomic_bool* cancellation,game_archive::Archive* archive) {
    const bool testing=path=="/api/v1/authoring/playtest";
    const auto* trial=Member(request,"trial");
    TrialSelection selection;
    if (trial && (!testing || !selection.Read(request,*trial)))
        return ErrorResponse(400,"仅独立试玩支持选择世界及当前草稿修订和确认编号","invalid_source");
    if (path=="/api/v1/authoring/playtest/close")
        return Respond(playtests_->Close(actor,Field(request,"id")));
    const auto mode=testing ? std::string("preview") : Field(request,"target");
    if (!testing) {
        if (mode!="desktop" && mode!="web") return ErrorResponse(400,"请选择独立游戏包或网页游戏包","invalid_target");
        const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
        if (wb_.Authorization().ProposalsOnly(actor) || !wb_.Authorization().HasActiveGrant(actor,"world:publish",project,CurrentIso8601Utc()))
            return ErrorResponse(403,"导出游戏需要作者的发布权限","forbidden");
    }
    try {
        const Value adopted(Value::Object{{"world_key",Value(selection.world)}});
        auto resolved=ResolveGameSource(actor,trial ? adopted : request);
        if (resolved.status!=200) return Respond(resolved);
        std::string error;
        const auto conflict=[] {
            return ErrorResponse(409,"当前试运行的编辑已变化或已撤销，请重新核对后试玩","revision_conflict");
        };
        Value edited;
        if (trial) {
            // HandleTrial takes the storage and world locks itself. Only the
            // editor's explicit batch prefix is applied to a separate opening.
            const auto intent=HandleTrial(actor,Value(Value::Object{
                {"op",Value("open")},{"world_key",Value(selection.world)},{"detail",Value("edits")}}));
            if (intent.status!=200) return Respond(intent);
            const auto* changes=selection.Changes(intent.body);
            if (!changes || changes->empty()) return conflict();
            edited=resolved.body;
            if (!authoring_source::ApplyEdits(edited,*changes,error))
                return ErrorResponse(409,error,"opening_edit_failed");
        }
        const auto& content=trial ? edited : resolved.body;
        const auto stopped=[&](){return cancellation && cancellation->load();};
        if (stopped()) return ErrorResponse(409,"游戏包导出已取消","cancelled");
        if (source_id) {
            std::string serialized;
            if (SerializeCanonicalJson(content,serialized,nullptr,HostJsonLimits())!=JsonError::NONE)
                return ErrorResponse(422,"无法固定游戏开局","invalid_opening");
            *source_id=Sha256::HashPrefixedHex(serialized);
            if (Member(request,"source_id") && Field(request,"source_id")!=*source_id)
                return ErrorResponse(409,"作品开局与请求的内容版本不一致","opening_conflict");
            core::OperationProgress::Report("读取作品开局",1,4);
        }
        auto fresh=std::make_unique<HostedWorldSession>();
        const auto opening=PreparePlaySession(content,*fresh);
        if (opening.status!=200) return Respond(opening);
        GameImage image;
        if (!GameImage::Build(*fresh,mode,image,error))
            return ErrorResponse(422,error,"unavailable_game_definition");
        if (testing) {
            if (trial) {
                // Opening generation may take time. Check the stored head and
                // authored definition together, ignoring normal game ticks.
                std::lock_guard storage(storage_mutex_);
                if (!selection.Current(wb_)) return conflict();
                auto latest=ResolveGameSource(actor,adopted);
                if (latest.status!=200) return Respond(latest);
                if (latest.body!=resolved.body) return conflict();
            }
            GameOptions options;
            options.client=config_.client_root;
            options.packages=config_.packages_dir;
            game_archive::Inputs package_files;
            if (!CollectDependencies(package_loader_,*fresh,package_files,error))
                return ErrorResponse(409,error,"package_source_unavailable");
            if (!fresh->package_id.empty()) options.package_sources.emplace(fresh->package_id,package_files.package_root);
            for (const auto& link:package_files.dependencies) options.package_sources.emplace(link.id,link.root);
            fresh.reset();
            return Respond(playtests_->Open(actor,image,std::move(options)));
        }

        if (stopped()) return ErrorResponse(409,"游戏包导出已取消","cancelled");
        if (source_id) core::OperationProgress::Report("生成运行映像",2,4);
        game_archive::Inputs files;
        files.web=mode=="web";
        if (!CollectDependencies(package_loader_,*fresh,files,error))
            return ErrorResponse(409,error,"package_source_unavailable");
        if (Member(image.manifest,"executables")) files.platform_locked=true;
        if (files.platform_locked && !Member(image.manifest,"execution_platform"))
            std::get<Value::Object>(image.manifest.data).emplace_back("execution_platform",Value(package::PackageExecutionPlatform()));
        std::filesystem::path additional_server;
        const ExportRuntimes binaries(config_,files.web);
        if (!binaries.Select(request,files.platform_locked,files.runtime,additional_server,error))
            return ErrorResponse(409,error,files.platform_locked?"platform_locked":"missing_game_runtime");
        files.client_root=config_.client_root;
        files.opening=image.opening;
        if (SerializeCanonicalJson(image.manifest,files.manifest,nullptr,HostJsonLimits())!=JsonError::NONE)
            return ErrorResponse(422,"游戏的开局定义过大","definition_too_large");
        fresh.reset();
        if (!archive) return ErrorResponse(400,"需要交付会话","missing_transfer");
        if (stopped()) return ErrorResponse(409,"游戏包导出已取消","cancelled");
        if (source_id) core::OperationProgress::Report("封装运行时与作品依赖",3,4);
        if (!game_archive::Build(files,*archive,error,additional_server,cancellation))
            return ErrorResponse(422,error,"export_failed");
        return {200,"application/zip",{}};
    } catch (const std::exception&) {
        return ErrorResponse(500,"准备游戏开局时发生错误","delivery_error");
    }
}

class GameTransfers {
    using Clock=std::chrono::steady_clock;
    using Key=std::pair<std::string,std::string>;
    static constexpr auto life=std::chrono::minutes{10};
    static constexpr std::size_t portion=192u*1024u;
    static constexpr std::size_t capacity=768u*1024u*1024u;
    struct Ticket {
        std::string id,signature,source,content,world,draft,platform,system,claim,filename;
        std::optional<CommonPrincipalRef> browser;
        Clock::time_point valid_until{};
        game_archive::Archive zip;
        std::optional<CommonVersionRef> release;
        Clock::time_point expires{};
    };
    std::map<Key,Ticket> files_;
    std::size_t bytes_{};
    std::mutex gate_;

    static std::string Encode(std::string_view data) {
        static constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const auto byte=[&](std::size_t i)->unsigned{return i<data.size()?static_cast<unsigned char>(data[i]):0u;};
        std::string encoded;
        encoded.reserve((data.size()+2)/3*4);
        for (std::size_t i=0;i<data.size();i+=3) {
            const unsigned word=(byte(i)<<16u)|(byte(i+1)<<8u)|byte(i+2);
            encoded.push_back(alphabet[(word>>18u)&63u]);
            encoded.push_back(alphabet[(word>>12u)&63u]);
            encoded.push_back(i+1<data.size()?alphabet[(word>>6u)&63u]:'=');
            encoded.push_back(i+2<data.size()?alphabet[word&63u]:'=');
        }
        return encoded;
    }

    void ReleaseExpired() {
        const auto now=Clock::now();
        for (auto i=files_.begin();i!=files_.end();) {
            if (i->second.expires>now) {++i;continue;}
            bytes_-=i->second.zip.Resident();
            i=files_.erase(i);
        }
    }

    static Value::Object Info(const Ticket& item) {
        Value::Object result{{"ok",Value(true)},{"transfer_id",Value(item.id)},{"target",Value(item.platform)},
            {"system",Value(item.system)},
            {"content_id",Value(item.content)},{"source_id",Value(item.source)},{"mime_type",Value("application/zip")},
            {"size",sub_detail::DecU64(item.zip.size())},{"chunk_bytes",sub_detail::DecU64(portion)},
            {"expires_in_seconds",sub_detail::DecU64(600)}};
        if (item.release) result.emplace_back("release_ref",item.release->ToValue());
        return result;
    }
    std::condition_variable_any wake_;
    std::mutex build_gate_;
    std::jthread reaper_;
    void Sweep(std::stop_token stop) {
        std::unique_lock lock(gate_);
        while (!stop.stop_requested()) {
            ReleaseExpired();
            if (files_.empty()) {
                wake_.wait(lock,stop,[this]{return !files_.empty();});
            } else {
                const auto next=std::min_element(files_.begin(),files_.end(),[](const auto& a,const auto& b) {
                    return a.second.expires<b.second.expires;
                })->second.expires;
                wake_.wait_until(lock,stop,next,[this]{return files_.empty();});
            }
        }
    }
public:
    GameTransfers():reaper_([this](std::stop_token stop){Sweep(stop);}) {}
    struct Claim {
        CommonPrincipalRef actor;
        std::string id,title;
        std::size_t size{};
    };
    std::optional<Claim> Take(std::string_view body) {
        if (!body.starts_with("stream=") || body.size()!=71) return {};
        const auto ticket=body.substr(7);
        std::lock_guard lock(gate_);
        ReleaseExpired();
        for (auto& row:files_) {
            auto& item=row.second;
            if (!item.browser || item.claim!=ticket || item.valid_until<Clock::now()) continue;
            Claim output{*item.browser,item.id,item.filename,item.zip.size()};
            item.browser.reset();item.claim.clear();
            return output;
        }
        return {};
    }
    void Release(const Key& key) {
        std::lock_guard lock(gate_);
        const auto it=files_.find(key);
        if (it==files_.end()) return;
        bytes_-=it->second.zip.Resident();
        files_.erase(it);
        wake_.notify_all();
    }

    ServiceResult Request(const CommonPrincipalRef& principal,const Value& request,const auto& allowed,
                          const auto& create,const std::atomic_bool* cancellation,std::string* binary) {
        const auto op=Field(request,"op");
        const bool opening=op=="open";
        if (binary && op!="read") return Failure(400,"下载需要有效的交付编号","invalid_transfer");
        if (!opening && op!="read" && op!="close" && op!="stream") return Failure(400,"请选择交付操作","invalid_operation");
        const auto token=Field(request,opening?"request_id":"transfer_id");
        if (token.empty() || !ValidUtf8(token,160)) return Failure(400,"需要有效的请求编号或交付编号","invalid_transfer");
        if (opening && (Member(request,"transfer_id") || Member(request,"offset")))
            return Failure(400,"开始导出时只需指定作品来源、目标平台与请求编号","invalid_transfer");
        if (!opening) for (const auto& [name,_]:std::get<Value::Object>(request.data))
            if (name!="op" && name!="transfer_id" && (name!="offset" || op!="read") && (name!="filename" || op!="stream"))
                return Failure(400,"读取游戏包时只需交付编号和字节位置","invalid_transfer");
        const auto owner=principal.subject;
        std::string signature;
        if (opening) {
            std::string serialized;
            if (SerializeCanonicalJson(request,serialized,nullptr,HostJsonLimits())!=JsonError::NONE)
                return Failure(400,"无法固定交付来源","invalid_source");
            signature=Sha256::HashPrefixedHex(serialized);
        }
        const auto key=Key{owner,opening?Sha256::HashPrefixedHex("delivery/"+token):token};
        std::unique_lock building(build_gate_,std::defer_lock);
        if (opening) building.lock();
        if (cancellation && cancellation->load()) return Failure(409,"导出已取消","cancelled");
        std::unique_lock lock(gate_);
        ReleaseExpired();
        auto existing=files_.find(key);
        if (!opening && op=="close") {
            if (existing!=files_.end()) {bytes_-=existing->second.zip.Resident();files_.erase(existing);wake_.notify_all();}
            return {200,Value(Value::Object{{"ok",Value(true)},{"closed",Value(true)}}),{},{}};
        }
        if (opening && existing==files_.end()) {
            if (files_.size()>=64 || bytes_>=capacity)
                return Failure(429,"宿主的交付空间已满，请关闭已读取的游戏包","delivery_capacity");
            lock.unlock();
            Ticket package;
            package.id=key.second;
            package.signature=signature;
            package.platform=Field(request,"target");
            package.world=Field(request,"world_key");
            package.draft=Field(request,"draft_id");
            package.system=ExportRuntimes::Target(request);
            if (Member(request,"release_ref")) {
                if (!common_detail::ReadStruct(request,"release_ref",package.release.emplace()))
                    return Failure(400,"请输入准确发行版本","invalid_release");
                package.draft=package.release->resource.id;
            }
            auto response=create(package.source,package.zip);
            if (response.status_code!=200) {
                Value doc;
                std::string code;
                if (ParseJson(response.body,doc)==JsonError::NONE) code=Field(doc,"code");
                return Failure(response.status_code,HostResponseError(response),code.empty()?"export_failed":code);
            }
            if (response.content_type!="application/zip" || !package.zip.size())
                return Failure(500,"未取得游戏包","empty_archive");
            if (cancellation && cancellation->load()) return Failure(409,"导出已取消","cancelled");
            package.content=package.zip.ContentId();
            package.expires=Clock::now()+life;
            core::OperationProgress::Report("生成交付内容标识",4,4);
            if (!allowed(package.world,package.draft)) return Failure(403,"当前身份已无权导出该开局","forbidden");
            lock.lock();
            ReleaseExpired();
            existing=files_.find(key);
            if (existing==files_.end()) {
                if (files_.size()>=64 || bytes_>=capacity || package.zip.Resident()>capacity-bytes_)
                    return Failure(429,"交付所需空间不足，请关闭已读取的游戏包","delivery_capacity");
                existing=files_.emplace(key,std::move(package)).first;
                bytes_+=existing->second.zip.Resident();
                wake_.notify_all();
            }
        }
        if (existing==files_.end()) return Failure(404,"游戏包已释放，请重新发起导出","transfer_expired");
        const auto world=existing->second.world,draft=existing->second.draft,fingerprint=existing->second.content;
        lock.unlock();
        if (!allowed(world,draft)) return Failure(403,"当前身份不能读取该游戏包","forbidden");
        lock.lock();
        existing=files_.find(key);
        if (existing==files_.end() || existing->second.content!=fingerprint)
            return Failure(409,"交付内容已变化或已关闭","transfer_changed");
        auto& selected=existing->second;
        if (opening && selected.signature!=signature)
            return Failure(409,"这个请求编号已绑定其他交付参数","request_conflict");
        auto fields=Info(selected);
        if (op=="stream") {
            auto filename=Field(request,"filename");
            if (filename.empty() || filename.size()>240 || !ValidUtf8(filename,240) ||
                filename.find_first_of("/\\:*?\"<>|\r\n")!=filename.npos || !filename.ends_with(".zip"))
                return Failure(400,"请指定有效的 ZIP 文件名","invalid_filename");
            selected.filename=std::move(filename);
            selected.browser=principal;
            selected.claim=Sha256::HashPrefixedHex(GenerateBootstrapToken("download")).substr(7);
            selected.valid_until=Clock::now()+std::chrono::seconds(60);
            fields.emplace_back("stream",Value(selected.claim));
        } else if (!opening) {
            u64 offset{};
            if ((Member(request,"offset") && !sub_detail::ReadU64Json(request,"offset",offset)) ||
                offset>=selected.zip.size()) return Failure(400,"请指定包内有效字节位置","offset_out_of_range");
            std::string data;
            if (!selected.zip.Read(static_cast<std::size_t>(offset),binary?1024u*1024u:portion,data))
                return Failure(409,"交付来源已变化，请重新导出","transfer_changed");
            const auto end=offset+data.size();
            fields.emplace_back("offset",sub_detail::DecU64(offset));
            fields.emplace_back("length",sub_detail::DecU64(data.size()));
            fields.emplace_back("done",Value(end==selected.zip.size()));
            fields.emplace_back("next_offset",sub_detail::DecU64(end));
            if (binary) *binary=std::move(data);
            else {
                fields.emplace_back("chunk_id",Value(Sha256::HashPrefixedHex(data)));
                fields.emplace_back("data_base64",Value(Encode(data)));
            }
        }
        selected.expires=Clock::now()+life;
        return {200,Value(std::move(fields)),{},{}};
    }
};

ServiceResult WorldLoomHostApp::TransferGame(const CommonPrincipalRef& actor,const Value& request,
                                             const std::atomic_bool* cancellation,std::string* binary) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&](const std::string& world,const std::string& draft) {
        const auto now=CurrentIso8601Utc();
        const auto& auth=wb_.Authorization();
        if (auth.ProposalsOnly(actor) || !auth.HasActiveGrant(actor,"world:publish",project,now) ||
            !auth.HasActiveGrant(actor,"draft:edit",project,now) || !auth.HasActiveGrant(actor,"world:preview",project,now) ||
            (!draft.empty() && !auth.HasActiveGrant(actor,"draft:read",project,now))) return false;
        if (world.empty()) return true;
        std::lock_guard lock(worlds_mutex_);
        const auto found=worlds_.find(world);
        return found!=worlds_.end() && CanAccessHostedWorld(actor,found->second,"world:query") &&
            CanAccessHostedWorld(actor,found->second,"draft:edit");
    };
    if (!allowed(Field(request,"world_key"),Field(request,"draft_id")))
        return Failure(403,"游戏包导出需要作者权限","forbidden");
    if (Field(request,"op")=="targets" && !binary)
        return {200,Value(Value::Object{{"ok",Value(true)},{"host",Value(ExportRuntimes::Current())},
            {"desktop",ExportRuntimes(config_,false).Options()},{"web",ExportRuntimes(config_,true).Options()},
            {"execution_platform",Value(package::PackageExecutionPlatform())}}),{},{}};
    std::shared_ptr<GameTransfers> active;
    {
        std::lock_guard lock(transfer_guard_);
        if (!transfers_) transfers_=std::make_shared<GameTransfers>();
        active=transfers_;
    }
    return active->Request(actor,request,allowed,[&](std::string& source,game_archive::Archive& archive) {
        return DeliverGame(actor,"/api/v1/authoring/export-game",request,&source,cancellation,&archive);
    },cancellation,binary);
}


external::WorldHttpWsServer::Download WorldLoomHostApp::ClaimDownload(std::string_view body) {
    std::shared_ptr<GameTransfers> active;
    {
        std::lock_guard lock(transfer_guard_);
        active=transfers_;
    }
    if (!active) return {};
    const auto file=active->Take(body);
    if (!file) return {};
    external::WorldHttpWsServer::Download download;
    download.type="application/zip";
    download.filename=file->title;
    download.size=file->size;
    download.read=[this,actor=file->actor,id=file->id](u64 at,std::string& bytes) {
        const Value request(Value::Object{{"op",Value("read")},{"transfer_id",Value(id)},
                                          {"offset",sub_detail::DecU64(at)}});
        return TransferGame(actor,request,nullptr,&bytes).status==200;
    };
    download.close=[active,key=std::pair{file->actor.subject,file->id}] {active->Release(key);};
    return download;
}

} // namespace worldloom::apps
