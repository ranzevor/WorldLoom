#include <worldloom/kernel/world_migration.hpp>

int main() {
    using namespace worldloom::kernel;
    WorldMigrationPlan plan;
    WorldMigrationLink link;
    if (plan.HasValue() || link.HasValue() || !link.PlanBytes().empty()) return 1;
    if (WorldMigrationPlanCodec::Decode({}, &plan) == ErrorCode::SUCCESS) return 2;
    if (WorldMigrationLinkCodec::Decode({}, &link) == ErrorCode::SUCCESS) return 3;
    return plan.HasValue() || link.HasValue() ? 4 : 0;
}
