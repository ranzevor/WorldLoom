#include <worldloom/package/world_package_install_session.hpp>

int main() {
    worldloom::package::WorldPackageInstallSession session;
    return session.Root().empty() ? 0 : 1;
}
