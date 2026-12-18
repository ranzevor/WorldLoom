#include <worldloom/core/directory_entries.hpp>

int main() {
    return worldloom::core::VisitDirectoryEntryNames(std::filesystem::current_path(),
        [](const std::filesystem::path& name) { return !name.empty(); }) ? 0 : 1;
}
