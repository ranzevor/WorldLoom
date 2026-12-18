#include <worldloom/package/world_package_release.hpp>

int main() {
    worldloom::package::WorldPackageReleaseEntry entry;
    entry.lock_entry.package_id = 17;
    entry.lock_entry.version = {2, 3, 4};
    return worldloom::package::WorldPackageReleaseContentLoader::CanonicalContentFileName(entry) == "package-17-2.3.4.bin" ? 0 : 1;
}
