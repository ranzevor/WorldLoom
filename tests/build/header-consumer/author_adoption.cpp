#include <worldloom/package/world_package_author_adoption.hpp>

int main() {
    worldloom::package::WorldPackageAuthorAdoptionOutput output;
    return worldloom::package::AdoptTo({}, &output) ==
        worldloom::core::ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_NOT_PENDING ? 0 : 1;
}
