#include <worldloom/package/world_package_resource_mount.hpp>

int main() {
    worldloom::package::WorldPackageResourceMount mount;
    return mount.Size() == 0 ? 0 : 1;
}
