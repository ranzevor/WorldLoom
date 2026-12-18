#pragma once

#include <worldloom/core/json.hpp>
#include <worldloom/core/platform_paths.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/model_execution_service.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>

namespace worldloom::package {

// Worlds hold immutable computation handles. A definition only names one of
// these handles and never supplies a file name, search path or command line.
class InstalledCalculation {
    using Value=core::Value;
    std::string path_,format_,entry_,binary_id_,binding_,artifact_;
    Value::Array ports_;
    std::uint64_t timeout_{};
    bool recover_{};
    std::shared_ptr<DynamicLibraryHandle> library_;
    ExtQueryI64Fn function_{};
    mutable std::mutex calls_;

    struct Published {
        std::mutex gate;
        std::map<std::string,std::weak_ptr<const InstalledCalculation>> bindings;
    };
    static Published& Library() {
        static Published active;
        return active;
    }

    InstalledCalculation()=default;
    static bool Digest(std::string_view text) {
        return text.size()==71 && text.starts_with("sha256:") &&
            text.substr(7).find_first_not_of("0123456789abcdef")==std::string_view::npos;
    }
    static bool Fail(std::string& error,std::string reason) {
        error=std::move(reason);
        return false;
    }

    bool Pin(std::string& error) {
        if (!Digest(binary_id_) || !Digest(artifact_) || !timeout_ || entry_.empty() ||
            (format_!="native_shared" && format_!="worker_exe") ||
            ports_.size()>16 || ports_.empty() || !core::ValidUtf8(entry_,128))
            return Fail(error,"模型的制品身份、执行方式或端口数量无效");
        std::set<std::string> labels;
        for (const auto& port:ports_) {
            const auto* name=std::get_if<std::string>(&port.data);
            if (!name || name->empty() || !core::ValidUtf8(*name,48) || !labels.insert(*name).second)
                return Fail(error,"制品输入端口缺失或重复");
        }
        if (format_=="native_shared" && (entry_!="worldloom_ext_query_i64" || ports_.size()!=2))
            return Fail(error,"原生制品需要双整数查询接口");
        if (core::CanonicalJsonSha256Hex(Descriptor(),binding_)!=core::JsonError::NONE)
            return Fail(error,"无法确定制品的运行契约");
        return true;
    }

    bool Load(std::string& error) {
        if (format_=="native_shared") {
            if (!library_) {
                library_=std::make_shared<DynamicLibraryHandle>();
                if (!library_->Open(path_,&error)) return false;
            }
            function_=library_->GetSymbol<ExtQueryI64Fn>(entry_.c_str());
            if (!function_) return Fail(error,"原生制品的入口不存在");
        }
        return true;
    }
public:
    using Handle=std::shared_ptr<const InstalledCalculation>;

    const auto& Ports() const noexcept {return ports_;}
    const std::string& Artifact() const noexcept {return artifact_;}
    const std::string& Binding() const noexcept {return binding_;}
    bool Worker() const noexcept {return format_=="worker_exe";}
    std::string RelativeFile() const {
        const bool windows=PackageExecutionPlatform().starts_with("windows-");
        return "models/"+binding_.substr(7)+(Worker()?(windows?".exe":".worker"):(windows?".dll":".so"));
    }
    Value Descriptor() const {
        return Value(Value::Object{{"artifact_id",Value(artifact_)},{"binary_id",Value(binary_id_)},
            {"platform",Value(PackageExecutionPlatform())},{"format",Value(format_)},{"entry",Value(entry_)},
            {"inputs",Value(ports_)},{"timeout_ms",Value(std::to_string(timeout_))},{"recover",Value(recover_)}});
    }
    bool Bytes(std::string& data,std::string& error) const {
        std::ifstream source(core::PlatformPath(path_),std::ios::binary);
        if (!source) return Fail(error,"找不到锁定的制品 "+artifact_);
        data.assign(std::istreambuf_iterator<char>(source),std::istreambuf_iterator<char>());
        if (source.bad() || data.empty() || core::Sha256::HashPrefixedHex(data)!=binary_id_)
            return Fail(error,"制品内容与登记版本不一致 "+artifact_);
        return true;
    }

    static Handle Find(const std::string& key) {
        auto& active=Library();
        std::lock_guard guard(active.gate);
        const auto it=active.bindings.find(key);
        if (it==active.bindings.end()) return {};
        auto model=it->second.lock();
        if (!model) active.bindings.erase(it);
        return model;
    }
    static void Publish(const Handle& model) {
        if (!model) return;
        auto& active=Library();
        std::lock_guard guard(active.gate);
        std::erase_if(active.bindings,[](const auto& row){return row.second.expired();});
        active.bindings.insert_or_assign(model->Binding(),model);
    }

    static Handle Registered(const std::string& artifact,const std::string& path,const std::string& format,
                    const std::string& binary,const std::string& entry,const std::vector<std::string>& ports,
                    const ExecutionBindingDeclaration& contract,std::shared_ptr<DynamicLibraryHandle> library,
                    std::string& error) {
        if (contract.artifact_content_id!=artifact || !contract.provides_readonly_input ||
            !contract.provides_candidate_output ||
            (contract.lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED &&
             contract.lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) return {};
        auto model=std::shared_ptr<InstalledCalculation>(new InstalledCalculation());
        model->path_=path;
        model->format_=format;
        model->entry_=entry;
        model->binary_id_=binary;
        model->artifact_=artifact;
        model->timeout_=contract.timeout_ms;
        model->recover_=contract.provides_exit_detection_and_recovery;
        model->library_=std::move(library);
        for (const auto& name:ports) model->ports_.emplace_back(name);
        if (!model->Pin(error) || !model->Load(error)) return {};
        return model;
    }

    static Handle FromGame(const std::filesystem::path& root,const std::string& key,const Value& data,std::string& error) {
        auto model=std::shared_ptr<InstalledCalculation>(new InstalledCalculation());
        std::string target,timeout;
        const auto* inputs=core::Member(data,"inputs");
        const auto* ports=inputs?std::get_if<Value::Array>(&inputs->data):nullptr;
        if (!ports || !Digest(key) || !core::common_detail::ReadString(data,"platform",target) ||
            target!=PackageExecutionPlatform() ||
            !core::common_detail::ReadString(data,"artifact_id",model->artifact_) ||
            !core::common_detail::ReadString(data,"binary_id",model->binary_id_) ||
            !core::common_detail::ReadString(data,"entry",model->entry_) ||
            !core::common_detail::ReadString(data,"format",model->format_) ||
            !core::common_detail::ReadBool(data,"recover",model->recover_) ||
            !core::common_detail::ReadString(data,"timeout_ms",timeout) ||
            !core::ParseJsonInteger(timeout,model->timeout_)) {
            error="游戏扩展的契约与当前平台不匹配";
            return {};
        }
        model->ports_=*ports;
        if (!model->Pin(error)) return {};
        if (model->Binding()!=key) {error="游戏扩展的绑定与版本不符";return {};}
        std::error_code result;
        const auto file=std::filesystem::canonical(root/model->RelativeFile(),result);
        if (result || !std::filesystem::is_regular_file(file,result)) {error="缺少独立游戏所需的制品 "+key;return {};}
        const auto base=std::filesystem::canonical(root,result);
        if (result || file!=base/model->RelativeFile()) {error="游戏扩展必须安装在本游戏的模型目录内";return {};}
        model->path_=file.string();
        std::string bytes;
        if (!model->Bytes(bytes,error) || !model->Load(error)) return {};
        return model;
    }

    bool Run(std::span<const std::int64_t> arguments,std::int64_t& output,std::string& error) const {
        if (arguments.size()!=ports_.size()) return Fail(error,"制品输入端口数不一致");
        std::lock_guard guard(calls_);
        if (function_) {
            output=function_(arguments[0],arguments[1]);
            return true;
        }
        std::string bytes;
        if (!Worker() || !Bytes(bytes,error)) return false;
        Value::Array inputs;
        for (const auto argument:arguments) inputs.emplace_back(std::to_string(argument));
        Value request(Value::Object{{"op",Value(entry_)},{"args",Value(std::move(inputs))}});
        Value scalar;
        WorkerProcessTaskRecord work;
        if (!ExecuteWorkerMessage(path_,{},request,timeout_,recover_?1u:0u,scalar,work))
            return Fail(error,"模型进程没有在执行契约内返回结果 "+artifact_);
        if (const auto* n=std::get_if<core::Decimal>(&scalar.data);n && core::ParseJsonInteger(n->text,output)) return true;
        if (const auto* text=std::get_if<std::string>(&scalar.data);text && core::ParseJsonInteger(*text,output)) return true;
        return Fail(error,"独立进程模型返回了非整数");
    }
};

} // namespace worldloom::package
