#include <worldloom/kernel/world_temporal_evolution.hpp>

int main() {
    using namespace worldloom::kernel;
    WorldRuntime runtime(WorldAddress{11, 1});
    WorldTemporalEvolutionModel model;
    model.next_boundary = [](const WorldRuntime&, WorldTime, std::optional<WorldTime>* next, std::string*) {
        next->reset(); return ErrorCode::SUCCESS;
    };
    WorldTemporalEvolutionCandidate candidate;
    if (WorldTemporalEvolution::Prepare(runtime, 1, 0, model, &candidate) != ErrorCode::SUCCESS ||
        runtime.GetWorldTime() != 0 || candidate.Runtime()->GetWorldTime() != 1) return 1;
    return WorldTemporalEvolution::Commit(runtime, candidate) == ErrorCode::SUCCESS && runtime.GetWorldTime() == 1 ? 0 : 2;
}
