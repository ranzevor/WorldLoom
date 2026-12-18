#include <worldloom/kernel/world_relations.hpp>

int main() {
    // 未提供来源的默认声明必须拒绝，不用空成功路径冒充模型验证。
    const worldloom::kernel::RelationOptions options;
    return worldloom::kernel::RelationModel::ValidateOptions(options) ==
        worldloom::core::ErrorCode::SUCCESS ? 1 : 0;
}
