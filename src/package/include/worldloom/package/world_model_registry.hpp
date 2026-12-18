#pragma once
#include <worldloom/kernel/world_temporal_evolution.hpp>
#include <algorithm>
#include <functional>
#include <cmath>
#include <span>
#include <charconv>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace worldloom::package {
using namespace worldloom::core;
using namespace worldloom::kernel;
// Native providers are trusted process-local code. Callbacks must not perform
// external side effects: binding and evolution run on isolated candidates.
struct WorldModelKey {
    std::string id; u64 version=0;
    bool operator==(const WorldModelKey&) const = default;
    bool operator<(const WorldModelKey& b) const {return std::tie(id,version)<std::tie(b.id,b.version);}
};
enum class WorldExtensionLevel:u8 {PARAMETERS=1,RULE_COMPOSITION=2,MODEL=3,CORE_SEMANTICS=4};
enum class WorldModelKnowledge:u8 {KNOWN=1,UNKNOWN=2,UNSUPPORTED=3};
struct WorldModelQueryContract {
    std::string id,meaning,unit; PropertyValueKind kind=PropertyValueKind::NONE;
    bool operator==(const WorldModelQueryContract&) const = default;
};
struct WorldModelContract {
    u32 schema_version=1; WorldModelKey key; u64 implementation_fingerprint=0;
    WorldExtensionLevel extension_level=WorldExtensionLevel::MODEL;
    WorldRuntimeProfile profile=WorldRuntimeProfile::RELATIONS;
    std::string time_unit,checkpoint_schema,random_policy,presentation_policy;
    std::vector<WorldModelKey> dependencies;
    std::map<RuleId,RuleImplementationSource> rule_sources;
    std::vector<WorldModelQueryContract> queries;
    std::vector<std::string> retained_semantics;
    u32 max_boundaries_per_request=128;
};
struct WorldModelQueryResult {
    WorldAddress address{}; Revision revision=0; WorldTime time=0;
    TimeDomainId time_domain=0; DefinitionVersion definition_version=0; TimeDomainVersion time_domain_version=0;
    PersistentIdentity subject{};std::string query;WorldModelKey model;
    WorldModelKnowledge knowledge=WorldModelKnowledge::UNKNOWN;
    std::optional<PropertyValue> value; std::string source,reason;
};
struct WorldModelDefinition {
    WorldModelContract contract;
    std::function<ErrorCode(WorldRuntime&,std::string*)> bind;
    std::function<ErrorCode(const WorldCheckpoint&,std::string*)> validate_checkpoint;
    std::function<ErrorCode(const WorldSnapshot&,PersistentIdentity,std::string_view,WorldModelQueryResult*,std::string*)> query;
    WorldTemporalEvolutionModel evolution;
    bool checkpoint_validation_reads_entities{true};
};

struct WorldModelAdoptionContext {
    // The application supplies a real authority identity in the authored scene.
    // This is a creator/configuration record, not a gameplay cost or prediction.
    PersistentIdentity authority{};
    // The host must make an explicit authorization decision; mere existence
    // of an entity is not authority to install a native model.
    std::function<ErrorCode(const WorldSnapshot&,PersistentIdentity,std::span<const WorldModelKey>,std::string*)> authorize;
};
namespace model_detail {
inline bool Identifier(std::string_view text) noexcept {
    if(text.empty()||text.size()>128)return false;
    for(unsigned char ch:text)
        if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='.'||ch=='_'||ch=='-'||ch=='/'))return false;
    return true;
}
inline void Error(std::string* out,const char* message) noexcept {
    try {if(out)*out=message;}catch(...){}
}
inline u64 Hash(std::string_view bytes) noexcept {
    u64 value=14695981039346656037ULL;
    for(unsigned char ch:bytes){value^=ch;value*=1099511628211ULL;}
    return value?value:1;
}
inline bool Text(std::string_view text,std::size_t maximum) noexcept {
    if(text.size()>maximum)return false;
    for(std::size_t i=0;i<text.size();){
        const auto a=static_cast<unsigned char>(text[i]);
        if(a==0)return false;
        if(a<0x80){++i;continue;}
        unsigned n=0;
        if(a>=0xC2&&a<=0xDF)n=1;
        else if(a>=0xE0&&a<=0xEF)n=2;
        else if(a>=0xF0&&a<=0xF4)n=3;
        else return false;
        if(text.size()-i<=n)return false;
        const auto b=static_cast<unsigned char>(text[i+1]);
        if((a==0xE0&&b<0xA0)||(a==0xED&&b>=0xA0)||(a==0xF0&&b<0x90)||(a==0xF4&&b>=0x90))return false;
        for(unsigned j=1;j<=n;++j){auto ch=static_cast<unsigned char>(text[i+j]);if(ch<0x80||ch>0xBF)return false;}
        i+=n+1;
    }
    return true;
}
inline std::string Canonical(const WorldModelContract& c){
    std::string out="WMC1";
    auto add=[&](std::string_view text){out+=std::to_string(text.size());out+=':';out.append(text);};
    auto number=[&](u64 value){add(std::to_string(value));};
    number(c.schema_version);add(c.key.id);number(c.key.version);number(c.implementation_fingerprint);
    number(static_cast<u8>(c.extension_level));number(static_cast<u8>(c.profile));
    add(c.time_unit);add(c.checkpoint_schema);add(c.random_policy);add(c.presentation_policy);number(c.max_boundaries_per_request);
    number(c.dependencies.size());for(const auto& key:c.dependencies){add(key.id);number(key.version);}
    number(c.rule_sources.size());for(const auto& [id,source]:c.rule_sources){number(id);add(source.id);number(source.version);number(source.content_fingerprint);}
    number(c.queries.size());for(const auto& q:c.queries){add(q.id);add(q.meaning);add(q.unit);number(static_cast<u8>(q.kind));}
    number(c.retained_semantics.size());for(const auto& item:c.retained_semantics)add(item);
    return out;
}
inline RuleId MarkerId(const WorldModelContract& c) noexcept {return 0x574C000000000000ULL|(Hash(c.key.id)&0x0000FFFFFFFFFFFFULL);}
inline bool Reserved(RuleId id) noexcept {return (id&0xFFFF000000000000ULL)==0x574C000000000000ULL;}
inline RuleImplementationSource MarkerSource(const WorldModelContract& c,std::string_view binding){
    return {c.key.id+"@model",c.key.version,Hash(binding)};
}
inline const ActionRecord* LastMarker(const WorldCheckpoint& cp,RuleId id) noexcept {
    for(auto it=cp.actions.rbegin();it!=cp.actions.rend();++it)
        if(it->second.request.rule_id==id&&it->second.state==ActionState::COMPLETED)return &it->second;
    return nullptr;
}
inline bool RecordMatches(const WorldCheckpoint& cp,const WorldModelContract& c,std::string_view binding){
    const auto* record=LastMarker(cp,MarkerId(c));
    return record&&record->rule_source==MarkerSource(c,binding)&&record->request.parameters==binding&&
        !record->phases.empty()&&record->phases.back().rule_source==record->rule_source;
}

struct ContractReader {
    std::string_view bytes;std::size_t position=0;
    bool Text(std::string_view* out){
        const auto colon=bytes.find(':',position);
        if(colon==std::string_view::npos||colon==position||colon-position>20)return false;
        std::size_t size=0;
        const auto parsed=std::from_chars(bytes.data()+position,bytes.data()+colon,size);
        if(parsed.ec!=std::errc{}||parsed.ptr!=bytes.data()+colon||size>bytes.size()-colon-1)return false;
        if(colon-position>1&&bytes[position]=='0')return false;
        *out=bytes.substr(colon+1,size);position=colon+1+size;return true;
    }
    bool Number(u64* out){
        std::string_view field;if(!Text(&field)||field.empty()||field.size()>20)return false;
        const auto parsed=std::from_chars(field.data(),field.data()+field.size(),*out);
        return parsed.ec==std::errc{}&&parsed.ptr==field.data()+field.size();
    }
};
inline bool SelfKey(std::string_view self,WorldModelKey* key){
    if(!self.starts_with("WMC1")||self.size()>16384)return false;
    ContractReader reader{self,4};u64 schema=0;std::string_view id;
    if(!reader.Number(&schema)||schema!=1||!reader.Text(&id)||id.empty()||id.size()>128||!reader.Number(&key->version)||!key->version)return false;
    key->id=id;return true;
}
inline bool BindingParts(std::string_view binding,std::vector<std::string_view>* parts){
    if(!binding.starts_with("WMI1")||binding.size()>65536)return false;
    ContractReader reader{binding,4};std::string_view own;u64 count=0;
    if(!reader.Text(&own)||!reader.Number(&count)||count>31)return false;
    WorldModelKey key;if(!SelfKey(own,&key))return false;parts->push_back(own);
    for(u64 i=0;i<count;++i){std::string_view dependency;if(!reader.Text(&dependency)||!SelfKey(dependency,&key))return false;parts->push_back(dependency);}
    return reader.position==binding.size();
}
inline bool ReadContract(std::string_view self,WorldModelContract* output){
    if(!output||!self.starts_with("WMC1")||self.size()>16384)return false;
    ContractReader r{self,4};WorldModelContract c;u64 number=0,count=0;std::string_view field;
    auto text=[&](std::string* out){if(!r.Text(&field))return false;out->assign(field);return true;};
    if(!r.Number(&number)||number!=1)return false;
    c.schema_version=static_cast<u32>(number);
    if(!text(&c.key.id)||!r.Number(&c.key.version)||!r.Number(&c.implementation_fingerprint))return false;
    if(!r.Number(&number)||number<1||number>3)return false;
    c.extension_level=static_cast<WorldExtensionLevel>(number);
    if(!r.Number(&number)||number!=static_cast<u8>(WorldRuntimeProfile::RELATIONS))return false;
    c.profile=static_cast<WorldRuntimeProfile>(number);
    if(!text(&c.time_unit)||!text(&c.checkpoint_schema)||!text(&c.random_policy)||!text(&c.presentation_policy)||
       !r.Number(&number)||number==0||number>4096)return false;
    c.max_boundaries_per_request=static_cast<u32>(number);
    if(!r.Number(&count)||count>16)return false;
    for(u64 i=0;i<count;++i){WorldModelKey key;if(!text(&key.id)||!r.Number(&key.version))return false;
    c.dependencies.push_back(key);}
    if(!r.Number(&count)||count>64)return false;
    for(u64 i=0;i<count;++i){u64 id=0;RuleImplementationSource source;
        if(!r.Number(&id)||!text(&source.id)||!r.Number(&source.version)||!r.Number(&source.content_fingerprint)||
           !id||!source.IsValid()||!c.rule_sources.emplace(id,source).second)return false;}
    if(!r.Number(&count)||count>64)return false;
    for(u64 i=0;i<count;++i){WorldModelQueryContract q;
        if(!text(&q.id)||!text(&q.meaning)||!text(&q.unit)||!r.Number(&number)||number<1||number>5)return false;
        q.kind=static_cast<PropertyValueKind>(number);c.queries.push_back(q);}
    if(!r.Number(&count)||count>64)return false;
    for(u64 i=0;i<count;++i){std::string value;if(!text(&value))return false;
    c.retained_semantics.push_back(value);}
    if(r.position!=self.size()||Canonical(c)!=self)return false;
    *output=c;return true;
}
inline bool SelfRules(std::string_view self,std::map<RuleId,RuleImplementationSource>* out){
    WorldModelContract c;if(!ReadContract(self,&c))return false;*out=c.rule_sources;return true;
}

inline ErrorCode AdoptMarker(WorldRuntime& runtime,const WorldModelContract& c,const std::string& canonical,PersistentIdentity authority,std::string* error){
    const auto id=MarkerId(c);const auto source=MarkerSource(c,canonical);
    auto code=runtime.RegisterRule(id,[canonical=std::string(canonical)](const ActionSnapshot& snap){
        ActionEvaluation result;
        result.state=snap.request.parameters==canonical&&snap.request.actor==snap.request.target?
            ActionState::COMPLETED:ActionState::REJECTED;
        result.reason=result.state==ActionState::COMPLETED?"world model configuration adopted":"model contract parameters rejected";
        return result;
    },source);
    if(code!=ErrorCode::SUCCESS)return code;
    ActionRequest request;request.address=runtime.GetAddress();request.actor=authority;
    request.target=authority;request.rule_id=id;request.parameters=canonical;
    const auto receipt=runtime.SubmitAction(request);
    if(receipt.Succeeded()&&receipt.state==ActionState::COMPLETED)return ErrorCode::SUCCESS;
    Error(error,receipt.reason.c_str());
    return receipt.error_code==ErrorCode::SUCCESS?ErrorCode::ERR_WORLD_DEFINITION_INVALID:receipt.error_code;
}
}


struct WorldModelResolvedNode {
    std::shared_ptr<const WorldModelDefinition> definition;
    std::map<WorldModelKey,std::shared_ptr<const WorldModelResolvedNode>> closure;
    std::string binding;
};

class WorldModelLease {
    std::shared_ptr<const WorldModelDefinition> definition_;
    std::shared_ptr<const WorldModelResolvedNode> resolved_;
    explicit WorldModelLease(std::shared_ptr<const WorldModelResolvedNode> node)
        :definition_(node->definition),resolved_(std::move(node)){}
    static bool RecordsMatch(const WorldCheckpoint& cp,const WorldModelResolvedNode& node){
        if(!model_detail::RecordMatches(cp,node.definition->contract,node.binding))return false;
        for(const auto& [key,dep]:node.closure){
            (void)key;
            if(!model_detail::RecordMatches(cp,dep->definition->contract,dep->binding))return false;
        }
        return true;
    }
    friend class WorldModelRegistry;
public:
    WorldModelLease()=default;
    bool Valid() const noexcept {return bool(definition_);}
    [[nodiscard]] bool CheckpointValidationReadsEntities() const noexcept {
        if (!resolved_ || definition_->checkpoint_validation_reads_entities) return true;
        for (const auto& [key, dependency] : resolved_->closure) {
            (void)key;
            if (dependency->definition->checkpoint_validation_reads_entities) return true;
        }
        return false;
    }
    std::shared_ptr<const WorldModelDefinition> Definition() const noexcept {return definition_;}
    ErrorCode Validate(const WorldCheckpoint& checkpoint,std::string* error=nullptr) const {
        if(!definition_||checkpoint.profile!=definition_->contract.profile)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        try{
            if(!resolved_||!RecordsMatch(checkpoint,*resolved_))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            auto code=definition_->validate_checkpoint(checkpoint,error);
            if(code!=ErrorCode::SUCCESS)return code;
            for(const auto& [key,dependency]:resolved_->closure){
                (void)key;
                code=dependency->definition->validate_checkpoint(checkpoint,error);
                if(code!=ErrorCode::SUCCESS)return code;
            }
            return ErrorCode::SUCCESS;
        }
        catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
        catch(const std::exception& e){model_detail::Error(error,e.what());return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
         catch(...){model_detail::Error(error,"native model provider failed");return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    ErrorCode ValidateBinding(const WorldMigrationCapture& captured) const {
        try {
            if(!definition_||!resolved_||!captured.HasValue()||captured.Checkpoint()->profile!=definition_->contract.profile)
                return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            auto matches=[&](const WorldModelResolvedNode& node){
                const auto marker=captured.DefaultRule(model_detail::MarkerId(node.definition->contract));
                if(!marker||!marker->source||*marker->source!=model_detail::MarkerSource(node.definition->contract,node.binding)||
                   !model_detail::RecordMatches(*captured.Checkpoint(),node.definition->contract,node.binding))return false;
                for(const auto& [id,source]:node.definition->contract.rule_sources){
                    const auto rule=captured.DefaultRule(id);
                    if(!rule||!rule->source||*rule->source!=source)return false;
                }
                return true;
            };
            if(!matches(*resolved_))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            for(const auto& [key,dep]:resolved_->closure){(void)key;if(!matches(*dep))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;}
            return ErrorCode::SUCCESS;
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    ErrorCode Query(const WorldRuntime& runtime,PersistentIdentity subject,std::string_view id,
                       std::shared_ptr<const WorldModelQueryResult>* output,std::string* error=nullptr) const {
        if(!definition_||!output||!model_detail::Identifier(id))return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        try {
            WorldMigrationCapture captured;
            auto code=runtime.CaptureMigrationBoundary(&captured,error);if(code!=ErrorCode::SUCCESS)return code;
            code=ValidateBinding(captured);if(code!=ErrorCode::SUCCESS)return code;
            const auto snapshot=runtime.Snapshot();
            if(!runtime.MatchesMigrationBoundary(captured))return ErrorCode::ERR_WORLD_STALE_REVISION;
            WorldModelQueryResult next;next.address=snapshot.address;next.revision=snapshot.revision;next.time=snapshot.time;
            next.time_domain=captured.Checkpoint()->time_domain;
            next.definition_version=captured.Checkpoint()->definition_version;
            next.time_domain_version=captured.Checkpoint()->time_domain_version;
            next.subject=subject;next.query=id;next.model=definition_->contract.key;
            const auto& queries=definition_->contract.queries;
            auto found=std::find_if(queries.begin(),queries.end(),[&](const auto& q){return q.id==id;});
            if(found==queries.end()){
                next.knowledge=WorldModelKnowledge::UNSUPPORTED;next.reason="model does not declare this query";
            }else{
                code=definition_->query(snapshot,subject,id,&next,error);if(code!=ErrorCode::SUCCESS)return code;
                if(next.address!=snapshot.address||next.revision!=snapshot.revision||next.time!=snapshot.time||
                   next.time_domain!=captured.Checkpoint()->time_domain||next.definition_version!=captured.Checkpoint()->definition_version||
                   next.time_domain_version!=captured.Checkpoint()->time_domain_version||next.subject!=subject||
                   next.query!=id||next.model!=definition_->contract.key||
                   (next.knowledge!=WorldModelKnowledge::KNOWN&&next.knowledge!=WorldModelKnowledge::UNKNOWN&&next.knowledge!=WorldModelKnowledge::UNSUPPORTED)||
                   (next.knowledge==WorldModelKnowledge::KNOWN&&(!next.value||next.value->Kind()!=found->kind))||
                   (next.knowledge!=WorldModelKnowledge::KNOWN&&next.value))return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            if(!model_detail::Text(next.source,512)||!model_detail::Text(next.reason,4096))
                return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            if(next.value&&next.value->Kind()==PropertyValueKind::REAL&&!std::isfinite(std::get<f64>(next.value->StorageValue())))
                return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            if(next.value&&next.value->Kind()==PropertyValueKind::TEXT&&!model_detail::Text(std::get<std::string>(next.value->StorageValue()),4096))
                return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            auto owned=std::make_shared<const WorldModelQueryResult>(next);
            if(!runtime.MatchesMigrationBoundary(captured))return ErrorCode::ERR_WORLD_STALE_REVISION;
            output->swap(owned);return ErrorCode::SUCCESS;
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(const std::exception& e){model_detail::Error(error,e.what());return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
         catch(...){model_detail::Error(error,"native model provider failed");return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    ErrorCode Advance(WorldRuntime& runtime,WorldTime target,u32 boundaries,std::string* error=nullptr) const {
        if(!definition_||boundaries>definition_->contract.max_boundaries_per_request)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        try {
            WorldMigrationCapture captured;
            auto code=runtime.CaptureMigrationBoundary(&captured,error);if(code!=ErrorCode::SUCCESS)return code;
            code=ValidateBinding(captured);if(code!=ErrorCode::SUCCESS)return code;
            code=Validate(*captured.Checkpoint(),error);if(code!=ErrorCode::SUCCESS)return code;
            WorldTemporalEvolutionCandidate candidate;
            code=WorldTemporalEvolution::Prepare(runtime,target,boundaries,definition_->evolution,&candidate,error);
            if(code!=ErrorCode::SUCCESS)return code;
            if(!candidate.Runtime())return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            code=Validate(candidate.Runtime()->ExportCheckpoint(),error);if(code!=ErrorCode::SUCCESS)return code;
            WorldMigrationCapture prepared;
            code=candidate.Runtime()->CaptureMigrationBoundary(&prepared,error);if(code!=ErrorCode::SUCCESS)return code;
            code=ValidateBinding(prepared);if(code!=ErrorCode::SUCCESS)return code;
            if(!runtime.MatchesMigrationBoundary(captured))return ErrorCode::ERR_WORLD_STALE_REVISION;
            return WorldTemporalEvolution::Commit(runtime,candidate,error);
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(const std::exception& e){model_detail::Error(error,e.what());return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
         catch(...){model_detail::Error(error,"native model provider failed");return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
};
class WorldModelRegistry {
    mutable std::mutex mutex_;
    std::map<WorldModelKey,std::shared_ptr<const WorldModelDefinition>> definitions_;
    std::map<std::string,u64> defaults_;
    u32 capacity_;
    static bool Name(std::string_view id) noexcept {return model_detail::Identifier(id);}

public:
    explicit WorldModelRegistry(u32 capacity=32):capacity_(capacity){}
    WorldModelRegistry(const WorldModelRegistry&)=delete;
    WorldModelRegistry& operator=(const WorldModelRegistry&)=delete;
    WorldModelRegistry(WorldModelRegistry&&)=delete;
    WorldModelRegistry& operator=(WorldModelRegistry&&)=delete;
    static ErrorCode Check(const WorldModelDefinition& d,std::string* error=nullptr){
        try {
        auto fail=[&](const char* text){model_detail::Error(error,text);return ErrorCode::ERR_WORLD_DEFINITION_INVALID;};
        const auto& c=d.contract;
        if(c.schema_version!=1||!Name(c.key.id)||!c.key.version||!c.implementation_fingerprint||
           c.profile!=WorldRuntimeProfile::RELATIONS||
           c.extension_level<WorldExtensionLevel::PARAMETERS||c.extension_level>=WorldExtensionLevel::CORE_SEMANTICS)return fail("invalid model identity, schema, profile, or level");
        if(c.time_unit.empty()||c.time_unit.size()>64||c.checkpoint_schema.empty()||c.checkpoint_schema.size()>128||c.random_policy.empty()||c.random_policy.size()>256||c.presentation_policy.empty()||c.presentation_policy.size()>256||c.rule_sources.size()>64||
           c.max_boundaries_per_request==0||c.max_boundaries_per_request>4096||c.dependencies.size()>16||
           c.queries.empty()||c.queries.size()>64||c.retained_semantics.empty()||c.retained_semantics.size()>64)return fail("incomplete lifecycle, resource, query, or retention contract");
        if(!d.bind||!d.validate_checkpoint||!d.query||!d.evolution.next_boundary||!d.evolution.process_due||!d.evolution.complete_actions)return fail("missing lifecycle callback");
        std::set<std::string> names;
        for(const auto& q:c.queries)if(!Name(q.id)||q.meaning.empty()||q.meaning.size()>1024||q.unit.empty()||q.unit.size()>64||q.kind==PropertyValueKind::NONE||static_cast<u8>(q.kind)>static_cast<u8>(PropertyValueKind::TEXT)||!names.insert(q.id).second)return fail("invalid query name, meaning, unit, or type");
        names.clear();
        for(const auto& item:c.retained_semantics)if(item.empty()||item.size()>256||!names.insert(item).second)return fail("invalid retention item");
        for(const auto& [id,source]:c.rule_sources)if(!id||model_detail::Reserved(id)||!source.IsValid()||!model_detail::Text(source.id,128))return fail("invalid exact rule source");
        std::set<WorldModelKey> dependencies;
        for(const auto& dep:c.dependencies)if(!Name(dep.id)||!dep.version||dep==c.key||!dependencies.insert(dep).second)return fail("invalid dependency identity");
        if(!model_detail::Text(c.time_unit,64)||!model_detail::Text(c.checkpoint_schema,128)||
           !model_detail::Text(c.random_policy,256)||!model_detail::Text(c.presentation_policy,256))return fail("model metadata must be bounded UTF8");
        for(const auto& q:c.queries)if(!model_detail::Text(q.meaning,1024)||!model_detail::Text(q.unit,64))return fail("query metadata must be bounded UTF8");
        for(const auto& item:c.retained_semantics)if(!model_detail::Text(item,256))return fail("retention metadata must be UTF8");
        if(model_detail::Canonical(c).size()>16384)return fail("model contract exceeds 16KiB");
        return ErrorCode::SUCCESS;
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    ErrorCode Register(const WorldModelDefinition& model,std::string* error=nullptr){
        try{
            auto code=Check(model,error);if(code!=ErrorCode::SUCCESS)return code;
            auto owned=std::make_shared<const WorldModelDefinition>(model);
            std::lock_guard lock(mutex_);
            if(definitions_.contains(model.contract.key)||definitions_.size()>=capacity_){
                model_detail::Error(error,"immutable model identity already exists or registry capacity exhausted");
                return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            }
            definitions_.emplace(model.contract.key,std::move(owned));return ErrorCode::SUCCESS;
         }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    ErrorCode SelectDefault(const WorldModelKey& key){
        try{
            std::lock_guard lock(mutex_);if(!definitions_.contains(key))return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            auto found=defaults_.find(key.id);
            if(found!=defaults_.end())found->second=key.version;else defaults_.emplace(key.id,key.version);
            return ErrorCode::SUCCESS;
         }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    WorldModelLease Acquire(const WorldModelKey& key) const {
        try {
            std::vector<WorldModelLease> plan;
            if(Resolve(key,&plan)!=ErrorCode::SUCCESS||plan.empty())return {};
            return plan.back();
        }catch(...){return {};}
    }
    WorldModelLease AcquireDefault(std::string_view id) const {
        try {
            if(!Name(id))return {};
            WorldModelKey selected;
            {std::lock_guard lock(mutex_);auto found=defaults_.find(std::string(id));
                if(found==defaults_.end())return {};
                selected={found->first,found->second};}
            return Acquire(selected);
        }catch(...){return {};}
    }
    ErrorCode Resolve(const WorldModelKey& root,std::vector<WorldModelLease>* output,std::string* error=nullptr) const{
        if(!output||!Name(root.id)||!root.version)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        try{
            std::map<WorldModelKey,std::shared_ptr<const WorldModelDefinition>> snapshot;
            {std::lock_guard lock(mutex_);snapshot=definitions_;}
            std::set<WorldModelKey> visiting,complete;std::vector<std::shared_ptr<const WorldModelDefinition>> definitions;
            std::map<std::string,WorldModelQueryContract> queries;
            std::set<RuleId> rules;
            std::function<bool(const WorldModelKey&)> visit=[&](const WorldModelKey& key){
                if(complete.contains(key))return true;
                auto found=snapshot.find(key);
                if(found==snapshot.end()||!visiting.insert(key).second)return false;
                for(const auto& dep:found->second->contract.dependencies)if(!visit(dep))return false;
                for(const auto& q:found->second->contract.queries){
                    auto previous=queries.find(q.id);if(previous!=queries.end()&&previous->second!=q)return false;queries.emplace(q.id,q);
                }
                for(const auto& [id,source]:found->second->contract.rule_sources){(void)source;if(!rules.insert(id).second)return false;}
                visiting.erase(key);complete.insert(key);definitions.push_back(found->second);return true;
            };
            if(!visit(root)){if(error)*error="missing/cyclic dependency or incompatible query meaning/unit";return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
            std::map<WorldModelKey,std::shared_ptr<const WorldModelResolvedNode>> nodes;
            std::vector<WorldModelLease> next;
            for(const auto& definition:definitions){
                auto node=std::make_shared<WorldModelResolvedNode>();node->definition=definition;
                for(const auto& key:definition->contract.dependencies){
                    const auto dep=nodes.at(key);node->closure.emplace(key,dep);
                    node->closure.insert(dep->closure.begin(),dep->closure.end());
                }
                std::string binding="WMI1";
                auto add=[&](std::string_view value){
                    const auto prefix=std::to_string(value.size())+":";
                    if(prefix.size()+value.size()>65536-binding.size())throw std::length_error("resolved model contract exceeds 64KiB");
                    binding+=prefix;binding.append(value);
                };
                add(model_detail::Canonical(definition->contract));add(std::to_string(node->closure.size()));
                for(const auto& [key,dep]:node->closure){(void)key;add(model_detail::Canonical(dep->definition->contract));}
                node->binding=std::move(binding);
                std::shared_ptr<const WorldModelResolvedNode> owned=node;
                nodes.emplace(definition->contract.key,owned);next.push_back(WorldModelLease(owned));
            }
            output->swap(next);return ErrorCode::SUCCESS;
         }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
private:
    static ErrorCode BindImpl(WorldRuntime& runtime,const std::vector<WorldModelLease>& models,
                                const WorldModelAdoptionContext& context,const WorldModelLease* previous,std::string* error){
        try {
            if(models.empty()||models.size()>32||!context.authority.IsValid()||!context.authorize)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            std::map<WorldModelKey,std::string_view> ordered;
            std::set<std::string> ids;
            std::set<RuleId> rules;
            std::map<std::string,WorldModelQueryContract> queries;
            for(const auto& lease:models){
                const auto model=lease.Definition();
                if(!model||!lease.resolved_||!ids.insert(model->contract.key.id).second)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                for(const auto& [dep,expected]:lease.resolved_->closure){
                    auto selected=ordered.find(dep);
                    if(selected==ordered.end()||selected->second!=expected->binding)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                }
                for(const auto& [id,source]:model->contract.rule_sources){
                    (void)source;if(!rules.insert(id).second)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                }
                for(const auto& q:model->contract.queries){
                    auto old=queries.find(q.id);
                    if(old!=queries.end()&&old->second!=q)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                    queries.emplace(q.id,q);
                }
                ordered.emplace(model->contract.key,lease.resolved_->binding);
            }
            const auto boundary=runtime.CaptureAdoptionBoundary();
            WorldMigrationCapture captured;
            auto code=runtime.CaptureMigrationBoundary(&captured,error);if(code!=ErrorCode::SUCCESS)return code;
            if(*captured.Checkpoint()!=boundary.checkpoint||!runtime.MatchesAdoptionBoundary(boundary))
                return ErrorCode::ERR_WORLD_STALE_REVISION;
            if(!boundary.checkpoint.entities.contains(context.authority))return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            std::vector<WorldModelKey> requested;requested.reserve(models.size());
            for(const auto& lease:models)requested.push_back(lease.definition_->contract.key);
            const auto view=runtime.Snapshot();
            if(!runtime.MatchesAdoptionBoundary(boundary))return ErrorCode::ERR_WORLD_STALE_REVISION;
            code=context.authorize(view,context.authority,requested,error);if(code!=ErrorCode::SUCCESS)return code;
            if(previous){
                code=previous->ValidateBinding(captured);if(code!=ErrorCode::SUCCESS)return code;
                code=previous->Validate(boundary.checkpoint,error);if(code!=ErrorCode::SUCCESS)return code;
            }
            std::map<RuleId,const ActionRecord*> installed;
            for(auto it=boundary.checkpoint.actions.rbegin();it!=boundary.checkpoint.actions.rend();++it)
                if(model_detail::Reserved(it->second.request.rule_id)&&it->second.state==ActionState::COMPLETED)
                    installed.emplace(it->second.request.rule_id,&it->second);
            std::map<std::string,std::string> replacements;
            for(const auto& lease:models)replacements.emplace(lease.definition_->contract.key.id,model_detail::Canonical(lease.definition_->contract));
            for(const auto& [slot,record]:installed){
                std::vector<std::string_view> parts;
                if(!model_detail::BindingParts(record->request.parameters,&parts))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                WorldModelKey key;if(!model_detail::SelfKey(parts.front(),&key))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                WorldModelContract identity;identity.key=key;
                if(slot!=model_detail::MarkerId(identity)||record->rule_source.id!=key.id+"@model"||
                   record->rule_source.version!=key.version||record->rule_source.content_fingerprint!=model_detail::Hash(record->request.parameters))
                    return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                if(!replacements.contains(key.id)){
                    WorldModelContract existing;
                    if(!model_detail::ReadContract(parts.front(),&existing))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                    for(const auto& [id,source]:existing.rule_sources){(void)source;if(rules.contains(id))return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
                    for(const auto& q:existing.queries){
                        const auto old=queries.find(q.id);
                        if(old!=queries.end()&&old->second!=q)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                        queries.emplace(q.id,q);
                    }
                    for(std::size_t i=1;i<parts.size();++i){
                        WorldModelKey dependency;if(!model_detail::SelfKey(parts[i],&dependency))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                        auto changed=replacements.find(dependency.id);
                        if(changed!=replacements.end()&&changed->second!=parts[i]){
                            model_detail::Error(error,"dependent model requires an explicit complete migration plan");
                            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                        }
                    }
                }
            }
            for(const auto& lease:models)for(const auto& [id,source]:lease.definition_->contract.rule_sources){
                const auto current=captured.DefaultRule(id);
                if(current&&current->source&&*current->source!=source){
                    const auto old=previous?previous->Definition():nullptr;
                    if(!old||!old->contract.rule_sources.contains(id))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                }
            }
            std::vector<bool> changes;
            for(const auto& lease:models){
                const auto model=lease.Definition();
                if(model->contract.profile!=boundary.checkpoint.profile)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                const auto* marker=model_detail::LastMarker(boundary.checkpoint,model_detail::MarkerId(model->contract));
                const auto marker_rule=captured.DefaultRule(model_detail::MarkerId(model->contract));
                if(marker_rule&&marker_rule->source&&marker_rule->source->id!=model_detail::MarkerSource(model->contract,lease.resolved_->binding).id)
                    return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
                if(marker){
                    if(marker->request.parameters==lease.resolved_->binding){
                        code=lease.ValidateBinding(captured);if(code!=ErrorCode::SUCCESS)return code;
                        changes.push_back(false);continue;
                    }
                    const auto old=previous?previous->Definition():nullptr;
                    if(!old||old->contract.key.id!=model->contract.key.id)return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                }
                changes.push_back(true);
            }
            std::unique_ptr<WorldRuntime> next;
            code=runtime.CloneForCheckpoint(boundary.checkpoint,&next,error);if(code!=ErrorCode::SUCCESS)return code;
            for(std::size_t i=0;i<models.size();++i)if(changes[i]){
                code=models[i].Definition()->bind(*next,error);if(code!=ErrorCode::SUCCESS)return code;
            }
            std::vector<RuleId> permitted;
            for(std::size_t i=0;i<models.size();++i)if(changes[i]){
                for(const auto& [id,source]:models[i].Definition()->contract.rule_sources){(void)source;permitted.push_back(id);}
            }
            code=next->CheckRuleBindingDelta(captured,permitted);if(code!=ErrorCode::SUCCESS)return code;
            auto checkpoint=next->ExportCheckpoint();
            // Binding installs callbacks only. State changes require an explicit
            // world operation or the typed migration path, not hidden bind effects.
            if(checkpoint!=boundary.checkpoint)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            for(const auto& lease:models){
                code=lease.Definition()->validate_checkpoint(checkpoint,error);if(code!=ErrorCode::SUCCESS)return code;
            }
            bool changed=false;
            for(std::size_t i=0;i<models.size();++i)if(changes[i]){
                code=model_detail::AdoptMarker(*next,models[i].Definition()->contract,models[i].resolved_->binding,context.authority,error);
                if(code!=ErrorCode::SUCCESS)return code;
                changed=true;
            }
            for(std::size_t i=0;i<models.size();++i)if(changes[i])permitted.push_back(model_detail::MarkerId(models[i].Definition()->contract));
            code=next->CheckRuleBindingDelta(captured,permitted);if(code!=ErrorCode::SUCCESS)return code;
            WorldMigrationCapture prepared;
            code=next->CaptureMigrationBoundary(&prepared,error);if(code!=ErrorCode::SUCCESS)return code;
            for(const auto& lease:models){
                code=lease.ValidateBinding(prepared);if(code!=ErrorCode::SUCCESS)return code;
                code=lease.Validate(*prepared.Checkpoint(),error);if(code!=ErrorCode::SUCCESS)return code;
            }
            if(!changed)return runtime.MatchesAdoptionBoundary(boundary)?ErrorCode::SUCCESS:ErrorCode::ERR_WORLD_STALE_REVISION;
            return runtime.CommitCandidateIfUnchanged(boundary,*next,error);
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(const std::exception& e){model_detail::Error(error,e.what());return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
         catch(...){model_detail::Error(error,"native model binding failed");return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
public:
    static ErrorCode Bind(WorldRuntime& runtime,const std::vector<WorldModelLease>& models,
                             const WorldModelAdoptionContext& context,std::string* error=nullptr){
        return BindImpl(runtime,models,context,nullptr,error);
    }
    static ErrorCode ReplaceCompatible(WorldRuntime& runtime,const WorldModelLease& old,
                                          const std::vector<WorldModelLease>& next,const WorldModelAdoptionContext& context,std::string* error=nullptr){
        if(next.empty())return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        const auto a=old.Definition(),b=next.back().Definition();
        if(!a||!b||b->contract.key.version<=a->contract.key.version||!Compatible(a->contract,b->contract))
            return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        return BindImpl(runtime,next,context,&old,error);
    }
    static ErrorCode ReplaceCompatible(WorldRuntime& runtime,const WorldModelLease& old,
                                          const WorldModelLease& next,const WorldModelAdoptionContext& context,std::string* error=nullptr){
        try {return ReplaceCompatible(runtime,old,std::vector<WorldModelLease>{next},context,error);}
        catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
        catch(...){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;}
    }
    // Cold installation creates a separate owner. The host retains its OS lease,
    // validates its saved package/catalog, and explicitly replaces its owned pointer.
    // It never rewinds the history of a live WorldRuntime.
    static ErrorCode Restore(const WorldCheckpoint& checkpoint,
                                const WorldRuntimeCatalogInstallation& installation,
                                const std::vector<WorldModelLease>& models,
                                std::unique_ptr<WorldRuntime>* output,std::string* error=nullptr){
        if(!output||models.empty()||models.size()>32)return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
        try {
            std::map<RuleId,std::string_view> selected;
            std::map<std::string,WorldModelQueryContract> queries;
            std::set<RuleId> owned_rules;
            for(const auto& lease:models){
                if(!lease.definition_||!lease.resolved_||
                   !selected.emplace(model_detail::MarkerId(lease.definition_->contract),lease.resolved_->binding).second)
                    return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                for(const auto& [id,source]:lease.definition_->contract.rule_sources){
                    (void)source;if(!owned_rules.insert(id).second)return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                }
                for(const auto& q:lease.definition_->contract.queries){
                    const auto found=queries.find(q.id);
                    if(found!=queries.end()&&found->second!=q)return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                    queries.emplace(q.id,q);
                }
            }
            std::set<RuleId> installed;
            for(auto it=checkpoint.actions.rbegin();it!=checkpoint.actions.rend();++it){
                const auto id=it->second.request.rule_id;
                if(!model_detail::Reserved(id)||it->second.state!=ActionState::COMPLETED||!installed.insert(id).second)continue;
                const auto expected=selected.find(id);
                if(expected==selected.end()||expected->second!=it->second.request.parameters)
                    return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            }
            if(installed.size()!=selected.size())return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
            std::unique_ptr<WorldRuntime> candidate;
            auto code=WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint,installation,&candidate,error);
            if(code!=ErrorCode::SUCCESS)return code;
            WorldMigrationCapture captured;
            code=candidate->CaptureMigrationBoundary(&captured,error);
            if(code!=ErrorCode::SUCCESS)return code;
            std::set<WorldModelKey> ordered;
            for(const auto& lease:models){
                for(const auto& [dependency,node]:lease.resolved_->closure){
                    (void)node;
                    if(!ordered.contains(dependency))return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
                }
                code=lease.ValidateBinding(captured);if(code!=ErrorCode::SUCCESS)return code;
                code=lease.Validate(checkpoint,error);if(code!=ErrorCode::SUCCESS)return code;
                ordered.insert(lease.definition_->contract.key);
            }
            output->swap(candidate);return ErrorCode::SUCCESS;
        }catch(const std::bad_alloc&){return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;}
         catch(...){model_detail::Error(error,"native model cold installation failed");return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;}
    }
    static bool Compatible(const WorldModelContract& old,const WorldModelContract& next){
        if(old.key.id!=next.key.id||old.profile!=next.profile||old.time_unit!=next.time_unit||old.checkpoint_schema!=next.checkpoint_schema||old.random_policy!=next.random_policy)return false;
        for(const auto& q:old.queries)if(std::find(next.queries.begin(),next.queries.end(),q)==next.queries.end())return false;
        for(const auto& item:old.retained_semantics)if(std::find(next.retained_semantics.begin(),next.retained_semantics.end(),item)==next.retained_semantics.end())return false;
        return true;
    }
};
} // namespace worldloom::package
