#include <worldloom/kernel/world_persistence.hpp>

int main() {
    worldloom::kernel::WorldRuntime runtime({7, 3});
    std::vector<worldloom::core::u8> journal;
    return worldloom::kernel::WorldEventJournal::Save(runtime, &journal).Succeeded() &&
        worldloom::kernel::WorldEventJournal::ReadLatest(journal).Succeeded() ? 0 : 1;
}
