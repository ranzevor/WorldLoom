#pragma once

#include "chronology.hpp"
#include <worldloom/kernel/world_values.hpp>

#include <worldloom/core/types.hpp>
#include <worldloom/core/value.hpp>

#include <map>
#include <functional>
#include <atomic>
#include <compare>
#include <optional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace worldloom::kernel {
struct ActionEvaluation;
struct EntityCreation;
struct ActionSnapshot;
struct WorldSnapshot;
}

namespace worldloom::apps::computation {

struct Program;
struct PortContract;
[[nodiscard]] bool ProvidesModel(const Program& program,const core::Value& need,std::string& issue);
[[nodiscard]] bool ConnectPorts(const Program& program,const std::map<core::u32,PortContract>& fields,
                                const std::map<std::string,PortContract>& arguments,std::string& error);
[[nodiscard]] const std::set<std::string>& NamedArguments(const Program& program) noexcept;
struct SemanticProgram;

struct ModelVersion {
    core::i32 ordinal{};
    std::string tag;
    auto operator<=>(const ModelVersion&) const = default;
    explicit operator bool() const noexcept {return ordinal>0 || !tag.empty();}
    [[nodiscard]] bool Read(const core::Value& value);
    [[nodiscard]] std::string Label() const;
    [[nodiscard]] core::Value ToValue() const;
    [[nodiscard]] std::optional<int> CompareRelease(const ModelVersion& other) const;
};

struct Semantics {
    core::Value source;
    core::Value lock;
    std::string identity;
    std::shared_ptr<const SemanticProgram> implementation;
};

using Categories=std::map<core::u64,std::string>;
[[nodiscard]] std::shared_ptr<const Semantics> DefineSemantics(const core::Value& source,std::string& error);
[[nodiscard]] bool DescribeTypes(const Semantics& meaning,const kernel::WorldSnapshot& state,Categories categories,
                                 core::u64 subject,core::u64 limit,core::Value::Array& records,std::string& error,
                                 const std::atomic_bool* cancelled=nullptr);
[[nodiscard]] bool InitialFields(const Semantics& meaning,const std::string& category,
                                 kernel::EntityCreation& creation,std::string& error,
                                 std::map<core::u32,core::Value>* defaults=nullptr);
[[nodiscard]] bool CheckSemanticReferences(const Semantics& meaning,const std::map<core::u32,std::string>& fields,
                                            const std::set<core::u64>& entities,std::string& error,
                                            const chronology::Timeline* timeline=nullptr,
                                            const std::map<core::u32,std::string>* units=nullptr);
[[nodiscard]] bool CheckState(const Semantics& meaning,const kernel::WorldSnapshot& state,
                              const Categories& categories,std::string& error,const chronology::Timeline* timeline=nullptr);
enum class SemanticBoundary { CommittedState, OpeningBatch };
[[nodiscard]] bool Permits(const Semantics& meaning,const kernel::ActionSnapshot& before,
                           const kernel::ActionEvaluation& effects,const Categories& categories,std::string& error,
                           const chronology::Timeline* timeline=nullptr,SemanticBoundary boundary=SemanticBoundary::CommittedState);

// Both entry points resolve the same model and run the supplied contract cases.
using ScalarCall=std::function<bool(const core::Value::Array&,core::Value&,std::string&)>;
[[nodiscard]] bool CompileScalar(const core::Value& model,ScalarCall& call,std::string& content_id,std::string& error);
[[nodiscard]] bool Calculate(const core::Value& model,const core::Value& arguments,
                             core::Value& result,std::string& content_id,std::string& error);
[[nodiscard]] bool CheckModel(const core::Value& model, std::string& content_id, std::string& error);
[[nodiscard]] std::shared_ptr<const Program> Build(const core::Value& graph, std::string& error,
                                                    bool action=false);
[[nodiscard]] bool UsesTarget(const Program& program) noexcept;
[[nodiscard]] bool UsesTimeline(const Program& program);
[[nodiscard]] bool CheckTimeline(const Program& program,const chronology::Timeline* timeline,std::string& error);
[[nodiscard]] bool UsesArgument(const Program& program) noexcept;
[[nodiscard]] const std::vector<std::string>& ModelIds(const Program& program) noexcept;
[[nodiscard]] core::Value::Array ExecutionOrder(const Program& program);
[[nodiscard]] bool CheckReferences(const Program& program, const std::map<core::u32, std::string>& fields,
                                   const std::set<core::u64>& entities, std::string& error);

// A field is evaluated in the same snapshot as a model binding. An observer
// only sees layers whose transitive inputs all belong to the public projection.
struct LayerAccess {
    std::set<core::u32> fields;
    std::optional<std::set<core::u64>> objects;
    std::optional<std::set<std::string>> layers;
};
struct ProbePosition {
    core::u64 entity{};
    core::u32 x{},y{};
    double u{},v{};
};
struct ProbeFrame {
    double u{},v{};
    std::optional<double> end_u,end_v,course,arc;
};
struct Probe {
    std::string layer,op;
    ProbePosition at;
    std::optional<ProbePosition> to;
    double expected{},tolerance{};
    bool throughout{};
    [[nodiscard]] bool Matches(double actual) const;
};
[[nodiscard]] core::Value ProbeSchema(const core::Value& identifier);
[[nodiscard]] bool ReadProbes(const core::Value& items,std::vector<Probe>& probes,std::string& error);
[[nodiscard]] bool VisibleProbes(const Program& program,const LayerAccess& visible,const std::vector<Probe>& probes);
[[nodiscard]] bool Observe(const Program& program,const kernel::WorldSnapshot& state,
                           const chronology::Timeline* timeline,const std::vector<Probe>& probes,
                           std::vector<double>& readings,std::string& error,std::vector<ProbeFrame>* frames=nullptr);
[[nodiscard]] core::Value Layers(const Program& program,const LayerAccess* visible=nullptr);
[[nodiscard]] bool SampleLayer(const Program& program,const kernel::WorldSnapshot& snapshot,
                               const core::Value& query,const LayerAccess* visible,
                               core::Value& result,std::string& error,const std::atomic_bool* cancelled=nullptr,
                               const chronology::Timeline* timeline=nullptr,std::string* binary=nullptr);

// All subjects of one action read the same pre-action state. Spatial and
// relation indexes live only as long as that state and its bound programs.
class ActionFrame {
public:
    using Arguments=std::map<std::string,kernel::PropertyValue>;
    using FieldKinds=std::map<core::u32,kernel::PropertyValueKind>;
    ActionFrame(const ActionFrame& frame,const kernel::ActionSnapshot& births,const FieldKinds& schema);
    explicit ActionFrame(const kernel::ActionSnapshot& boundary,const chronology::Timeline* timeline=nullptr,
                         const Arguments* arguments=nullptr);
    ~ActionFrame();
    ActionFrame(const ActionFrame&)=delete;
    ActionFrame& operator=(const ActionFrame&)=delete;
    [[nodiscard]] bool Run(const Program& program,core::u64 actor,kernel::ActionEvaluation& effects,
                           std::string& error,core::Value::Array* trace=nullptr);
private:
    struct Storage;
    const kernel::ActionSnapshot& boundary_;
    const chronology::Timeline* timeline_;
    std::unique_ptr<Storage> shared_;
    const Arguments* arguments_{};
    const FieldKinds* initialization_{};
};

// The caller owns action state and time. Only a successful evaluation appends
// model writes and their explanation to the other effects of this step.
[[nodiscard]] bool Evaluate(const Program& program, const kernel::ActionSnapshot& snapshot,
                            kernel::ActionEvaluation& effects, std::string& error,
                            core::Value::Array* trace = nullptr,const chronology::Timeline* timeline=nullptr);

} // namespace worldloom::apps::computation
