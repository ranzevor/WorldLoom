# COLD2 文件宿主接入

`file_host.hpp` 提供基于标准二进制文件流的同步恢复适配。宿主需持有两侧可执行规则与完整安装配置。本目录没有独立命令行宿主；恢复结果为进程内实例，不执行跨文件提交或耐久确认。

## 输入与配置

准备四份同一迁移产生的原文件：

| 文件 | 内容与约束 |
|---|---|
| source | WLC1 完整检查点，或 WLJ1 合法日志段；通过 `source_kind` 明确指定，不能凭扩展名推断 |
| target | 迁移后的 WLJ1 段，包含正式迁移首帧与零个或更多合法后缀帧，恢复最后完整检查点 |
| link | 对应 WLM2 关联，绑定 source、target 的首帧及指定 Plan2 |
| plan | 原样的完整 Plan2 字节，与 WLM2 的引用必须相等 |

宿主在调用前须供应 `WorldMigrationRuntimeShape` 和对应的 `WorldRuntimeInstallation` 或 `WorldRuntimeCatalogInstallation`。source 可以是普通 DEFAULT_MATCH、启用目录的 DEFAULT_MATCH 或 EXACT_ACTION；target 声明演化采用启用目录的安装。形状的地址、profile、时域、两个定义版本、完整 RelationOptions、dispatch 和实际目录额度都须来自原安装记录，不从四个文件推导执行器、容量或缺失的规则。target 当前默认必须与 Plan2 声明的完整规则来源集合相等；必要的旧版本必须在 `historical` 中显式提供。

`MigrationFileReadLimits` 分别限制 source/target 的原字节总长、日志尝试帧数、link 与 plan 的字节长度及 codec 预算。每个上限都必须非零；针对既定文件使用经检查的足够上限。它们不是创建运行实例时的目录额度。

## 调用

以下示意中，`source_installation` 和 `target_installation` 为宿主已经选择并构造的有效安装对象，`source_shape`、`target_shape` 与之对应；这些对象在调用期间保持有效。

```cpp
#include "file_host.hpp"
#include <functional>
#include <string>

namespace files = worldloom::examples::migration;

files::MigrationFileRequest request;
request.source_kind = worldloom::kernel::WorldMigrationSourceKind::WLC1_DOCUMENT;
request.source = "source.wlc";
request.target = "target.wlj";
request.link = "link.wlm";
request.plan = "plan.raw";

files::MigrationFileReadLimits limits;
// 分别按宿主认可的实际最大原文件和帧数配置limits。
files::MigrationRecoveredFiles result;
std::string diagnostic;
const auto status = files::MigrationFileHost::Recover(
    request, source_shape, std::cref(source_installation),
    target_shape, std::cref(target_installation), &result, &diagnostic, limits);
if (status == worldloom::core::ErrorCode::SUCCESS) {
    auto* source_runtime = result.Recovery()->SourceRuntime();
    auto* target_runtime = result.Recovery()->TargetRuntime();
    // 经正式运行时入口执行后续行动或读取检查点。
}
```

调用为单所有者同步操作；四个输入文件在读取期间不得被其他写入者改变。适配重新打开原文件验证捕获的字节长度及 SHA-256，成功后一次交换两实例、描述和四份原字节。失败保持旧 `result` 完整不变，可以修正输入后在同一对象重试；诊断字符串必须独立于输入和旧输出。成功后的只读视图有效至下一次交换或销毁，已交付运行实例自行持有它们需要的规则资源。原 live owner 的采用权限不会转交给冷实例。

调用方须区分读取、捕获、解码、关联、安装形状、实际工厂及分配失败，按返回的原错误分类处理。失败时不要删除已有旧结果，或将读取成功当作跨文件原子提交与耐久确认。多文件共同发布由宿主协调锁、文件切换和同步确认。

## 功能检查

从仓库根目录，在项目外的临时目录构建功能检查与独立消费者：

~~~powershell
$coldRecoveryBuild = Join-Path ([IO.Path]::GetTempPath()) ("worldloom-cold-" + [guid]::NewGuid())
$coldRecoveryConsumerBuild = Join-Path ([IO.Path]::GetTempPath()) ("worldloom-cold-consumer-" + [guid]::NewGuid())
cmake -S . -B "$coldRecoveryBuild" -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
cmake --build "$coldRecoveryBuild" --config Release --target worldloom_world_migration_cold_recovery_test --parallel 1
ctest --test-dir "$coldRecoveryBuild" -C Release -R '^worldloom_world_migration_cold_recovery_contract$' --output-on-failure --parallel 1
cmake -S tests/build/header-consumer -B "$coldRecoveryConsumerBuild" -G "Visual Studio 17 2022" -A x64
cmake --build "$coldRecoveryConsumerBuild" --config Release --target worldloom_header_world_migration_cold_recovery_file_host --parallel 1
ctest --test-dir "$coldRecoveryConsumerBuild" -C Release -R '^worldloom_header_world_migration_cold_recovery_file_host$' --output-on-failure --parallel 1
~~~

独立消费者检查四文件恢复、缺失关联拒绝、旧结果保护和修正后的重试。逐点分配故障扫描默认关闭。启用 `WORLDLOOM_ENABLE_ALLOCATION_SCANS=ON` 后，构建 `worldloom_world_migration_cold_recovery_allocation_test`，并运行 `worldloom_world_migration_cold_recovery_allocation_contract`。操作与运行配置见[验证指南](../../docs/VALIDATION.md)。
