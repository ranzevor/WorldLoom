#include <worldloom/kernel/world_branch_origins.hpp>

int main() {
    const worldloom::kernel::WorldAddress address{1, 1};
    const worldloom::kernel::PublicationOrigin event{address, 1, 1, 3,
        worldloom::kernel::WorldEventKind::TIME_ADVANCED, {}, 0, 0, 1, 1, 1};
    worldloom::kernel::BranchOriginState root;
    root.root_address = address;
    const worldloom::kernel::BranchOriginSection owned(root);
    const worldloom::kernel::BranchOriginSection copy(owned);
    const auto valid = worldloom::kernel::BranchOriginModel::Validate(root, address, 1, 1, 1, 1, 3, 1,
        [&event](std::size_t) -> const worldloom::kernel::PublicationOrigin& { return event; });
    return valid == worldloom::core::ErrorCode::SUCCESS && owned == copy && owned.Get() != copy.Get() ? 0 : 1;
}
