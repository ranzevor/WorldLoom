#include "authoring_trial.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_blueprint.hpp"
#include "authoring_package.hpp"
#include "authoring_schema.hpp"
#include "studio_support.hpp"

namespace worldloom::apps {
namespace {
ServiceResult RejectedPlay(int status,std::string error,std::string code="invalid_play") {
    return {status,{},std::move(error),std::move(code)};
}
} // namespace

ServiceResult WorldLoomHostApp::RehearseWorld(const core::CommonPrincipalRef& principal,
                                              const core::Value& request,const std::atomic_bool* cancelled) {
    using namespace core;
    using namespace authoring_schema;
    const auto* proposal=Member(request,"proposal");
    if (int(proposal!=nullptr)+int(Member(request,"world_key")!=nullptr)+int(Member(request,"draft_id")!=nullptr)+int(Member(request,"release_ref")!=nullptr)!=1)
        return RejectedPlay(400,"请选择一份提案、已保存作品、确切发行版或世界开局");
    const auto* trial_inputs=Member(request,"trial_inputs");
    const auto* commands=trial_inputs?std::get_if<Value::Array>(&trial_inputs->data):nullptr;
    if (trial_inputs && (!commands || commands->size()>1000)) return RejectedPlay(400,"每次至多提交 1000 个行动");
    if (cancelled && cancelled->load()) return RejectedPlay(409,"已取消","cancelled");

    auto scene=std::make_unique<HostedWorldSession>();
    Value content;
    std::string error;
    const package::LoadedWorldPackage* source=nullptr;
    if (proposal && Str(*proposal,"kind")=="package") {
        source=package_loader_.FindPackage(Str(*proposal,"package_id"));
        if (!source || !authoring_package::Supported(*source))
            return RejectedPlay(404,"没有匹配的可创作世界包","missing_package");
        scene->world_id="opening";
        scene->world_key="opening@main";
        Value editable=*proposal;
        if (!authoring_package::Prepare(package_loader_,*source,editable,*scene,content,error,false))
            return RejectedPlay(422,error,"invalid_opening");
    } else {
        if (proposal) {
            if (!authoring_blueprint::Compile(*proposal,content,error))
                return RejectedPlay(400,error,"invalid_blueprint");
        } else {
            Value boundary;
            auto result=EditableSource(principal,request,boundary);
            if (result.status!=200) return result;
            if (Member(request,"trial_revision") && Str(request,"trial_revision")!=Str(boundary,"revision"))
                return RejectedPlay(409,"试运行修订已变化","revision_conflict");
            content=std::move(result.body);
        }
        auto opening=PreparePlaySession(content,*scene);
        if (opening.status!=200) return opening;
        if (scene->definition_session) source=package_loader_.FindPackage(scene->package_id,scene->package_content_id);
    }
    if (cancelled && cancelled->load()) return RejectedPlay(409,"已取消","cancelled");
    if (scene->UsesRoleActions()) return ReplayGame(*scene,request,cancelled);

    if (Member(request,"role_id")) return RejectedPlay(400,"该世界通过对象所属类型提供行动，请按对象编号提交");
    Value::Array steps;
    if (commands && !authoring_pipeline::ReplayInputs(*scene,*commands,runtime_detail::SubmitSessionAction,
            error,&steps,{},cancelled)) {
        if (cancelled && cancelled->load()) return RejectedPlay(409,"已取消","cancelled");
        return RejectedPlay(422,error,"action_rejected");
    }
    const auto* runtime=scene->ActiveRuntime();
    Value::Object result{{"ok",Value(true)},{"steps",sub_detail::DecU64(steps.size())},
        {"turns",Value(std::move(steps))},{"revision",Value(std::to_string(runtime->GetRevision()))},
        {"world_time",sub_detail::DecI64(runtime->GetWorldTime())}};
    authoring_package::Describe(*scene,source,request,result);
    return {200,Value(std::move(result)),{},{}};
}

} // namespace worldloom::apps
